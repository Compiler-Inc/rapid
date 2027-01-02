/*
 * tq_checker.c: opens the checker for the module, and answers tq.h for one file from it.
 *
 * The checker looks at all files of a module together, so it runs once per module and is kept there; a file only adds
 * the pass that places its expressions. Answers are worked out when they are asked for and then kept.
 */
#include "tq_checker.h"
#include "lexer.h"
#include "dcl_image.h"
#include "desugar.h"
#include "module_image.h"
#include "expand.h"

#include <stdlib.h>

/* ---- The module ---- */

typedef struct Scan {               /* what has to be known of all files before one is looked at */
    TqModule *mod;
} Scan;

static void count_name(Arena *arena, TqNames *names, StrView name, const AstDecl *decl) {
    struct TqName *slot = tq_name(arena, names, name);
    TqGlobal *t = slot->value;
    if (!t) slot->value = t = ONE_NEW(arena, TqGlobal);
    t->decl = decl;
    ++t->count;
}

typedef struct Opaques {
    const AstDecl *decl;
    uint32_t sub, next;
    bool in_params;
} Opaques;

/* Numbers the `some P` of one result type, or of all parameters, from left to right. */
static void note_opaques(Scan *s, const AstType *t, Opaques *o) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_OPAQUE: {
            TqOpaque *at = ONE_NEW(s->mod->arena, TqOpaque);
            *at = (TqOpaque){o->decl, o->sub, o->next++, o->in_params};
            tq_map_put(s->mod->arena, &s->mod->opaques, t, at);
            break;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            note_opaques(s, t->as.unary.inner, o);
            break;
        case TYPE_DICT:
            note_opaques(s, t->as.dict.key, o);
            note_opaques(s, t->as.dict.value, o);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i) note_opaques(s, t->as.tuple.elems[i].type, o);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i) note_opaques(s, t->as.func.params[i], o);
            note_opaques(s, t->as.func.ret_type, o);
            break;
        case TYPE_NAMED:
            note_opaques(s, t->as.named.base, o);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; ++i)
                note_opaques(s, t->as.named.generic_args[i], o);
            break;
        case TYPE_ATTRIBUTED: note_opaques(s, t->as.attributed.inner, o); break;
        case TYPE_METATYPE: note_opaques(s, t->as.metatype.base, o); break;
        default: break;
    }
}

void tq_note_result(TqModule *mod, const AstDecl *decl, uint32_t sub, const AstType *result) {
    Scan s = {.mod = mod};
    Opaques o = {.decl = decl, .sub = sub};
    note_opaques(&s, result, &o);
}

static void scan_globals(TqModule *mod, const AstPattern *p, const AstDecl *decl) {
    if (!p) return;
    if (p->kind == PAT_IDENT) count_name(mod->arena, &mod->globals, p->as.ident.name, decl);
    if (p->kind == PAT_VALUE_BINDING) scan_globals(mod, p->as.binding.inner, decl);
    for (uint32_t i = 0; p->kind == PAT_TUPLE && i < p->as.tuple.elem_count; ++i)
        scan_globals(mod, p->as.tuple.elems[i].pat, decl);
}

static DsWalk scan_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Scan *s = ctx;
    const AstDecl *d = *slot;
    Arena *arena = s->mod->arena;
    (void)scope;
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: {
            Opaques params = {.decl = d, .in_params = true}, result = {.decl = d};
            for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i)
                note_opaques(s, d->as.func_decl.params[i].type, &params);
            note_opaques(s, d->as.func_decl.ret_type, &result);
            if (d->kind == DECL_FUNC && lexer_is_operator_name(d->as.func_decl.name.name)) {
                struct TqName *slot = tq_name(arena, &s->mod->operators, d->as.func_decl.name.name);
                TqOperator *op = ONE_NEW(arena, TqOperator);
                *op = (TqOperator){d, slot->value};
                slot->value = op;
            }
            break;
        }
        case DECL_VAR: case DECL_LET: {
            uint32_t number = 0;
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
                Opaques type = {.decl = d, .sub = number};
                note_opaques(s, d->as.var_decl.bindings[i].type, &type);
                number += tq_pattern_names(d->as.var_decl.bindings[i].pattern);
            }
            break;
        }
        default: break;
    }
    return DS_GO;
}

#define SCAN(scan) {.ctx = (scan), .decl = scan_decl}

static bool is_derived(const void *data, const AstDecl *member) {
    OneCx *cx = (OneCx *)(uintptr_t)data;
    if (dcl_of_ast(cx, member, UINT32_MAX)) return true;
    const Dcl *d = member && member->kind == DECL_INIT ? dcl_of_ast(cx, member, 0) : NULL;
    return d && d->image && (d->flags & DCL_F_IMPLICIT);
}

static const Dcl *member_named(OneCx *cx, const AstDecl *decl, StrView name) {
    const Dcl *d = dcl_of_ast(cx, decl, 0);
    for (uint32_t i = 1; d && d->kind == DCL_VAR && !sv_eq(d->name, name); ++i) d = dcl_of_ast(cx, decl, i);
    const SdkDeclId id = d || !dcl_sdk_image(cx) ? SDK_NONE : sdk_decl_of_ast(dcl_sdk_image(cx), decl);
    return id != SDK_NONE ? dcl_image_decl(cx, id) : d;
}

static int satisfies(const void *data, const AstDecl *member, const AstDecl *requirement, StrView name) {
    OneCx *cx = (OneCx *)(uintptr_t)data;
    const Dcl *m = member_named(cx, member, name), *req = member_named(cx, requirement, name);
    const Dcl *type = m ? dcl_nominal(cx, m) : NULL;
    const DclConf *conf;
    DclWitness w;
    if (!type || !req || !dcl_find_conformance(cx, type, req->parent, &conf) || !conf || !dcl_witness(cx, conf, req, &w)) return -1;
    return w.decl == m;
}

static bool isolation_of(const void *data, const AstDecl *decl, TcGivenIsolation *out) {
    static const TcIsolationKind kinds[] = {
        [DCL_ISO_NONE] = TC_ISOLATION_NONE, [DCL_ISO_CALLER] = TC_ISOLATION_CALLER, [DCL_ISO_GLOBAL_ACTOR] = TC_ISOLATION_GLOBAL_ACTOR,
        [DCL_ISO_SELF] = TC_ISOLATION_ACTOR, [DCL_ISO_PARAM] = TC_ISOLATION_UNKNOWN, [DCL_ISO_ERASED] = TC_ISOLATION_UNKNOWN,
        [DCL_ISO_UNKNOWN] = TC_ISOLATION_UNKNOWN,
    };
    OneCx *cx = (OneCx *)(uintptr_t)data;
    const Dcl *d = dcl_of_ast(cx, decl, 0);
    if (!d) return false;
    const DclIso iso = dcl_isolation(cx, d);
    const Dcl *actor = iso.kind == DCL_ISO_GLOBAL_ACTOR && !iso.maybe ? ty_decl(iso.actor) : NULL;
    *out = (TcGivenIsolation){.kind = iso.maybe ? TC_ISOLATION_UNKNOWN : kinds[iso.kind], .older = iso.older,
                              .on_main = dcl_is_known(cx, actor, DCL_K_MAIN_ACTOR), .actor = actor ? actor->ast : NULL};
    return true;
}

/* The other modules of the build, as one of them sees them. */
static bool add_others(OneCx *cx, TcContext *tc, const ModuleSource *other, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const TcSourceModule module = {.name = other[i].name, .files = other[i].files, .file_count = other[i].file_count,
            .package = other[i].package_name ? sv_from_cstr(other[i].package_name) : sv_empty(),
            .default_main_actor = other[i].default_main_actor,
            .everywhere = other[i].everywhere,
            .from_c = other[i].from_c};
        if (!tc_add_source_module(tc, &module))
            return one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "the checker did not take a module of the build");
    }
    return true;
}

/* What a file declares that the checker does not tell apart. */
static void scan_file(const DsVisitor *visitor, TqModule *mod, const SourceFile *file) {
    if (!file) return;
    (void)ds_walk_file(visitor, (SourceFile *)(uintptr_t)file);
    for (uint32_t k = 0; k < file->decl_count; ++k) {
        const AstDecl *d = file->decls[k];
        if (!d || (d->kind != DECL_VAR && d->kind != DECL_LET)) continue;
        for (uint32_t b = 0; b < d->as.var_decl.binding_count; ++b)
            scan_globals(mod, d->as.var_decl.bindings[b].pattern, d);
    }
}

static void check_files(TqModule *mod, const SourceFile *const *files, uint32_t count) {
    TcResult result = {0};
    tc_check_files(mod->tc, files, count, &result);
    for (uint32_t i = 0; i < tc_diag_count(mod->tc); ++i) {
        const TcDiag *d = tc_diag_at(mod->tc, i);
        if (d->severity == TC_DIAG_ERROR) *ONE_PUSH(mod->arena, &mod->errors) = d;
    }
    mod->ok = result.error_count == mod->errors.count;
    if (!mod->ok) mod->why = "the checker reported more errors than it lists";
}

static bool check_module(OneCx *cx, TqModule *mod) {
    const OneModule *m = cx->module;
    if (m->options->sdk_table_path) {
        mod->sdk = sdk_v2_open(m->options->sdk_table_path);
        if (!mod->sdk) return one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(),
                                         "the library table of the checker could not be opened");
    }
    /* Callbacks run later during deferred per-file body checking, after pipe_open frees cx->scratch
     * and after per-file caches (lookup_cache, checks, etc.) are freed. */
    OneCx *lasting = ONE_NEW(mod->arena, OneCx);
    *lasting = (OneCx){.arena = mod->arena, .scratch = mod->arena, .options = cx->options, .module = cx->module,
                       .file = ONE_NO_FILE};
    memcpy(lasting->cap_open, cx->cap_open, sizeof(lasting->cap_open));
    TcOptions opts = {.sdk_v2 = mod->sdk, .image = dcl_sdk_image(cx), .check_missing_return = true, .max_errors = UINT32_MAX,
                      .races_elsewhere = true, .flow_elsewhere = true,
                      .lazy_bodies = m->options->lazy_bodies && m->file_count > 1,
                      .language_mode = m->options->language_mode,
                      .language_mode_minor = m->options->language_mode_minor,
                      .default_main_actor = m->options->default_main_actor,
                      .trailing_closures = one_has_6(m->options, "ForwardTrailingClosures") ? TC_TRAILING_FORWARD : TC_TRAILING_BOTH_WAYS,
                      .module_name = m->options->module_name, .package = m->options->package_name,
                      .interpolate = one_interpolate, .interpolate_data = m, .build = one_build, .build_data = m,
                      .derived = is_derived, .derived_data = lasting, .satisfies = satisfies, .satisfies_data = lasting,
                      .isolation = isolation_of, .isolation_data = lasting,
                      .members_need_import = one_feature(m->options, "MemberImportVisibility"),
                      .platform = m->options->platform, .min_os = m->options->min_os};
    mod->tc = tc_create(&opts);
    if (!mod->tc)
        return one_refuse(cx, ONE_CHECK, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "the checker did not start");
    uint32_t others = 0;
    const ModuleSource *other = dcl_module_sources(cx, &others);
    if (!add_others(cx, mod->tc, other, others)) return false;
    const SourceFile **files = ONE_NEW_N(mod->arena, const SourceFile *, m->file_count + 1);
    const DsVisitor visitor = SCAN(&(Scan){.mod = mod});
    for (uint32_t i = 0; i < m->file_count; ++i) {
        scan_file(&visitor, mod, files[i] = m->files[i].source);
    }
    check_files(mod, files, m->file_count);
    return true;
}

TqModule *tq_module(OneCx *cx) {
    OneModule *m = cx->module;
    if (!m->checker) {
        m->checker = ONE_NEW(m->arena, TqModule);
        m->checker->arena = m->arena;
        m->checker->options = m->options;
        m->checker->name = m->options->module_name;
        m->checker->failed = !check_module(cx, m->checker);
    }
    return m->checker->failed ? NULL : m->checker;
}

bool tq_opens(OneCx *cx) { return tq_module(cx) != NULL; }

void tq_forget_errors(OneCx *cx, uint32_t file, uint32_t line, uint32_t col) {
    TqModule *mod = tq_module(cx);
    uint32_t kept = 0;
    for (uint32_t i = 0; mod && i < mod->errors.count; ++i) {
        const TcDiag *d = mod->errors.items[i];
        if (d->file != file || d->line != line || d->col != col) mod->errors.items[kept++] = d;
    }
    if (mod) mod->errors.count = kept;
}

static bool is_before(uint32_t line, uint32_t col, SrcLoc loc) { return line < loc.line || (line == loc.line && col < loc.col); }

const char *tq_error_between(OneCx *cx, uint32_t file, SrcLoc from, SrcLoc to, SrcLoc *at) {
    const TqModule *mod = tq_module(cx);
    const char *first = NULL;
    *at = to;
    for (uint32_t i = 0; mod && i < mod->errors.count; ++i) {
        const TcDiag *d = mod->errors.items[i];
        if (d->file != file || is_before(d->line, d->col, from) || !is_before(d->line, d->col, *at)) continue;
        first = d->msg;
        at->line = d->line;
        at->col = d->col;
    }
    return first;
}

/* ---- One file ---- */

void tq_remember(TqFile *f, TqNode *n, TqAsk what, bool known) {
    if (known) return;
    if (n->reasons[what]) f->why = n->reasons[what];
    else n->reasons[what] = f->why;
}

static const TqFile *asked(void *ctx, TqAsk what, bool answered) {
    TqFile *f = ctx;
    ++f->asked[what];
    if (!answered) ++f->missing[what];
    return f;
}

static TqNode *node_of(TqFile *f, const AstExpr *e) {
    TqNode *n = tq_node(f, e);
    if (!n) f->why = "an expression that is not in this file";
    return n;
}

static const Ty *api_type(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const Ty *t = n ? tq_final_type(ctx, n) : NULL;
    asked(ctx, TQ_ASK_TYPE, t != NULL);
    return t;
}

static const Ty *api_want(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const Ty *t = n ? tq_final_want(ctx, n) : NULL;
    asked(ctx, TQ_ASK_WANT, t != NULL);
    return t;
}

static bool api_forces(void *ctx, const AstExpr *e, bool *known) {
    TqNode *n = node_of(ctx, e);
    *known = false;
    return n && tq_expr_forces(ctx, n, known);
}

static bool api_is_lvalue(void *ctx, const AstExpr *e, bool *out) {
    TqNode *n = node_of(ctx, e);
    return n && tq_expr_lvalue(ctx, n, out);
}

static const TqRef *api_ref(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const TqRef *r = n ? tq_expr_ref(ctx, n) : NULL;
    asked(ctx, TQ_ASK_REF, r != NULL);
    return r;
}

static const TqCall *api_call(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const TqCall *c = n ? tq_expr_call(ctx, n) : NULL;
    if (c && !tq_call_is_settled(ctx, n)) c = NULL;
    asked(ctx, TQ_ASK_CALL, c != NULL);
    return c;
}

static const TqClosure *api_closure(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const TqClosure *c = n ? tq_closure(ctx, n) : NULL;
    asked(ctx, TQ_ASK_CLOSURE, c != NULL);
    return c;
}

static const TqBody *api_body_of(void *ctx, const Dcl *func) {
    const TqBody *b = tq_body(ctx, func);
    asked(ctx, TQ_ASK_BODY, b != NULL);
    return b;
}

static const TqLiteral *api_literal(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const TqLiteral *l = n ? tq_expr_literal(ctx, n) : NULL;
    asked(ctx, TQ_ASK_LITERAL, l != NULL);
    return l;
}

static const TqKeyPath *api_key_path(void *ctx, const AstExpr *e) {
    TqNode *n = node_of(ctx, e);
    const TqKeyPath *k = n ? tq_key_path(ctx, n) : NULL;
    asked(ctx, TQ_ASK_KEY_PATH, k != NULL);
    return k;
}

static const AstExpr *api_replaced(void *ctx, const AstExpr *e) {
    TqFile *f = ctx;
    if (e->kind == EXPR_POUND_EXPR && !ast_is_expanded(e) && !ast_is_object_literal(e)) return TQ_UNKNOWN(f, "the checker does not show what a macro stands for");
    return e->kind == EXPR_STRING_INTERP || e->kind == EXPR_POUND_EXPR ? tc_replaced(f->mod->tc, e, &f->why) : NULL;
}

static const Ty *api_written(void *ctx, const AstType *t) {
    TqFile *f = ctx;
    const TqPlace *place = tq_map_get(&f->by_type, t);
    return place ? tq_resolve(f, t, place) : TQ_UNKNOWN(f, "a type that is not in a body of this file");
}

static const Ty *api_value_param(void *ctx, const AstExpr *e) {
    const TqNode *n = tq_node(ctx, e);
    return n ? tq_value_param(ctx, n) : NULL;
}

static const TqPatternRec *pattern_of(TqFile *f, const AstPattern *p) {
    const TqPatternRec *rec = tq_map_get(&f->by_pattern, p);
    return rec ? rec : TQ_UNKNOWN(f, "a pattern that is not in a body of this file");
}

static const Ty *api_pattern_type(void *ctx, const AstPattern *p) {
    const TqPatternRec *rec = pattern_of(ctx, p);
    const Ty *t = rec ? tq_pattern_ty(ctx, rec) : NULL;
    asked(ctx, TQ_ASK_PATTERN, t != NULL);
    return t;
}

/* The nominal case is known even when an inferred function payload needs its binding to recover its full type. */
static const Dcl *optional_function_case(TqFile *f, const TqPatternRec *rec) {
    const AstPattern *p = rec->pattern;
    if (rec->match || p->kind != PAT_ENUM_CASE || p->as.enum_case.type) return NULL;
    const TcType *type = tc_pattern_type(f->mod->tc, p);
    if (!type || type->kind != TC_TY_OPTIONAL || !tq_has_function(f, type)) return NULL;
    const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList cases = {0};
    if (!optional || !dcl_cases(f->cx, optional, &cases)) return NULL;
    for (uint32_t i = 0; i < cases.count; ++i)
        if (sv_eq(cases.items[i]->name, p->as.enum_case.case_name.name)) return cases.items[i];
    return NULL;
}

static const Dcl *api_pattern_case(void *ctx, const AstPattern *p) {
    const TqPatternRec *rec = pattern_of(ctx, p);
    if (!rec) return NULL;
    const Dcl *known = optional_function_case(ctx, rec);
    return known ? known : tq_pattern_case_of(ctx, rec);
}

static const TqCall *api_pattern_match(void *ctx, const AstPattern *p) {
    const TqPatternRec *rec = pattern_of(ctx, p);
    if (!rec) return NULL;
    return rec->match ? tq_expr_call(ctx, rec->match) : TQ_UNKNOWN(ctx, "the checker found no `~=` for a pattern");
}

static const Dcl *api_pattern_var(void *ctx, const AstPattern *p) {
    const TqPatternRec *rec = pattern_of(ctx, p);
    if (!rec) return NULL;
    return rec->var ? tq_var_dcl(ctx, rec->var) : TQ_UNKNOWN(ctx, "the pattern declares nothing");
}

static const TqForIn *api_for_in(void *ctx, const AstStmt *s) {
    TqFile *f = ctx;
    const TqLoopRec *rec = tq_map_get(&f->by_loop, s);
    const TqForIn *l = rec ? tq_loop(f, rec) : NULL;
    asked(ctx, TQ_ASK_FOR_IN, l != NULL);
    return l;
}

static const Ty *api_binding_type(void *ctx, const AstDecl *var, uint32_t index) {
    TqFile *f = ctx;
    return tq_binding_type(f, var, index, tq_map_get(&f->locals, var));
}

static const Ty *api_thrown(void *ctx, const AstStmt *s, bool *known) { return tq_thrown_by_stmt(ctx, s, known); }

static const Ty *api_closure_thrown(void *ctx, const AstExpr *closure, bool *known) {
    TqNode *n = node_of(ctx, closure);
    *known = false;
    return n ? tq_thrown_by_closure(ctx, n, known) : NULL;
}

static const Ty *api_async_let_thrown(void *ctx, const AstDecl *var, uint32_t index, bool *known) {
    return tq_thrown_by_binding(ctx, var, index, known);
}

static bool api_hop(void *ctx, const AstExpr *use, TqHop *out) {
    use = tq_strip(use);
    while (use && use->kind == EXPR_UNSAFE) use = tq_strip(use->as.unary.inner);
    TqNode *n = node_of(ctx, use);
    return n && tq_use_hop(ctx, n, out);
}

static DclIso api_isolation(void *ctx, const AstExpr *closure) {
    TqFile *f = ctx;
    const TqVars *vars = tq_map_get(&f->closure_vars, closure);
    return vars ? tq_place_isolation(f, vars->place) : (DclIso){.kind = DCL_ISO_UNKNOWN};
}

/* ---- Gaps ---- */

/* A name for a type, a tuple element or a module needs no declaration of its own. */
static bool ref_expected(TqFile *f, const TqNode *n) {
    if (tq_asks_isolation(f, n->expr)) return false;
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    if (n->expr->kind != EXPR_IDENT && n->expr->kind != EXPR_MEMBER && n->expr->kind != EXPR_IMPLICIT_MEMBER)
        return false;
    return !d || (d->kind != TC_REF_SELF && d->kind != TC_REF_TUPLE_ELEMENT && d->kind != TC_REF_TYPE &&
                  d->kind != TC_REF_MODULE);
}

static bool names_module(const TqFile *f, const TqNode *n) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    return n->expr->kind == EXPR_IDENT && d && d->kind == TC_REF_MODULE;
}

static bool is_operator(const AstExpr *e) {
    return e->kind == EXPR_BINARY || e->kind == EXPR_PREFIX || e->kind == EXPR_POSTFIX ||
           (e->kind == EXPR_ASSIGN && !sv_eq_cstr(e->as.op_expr.op, "="));
}

static bool ask(TqFile *f, TqAsk what, bool answered) {
    asked(f, what, answered);
    return answered;
}

static bool is_assign_lhs_wildcard(const TqNode *n) {
    if (n->expr->kind != EXPR_TUPLE || !tq_has_wildcard(n->expr)) return false;
    while (n->parent && n->parent->expr->kind == EXPR_TUPLE) n = n->parent;
    return n->parent && n->parent->expr->kind == EXPR_ASSIGN &&
           sv_eq_cstr(n->parent->expr->as.op_expr.op, "=") &&
           tq_strip(n->parent->expr->as.op_expr.lhs) == n->expr;
}

/* The questions in the order in which one depends on the other, so that the first gap is the cause. */
static bool answered(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (names_module(f, n) || e->kind == EXPR_WILDCARD || e->kind == EXPR_SUPER || is_assign_lhs_wildcard(n)) return true;
    if (tq_names_builtin(f, e)) return true;    /* the call has the answer */
    if (n->only_named) return true;             /* `#selector` has it */
    if (tq_is_selector(e) && !ask(f, TQ_ASK_REF, tq_expr_ref(f, n) != NULL)) return false;
    if (tq_is_yield(f, n)) return true;
    if (n->parent && tq_is_yield(f, n->parent) && e == n->parent->expr->as.call.callee) return true;
    if (tq_is_discard(f, n)) return true;
    if (n->parent && tq_is_discard(f, n->parent) && e == n->parent->expr->as.call.callee) return true;
    if (n->parent && tq_is_written_type(f, n->parent)) return true;     /* the whole type has it */
    if (e->kind == EXPR_SUBSCRIPT && !e->as.call.callee) return true;   /* the key path has it */
    if (tq_is_written_type(f, n)) return ask(f, TQ_ASK_TYPE, tq_final_type(f, n) != NULL);
    if (e->kind == EXPR_CLOSURE && !ask(f, TQ_ASK_CLOSURE, tq_closure(f, n) != NULL)) return false;
    if (e->kind == EXPR_KEYPATH && !ask(f, TQ_ASK_KEY_PATH, tq_key_path(f, n) != NULL)) return false;
    if (ref_expected(f, n) && !ask(f, TQ_ASK_REF, tq_expr_ref(f, n) != NULL)) return false;
    bool call = e->kind == EXPR_CALL || (e->kind == EXPR_SUBSCRIPT && !tq_applies_key_path(f, n)) || (is_operator(e) && !tq_is_literal(e));
    if (call && !ask(f, TQ_ASK_CALL, tq_expr_call(f, n) && tq_call_is_settled(f, n))) return false;
    if ((tq_is_literal(e) || e->kind == EXPR_REGEX) && !ask(f, TQ_ASK_LITERAL, tq_expr_literal(f, n) != NULL)) return false;
    if ((e->kind == EXPR_STRING_INTERP || ast_is_expanded(e) || ast_is_object_literal(e)) && !tc_replaced(f->mod->tc, e, &f->why)) return ask(f, TQ_ASK_TYPE, false);
    return ask(f, TQ_ASK_TYPE, tq_final_type(f, n) != NULL) && ask(f, TQ_ASK_WANT, tq_final_want(f, n) != NULL);
}

static void note_gap(TqFile *f, TqBodyRec *rec, SrcLoc loc) {
    if (rec->gaps++) return;
    rec->gap_loc = loc;
    rec->gap_why = f->why;
}

/* Whether it is known what an expression pattern does: it compares, or it is a case, nil, true or false. */
static bool is_compared(TqFile *f, const TqPatternRec *p) {
    const AstExpr *e = tq_strip(p->pattern->as.expr_pat.expr);
    return p->match || e->kind == EXPR_NIL || e->kind == EXPR_BOOL || tq_pattern_case_of(f, p);
}

/* `return nil` in an init says that there is no value; it has no type. */
static bool ends_init(TqFile *f, const TqNode *n) {
    if (n->expr->kind != EXPR_NIL || n->role != TQ_ROLE_RESULT || n->parent || n->place->closure) return false;
    const Dcl *owner = tq_place_owner(f, n->place);
    return owner && owner->kind == DCL_INIT;
}

static SrcLoc loc_of(const TcDiag *e) { return (SrcLoc){.line = e->line, .col = e->col}; }

/* The first is the reason why the body is refused; the others are said here. */
static void say_errors(TqFile *f, TqBodyRec *rec) {
    for (uint32_t i = rec->wrong_from; i < rec->wrong_to; ++i) {
        const TcDiag *e = f->errors.items[i], *before = i > rec->wrong_from ? f->errors.items[i - 1] : NULL;
        const bool again = before && before->line == e->line && !strcmp(before->msg, e->msg);
        if (i == rec->wrong_from) note_gap(f, rec, loc_of(e));
        else if (!f->error_said[i] && !again)
            one_refuse(f->cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, loc_of(e), "the checker reports an error: %s", e->msg);
        f->error_said[i] = true;
    }
}

static void count_gaps(TqFile *f, TqBodyRec *rec) {
    rec->counted = true;
    if (rec->wrong || !f->mod->ok) {
        f->why = f->mod->ok ? "the checker found an error in the body" : f->mod->why;
        if (!rec->wrong) note_gap(f, rec, rec->first < rec->last ? f->nodes.items[rec->first]->expr->loc : one_no_loc());
        else say_errors(f, rec);
        return;
    }
    for (uint32_t i = rec->first; i < rec->last; ++i) {
        TqNode *n = f->nodes.items[i];
        n->in_type = (n->parent && n->parent->in_type) || tq_is_called_type(f, n);
        tq_check_type_use(f, n);
        if (n->in_type) continue;                       /* the call has the answer */
        /* The number of a signed literal is part of it. */
        if (n->parent && n->parent->expr->kind == EXPR_PREFIX && tq_is_literal(n->parent->expr)) continue;
        if (ends_init(f, n)) continue;
        if (!answered(f, n)) {
            tq_check_unanswered(f, n);
            note_gap(f, rec, n->expr->loc);
        }
        else tq_check_use(f, n);
        tq_check_implied_self(f, n);
    }
    for (uint32_t i = rec->first_pattern; i < rec->last_pattern; ++i) {
        const TqPatternRec *p = f->patterns.items[i];
        if (p->pattern->kind == PAT_TUPLE || p->pattern->kind == PAT_IS || p->pattern->kind == PAT_VALUE_BINDING) continue;    /* its elements are asked; `(let x)` around a payload has no type */
        tq_check_pattern(f, p);
        const Dcl *known = optional_function_case(f, p);
        bool ok = (p->pattern->kind != PAT_EXPR || p->binds || is_compared(f, p)) && (known || tq_pattern_ty(f, p)) &&
                  (!p->var || tq_var_dcl(f, p->var)) &&
                  (p->pattern->kind != PAT_ENUM_CASE || p->match || known || tq_pattern_case_of(f, p));
        if (!ask(f, TQ_ASK_PATTERN, ok)) note_gap(f, rec, p->pattern->loc);
    }
    for (uint32_t i = rec->first_loop; i < rec->last_loop; ++i)
        if (!ask(f, TQ_ASK_FOR_IN, tq_loop(f, f->loops.items[i]) != NULL)) note_gap(f, rec, f->loops.items[i]->stmt->loc);
}

TqBodyRec *tq_body_rec(TqFile *f, const Dcl *owner) {
    if (!f->by_owner.cap) {
        for (uint32_t i = f->bodies.count; i-- > 0;) {
            TqBodyRec *rec = f->bodies.items[i];
            const Dcl *d = tq_place_owner(f, rec->place);
            if (!d) continue;
            rec->next = tq_map_get(&f->by_owner, d);
            tq_map_put(f->cx->arena, &f->by_owner, d, rec);
        }
    }
    return tq_map_get(&f->by_owner, owner);
}

static uint32_t api_gaps(void *ctx, const Dcl *owner, uint32_t sub, SrcLoc *first) {
    TqFile *f = ctx;
    uint32_t gaps = 0;
    const char *why = NULL;
    if (first) *first = one_no_loc();
    bool found = false;
    for (TqBodyRec *rec = tq_body_rec(f, owner); rec; rec = rec->next) {
        if (rec->place->is_default ? owner->kind == DCL_VAR || rec->place->param != sub : owner->kind == DCL_CASE)
            continue;
        /* A function and the default of its first parameter have the same number; both have to be known. */
        if (!rec->counted) count_gaps(f, rec);
        if (rec->wrong) rec->gap_why = rec->wrong;
        found = true;
        if (rec->gaps && !gaps) {
            if (first) *first = rec->gap_loc;
            why = rec->gap_why;
        }
        gaps += rec->gaps;
    }
    if (gaps) f->why = why;
    if (found) return gaps;
    f->why = "there is no such body in this file";
    return 1;
}

static const char *api_why(void *ctx) {
    TqFile *f = ctx;
    return f->why ? f->why : f->mod->why ? f->mod->why : "no question was left open";
}

uint32_t tq_most_missing(const TqApi *api, uint32_t asked_out[TQ_ASK_COUNT], uint32_t missing_out[TQ_ASK_COUNT]) {
    const TqFile *f = api->ctx;
    uint32_t worst = 0;
    for (uint32_t i = 0; i < TQ_ASK_COUNT; ++i) {
        asked_out[i] = f->asked[i];
        missing_out[i] = f->missing[i];
        if (f->missing[i] > f->missing[worst]) worst = i;
    }
    return worst;
}

const char *tq_ask_name(TqAsk what) {
    static const char *const names[] = {
        [TQ_ASK_TYPE] = "type", [TQ_ASK_WANT] = "want", [TQ_ASK_REF] = "ref", [TQ_ASK_CALL] = "call",
        [TQ_ASK_CLOSURE] = "closure", [TQ_ASK_BODY] = "body", [TQ_ASK_LITERAL] = "literal",
        [TQ_ASK_KEY_PATH] = "key path", [TQ_ASK_PATTERN] = "pattern", [TQ_ASK_FOR_IN] = "for in"};
    return names[what];
}

/* ---- Opening ---- */

static int by_line(const void *a, const void *b) {
    const TcDiag *x = *(const TcDiag *const *)a, *y = *(const TcDiag *const *)b;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    return (x->col > y->col) - (x->col < y->col);
}

static uint32_t first_behind(const TcDiag *const *errors, uint32_t count, uint32_t line) {
    uint32_t low = 0, high = count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (errors[mid]->line < line) low = mid + 1;
        else high = mid;
    }
    return low;
}

/* An error closes every body around its line. One outside of all bodies is about a declaration, so that the file is
 * refused: nobody else would say it. */
static void place_errors(TqFile *f) {
    for (uint32_t i = 0; i < f->mod->errors.count; ++i)
        if (f->mod->errors.items[i]->file == f->cx->file) *ONE_PUSH(f->cx->arena, &f->errors) = f->mod->errors.items[i];
    if (!f->errors.count) return;
    qsort(f->errors.items, f->errors.count, sizeof(*f->errors.items), by_line);
    f->error_said = ONE_NEW_N(f->cx->arena, bool, f->errors.count);
    int64_t *bodies = ONE_NEW_N(f->cx->scratch, int64_t, f->errors.count + 1), around = 0;
    for (uint32_t b = 0; b < f->bodies.count; ++b) {
        TqBodyRec *rec = f->bodies.items[b];
        if (rec->line_from > rec->line_to) continue;
        uint32_t from = first_behind(f->errors.items, f->errors.count, rec->line_from);
        uint32_t to = rec->line_to < UINT32_MAX ? first_behind(f->errors.items, f->errors.count, rec->line_to + 1) : f->errors.count;
        if (from == to) continue;
        rec->wrong = one_printf(f->cx->arena, "the checker reports an error: %s", f->errors.items[from]->msg);
        rec->wrong_from = from;
        rec->wrong_to = to;
        ++bodies[from];
        --bodies[to];
    }
    for (uint32_t i = 0; i < f->errors.count; ++i) {
        around += bodies[i];
        if (!around) one_refuse(f->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_BASE, loc_of(f->errors.items[i]), "%s", f->errors.items[i]->msg);
    }
}

static TqFile *new_file(OneCx *cx, TqModule *mod) {
    TqFile *f = ONE_NEW(cx->arena, TqFile);
    f->cx = cx;
    f->mod = mod;
    f->api = (TqApi){
        .ctx = f, .type = api_type, .want = api_want, .forces = api_forces, .is_lvalue = api_is_lvalue, .ref = api_ref,
        .call = api_call, .closure = api_closure, .body_of = api_body_of, .literal = api_literal,
        .key_path = api_key_path, .replaced = api_replaced, .written = api_written, .value_param = api_value_param, .pattern_type = api_pattern_type,
        .pattern_case = api_pattern_case, .pattern_match = api_pattern_match, .pattern_var = api_pattern_var,
        .for_in = api_for_in, .binding_type = api_binding_type, .thrown = api_thrown,
        .closure_thrown = api_closure_thrown, .async_let_thrown = api_async_let_thrown, .hop = api_hop,
        .isolation = api_isolation, .gaps = api_gaps, .why = api_why};
    return f;
}

static void ensure_file_bodies(TqModule *mod, uint32_t file_idx) {
    uint32_t d_before = tc_diag_count(mod->tc);
    tc_check_file_bodies(mod->tc, file_idx);
    for (uint32_t i = d_before; i < tc_diag_count(mod->tc); ++i) {
        const TcDiag *d = tc_diag_at(mod->tc, i);
        if (d->severity == TC_DIAG_ERROR) *ONE_PUSH(mod->arena, &mod->errors) = d;
    }
}

static const TqApi *open_file(OneCx *cx) {
    if (cx->checks) return &cx->checks->api;
    if (cx->file == ONE_NO_FILE || !cx->source) {
        one_refuse(cx, ONE_CHECK, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "no file is open for the checker");
        return NULL;
    }
    TqModule *mod = tq_module(cx);
    if (!mod) return NULL;
    ensure_file_bodies(mod, cx->file);
    TqFile *f = new_file(cx, mod);
    tq_walk_file(f, cx->source);
    place_errors(f);
    cx->checks = f;
    return &f->api;
}

const TqApi *tq_check_file(OneCx *cx) { return open_file(cx); }

bool tq_found_no_error(OneCx *cx) {
    const TqModule *mod = cx->checks ? cx->checks->mod : NULL;
    if (!mod) return true;
    if (!mod->ok) return one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "%s", mod->why);
    const TcDiag *first = NULL;
    for (uint32_t i = 0; i < mod->errors.count; ++i) {
        const TcDiag *d = mod->errors.items[i];
        if (d->file == cx->file && (!first || by_line(&d, &first) < 0)) first = d;
    }
    if (!first) return true;
    const SrcLoc at = {.line = first->line, .col = first->col};
    return one_refuse(cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_BASE, at, "%s", first->msg);
}

/* ---- Bodies of library functions ---- */

/* Such a body sees all of its own module and none of the program, so each library has a checker of its own. A file has
 * its own as well: the workers do not wait for each other. */
struct TqLibrary {
    struct TqLibrary *next;
    const char *name;
    TqModule mod;
    TqMap trees;                    /* AstDecl, with the body or without it -> TqFile */
};

static struct TqLibrary *library_of(OneCx *cx, const char *name) {
    for (struct TqLibrary *l = cx->libraries; l; l = l->next)
        if (!strcmp(l->name, name)) return l;
    /* The standard library is built in language mode 5. What the others are built with is not in their interfaces' image. */
    TcOptions opts = {.image = dcl_sdk_image(cx), .inside = name,
                      .races_elsewhere = true,
                      .trailing_closures = !strcmp(name, "Swift") ? TC_TRAILING_BOTH_WAYS : TC_TRAILING_NOT_KNOWN, .check_missing_return = true, .max_errors = UINT32_MAX,
                      .interpolate = one_interpolate, .interpolate_data = cx->module,
                      .build = one_build, .build_data = cx->module,
                      .platform = cx->options->platform, .min_os = cx->options->min_os};
    TcContext *tc = tc_create(&opts);
    if (!tc) return NULL;
    struct TqLibrary *l = ONE_NEW(cx->arena, struct TqLibrary);
    *l = (struct TqLibrary){.next = cx->libraries, .name = name, .mod = {.arena = cx->arena, .options = cx->options, .name = cx->options->module_name,
                               .tc = tc, .ok = true}};
    return cx->libraries = l;
}

void tq_close(OneCx *cx) {
    for (struct TqLibrary *l = cx->libraries; l; l = l->next) tc_destroy(l->mod.tc);
    cx->libraries = NULL;
}

static TqFile *no_body(OneCx *cx, const Dcl *func, const char *why) {
    one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, func->loc, "the body of %s: %s", dcl_full_name(cx, func), why);
    return NULL;
}

/* The answers for one tree of a declaration of the image: the one with its body, or the one with its default values. */
static TqFile *library_tree(OneCx *cx, const Dcl *func, bool body) {
    SdkImage *image = dcl_sdk_image(cx);
    const Dcl *written = func->kind == DCL_ACCESSOR ? func->parent : func;
    const AstDecl *tree = !image || !written->image_id ? NULL
                          : body ? sdk_ast_with_body(image, written->image_id) : sdk_ast(image, written->image_id);
    SdkDecl facts;
    SdkModule module;
    if (!tree || !sdk_decl(image, written->image_id, &facts) || !sdk_module(image, facts.module, &module))
        return no_body(cx, func, "the image does not have it");
    struct TqLibrary *l = library_of(cx, module.name);
    if (!l) return no_body(cx, func, "the checker did not start");
    TqFile *f = tq_map_get(&l->trees, tree);
    if (f) return f;
    /* The image keeps the tree for all files of the module, so what is added to it has to live as long. */
    one_normal_body(cx->module->arena, (AstDecl *)(uintptr_t)tree);
    one_expand_defaults(cx, func, (AstDecl *)(uintptr_t)tree);
    const uint32_t before = tc_diag_count(l->mod.tc);
    if (!(body ? tc_check_image_body : tc_check_image_defaults)(l->mod.tc, written->image_id)) {
        const uint32_t now = tc_diag_count(l->mod.tc);
        return no_body(cx, func, now > before ? tc_diag_at(l->mod.tc, before)->msg : "its declaration is not known in full");
    }
    AstDecl *slot = (AstDecl *)(uintptr_t)tree;
    (void)ds_walk_decl(&(DsVisitor)SCAN(&(Scan){.mod = &l->mod}), &slot, NULL);
    f = new_file(cx, &l->mod);
    tq_walk_decl(f, tree);
    tq_map_put(cx->arena, &l->trees, tree, f);
    return f;
}

/* ---- Default values and bodies of another module of the build ---- */

/* Its declarations, checked as those of a module of its own: they see what is internal there and nothing of this one. It
 * is checked once in a process, which compiles many files, when the first of them needs one of its default values, or a
 * function that has no symbol there. Of all other bodies the image has only that they were there. */
struct TqSibling {
    struct TqSibling *next;
    const Dcl *module;
    TqModule mod;
};

void tq_close_module(OneModule *module) {
    /* Sibling checkers share the primary checker's library table. */
    for (struct TqSibling *s = module->siblings; s; s = s->next) tc_destroy(s->mod.tc);
    module->siblings = NULL;
    if (!module->checker) return;
    tc_destroy(module->checker->tc);
    sdk_v2_close(module->checker->sdk);
    module->checker = NULL;
}

static DsWalk expand_default_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    OneCx *cx = ctx;
    AstDecl *d = *slot;
    if (!d || (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT)) return DS_GO;
    const Dcl *func = dcl_of_ast(cx, d, 0);
    if (func) one_expand_defaults(cx, func, d);
    return DS_GO;
}

static TqModule *sibling_of(OneCx *cx, const Dcl *module) {
    OneModule *m = cx->module;
    for (struct TqSibling *s = m->siblings; s; s = s->next)
        if (s->module == module) return &s->mod;
    struct TqSibling *s = ONE_NEW(m->arena, struct TqSibling);
    *s = (struct TqSibling){.next = m->siblings, .module = module, .mod = {.arena = m->arena, .options = dcl_options_of(cx, module)}};
    m->siblings = s;
    const TqModule *own = tq_module(cx);
    /* what it asks while it answers for later files must not end with this one */
    OneCx *lasting = ONE_NEW(m->arena, OneCx);
    *lasting = (OneCx){.arena = m->arena, .scratch = m->arena, .options = cx->options, .module = m, .file = ONE_NO_FILE};
    ModuleSource itself = {0};
    uint32_t others;
    const ModuleSource *other = dcl_module_sources_of(cx, module, &itself, &others);
    if (!own || !itself.file_count) return &s->mod;
    const TcOptions opts = {
        .sdk_v2 = own->sdk, .image = dcl_sdk_image(cx), .max_errors = UINT32_MAX, .bodies_left_out = true,
        .races_elsewhere = true, .flow_elsewhere = true,
        .language_mode = itself.language_mode, .default_main_actor = itself.default_main_actor,
        .members_need_import = one_feature(s->mod.options, "MemberImportVisibility"),
        .module_name = one_printf(m->arena, "%.*s", (int)itself.name.len, itself.name.ptr), .package = itself.package_name,
        .interpolate = one_interpolate, .interpolate_data = m, .build = one_build, .build_data = m,
        .derived = is_derived, .derived_data = lasting, .satisfies = satisfies, .satisfies_data = lasting,
        .isolation = isolation_of, .isolation_data = lasting,
        .platform = m->options->platform, .min_os = m->options->min_os};
    s->mod.name = opts.module_name;
    s->mod.tc = tc_create(&opts);
    if (!s->mod.tc || !add_others(cx, s->mod.tc, other, others)) return &s->mod;
    const DsVisitor visitor = SCAN(&(Scan){.mod = &s->mod});
    const DsVisitor expand = {.ctx = lasting, .decl = expand_default_decl};
    for (uint32_t i = 0; i < itself.file_count; ++i) {
        if (itself.files[i]) (void)ds_walk_file(&expand, (SourceFile *)(uintptr_t)itself.files[i]);
        scan_file(&visitor, &s->mod, itself.files[i]);
    }
    check_files(&s->mod, itself.files, itself.file_count);
    if (s->mod.errors.count) {
        const TcDiag *d = s->mod.errors.items[0];
        s->mod.ok = false;
        s->mod.why = one_printf(m->arena, "%s (file %u, %u:%u)", d->msg, d->file, d->line, d->col);
    }
    return &s->mod;
}

static TqFile *not_there(OneCx *cx, const Dcl *func, const char *why) {
    one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, func->loc, "the text of %s in its own module: %s", dcl_full_name(cx, func), why);
    return NULL;
}

static TqFile *sibling_tree(OneCx *cx, const Dcl *func) {
    const Dcl *written = func->kind == DCL_ACCESSOR ? func->parent : func;
    if (!written->ast) return not_there(cx, func, "their text is not known");
    if (!cx->sibling_trees) cx->sibling_trees = ONE_NEW(cx->arena, TqMap);
    TqFile *f = tq_map_get(cx->sibling_trees, written->ast);
    if (f) return f;
    TqModule *mod = sibling_of(cx, dcl_module_of(func));
    if (!mod->ok) return not_there(cx, func, mod->why ? mod->why : "the checker did not start");
    f = new_file(cx, mod);
    tq_walk_decl(f, written->ast);
    tq_map_put(cx->arena, cx->sibling_trees, written->ast, f);
    return f;
}

const TqApi *tq_check_body(OneCx *cx, const Dcl *func) {
    TqFile *f = !func->image_id && (dcl_built_here(func) || dcl_from_header(func)) ? sibling_tree(cx, func) : library_tree(cx, func, true);
    return f ? &f->api : NULL;
}

/* A literal by itself means the same everywhere: its type is what the place wants. */
static const TqApi *check_literal(OneCx *cx, const AstExpr *e, const Ty *want) {
    const AstExpr *l = tq_strip(e);
    const bool has_parts = (l->kind == EXPR_ARRAY && l->as.array.elem_count) || (l->kind == EXPR_DICT && l->as.dict.elem_count);
    if (!tq_is_literal(l) || has_parts || l->kind == EXPR_STRING_INTERP) return NULL;
    const Ty *t = want;
    while (l->kind != EXPR_NIL && ty_wrapped(cx, t)) t = ty_wrapped(cx, t);
    if (t->kind != TY_NOMINAL || (t->flags & TY_HAS_PARAM) || !tq_module(cx)) return NULL;
    TqFile *f = new_file(cx, tq_module(cx));
    TqPlace *place = ONE_NEW(cx->arena, TqPlace);
    *place = (TqPlace){.resolved = true, .owner = dcl_this_module(cx), .body = place};
    for (const AstExpr *at = e;; at = at->as.tuple.elems[0].value) {
        TqNode *n = ONE_NEW(cx->arena, TqNode);
        *n = (TqNode){.expr = at, .place = place, .type = t, .want = want, .type_state = TQ_DONE, .want_state = TQ_DONE,
                      .settled = true};
        tq_map_put(cx->arena, &f->by_expr, at, n);
        if (at == l) return &f->api;
    }
}

/* The expressions of this file were checked with it, the default values of a function of another module there. */
static TqFile *same_mod_tree(OneCx *cx, const Dcl *func) {
    const Dcl *written = func->kind == DCL_ACCESSOR ? func->parent : func;
    if (!written->ast) return NULL;
    if (!cx->sibling_trees) cx->sibling_trees = ONE_NEW(cx->arena, TqMap);
    TqFile *f = tq_map_get(cx->sibling_trees, written->ast);
    if (f) return f;
    TqModule *mod = tq_module(cx);
    if (!mod || !mod->ok) return NULL;
    ensure_file_bodies(mod, written->file);
    f = new_file(cx, mod);
    tq_walk_decl(f, written->ast);
    tq_map_put(cx->arena, cx->sibling_trees, written->ast, f);
    return f;
}

const TqApi *tq_check_expr(OneCx *cx, const AstExpr *e, const Ty *want, const Dcl *scope) {
    const TqApi *alone = want && !(cx->checks && tq_node(cx->checks, e)) ? check_literal(cx, e, want) : NULL;
    if (alone) return alone;
    const Dcl *func = scope && scope->kind == DCL_PARAM ? scope->parent : scope;
    const bool library = func && func->image_id, sibling = func && !library && dcl_built_here(func);
    const TqApi *api = library || sibling ? NULL : open_file(cx);
    TqFile *f = library ? library_tree(cx, func, false) : sibling ? sibling_tree(cx, func) : api ? cx->checks : NULL;
    if (library || sibling) api = f ? &f->api : NULL;
    TqNode *n = f ? tq_node(f, e) : NULL;
    if (!n && !library && !sibling && api && func && func->ast && func->file != cx->file) {
        TqFile *other = same_mod_tree(cx, func);
        TqNode *on = other ? tq_node(other, e) : NULL;
        if (on) { f = other; api = &other->api; n = on; }
    }
    const Ty *asked = n && want ? tq_expr_want(f, n) : NULL;
    if (n && (!want || asked == want)) return api;
    if (api && n)
        one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, e->loc, "a value has another type here than where it was checked: %s",
                   asked ? one_printf(cx->arena, "%s, not %s", ty_str(cx, want), ty_str(cx, asked)) : f->why);
    else if (api)
        one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, e->loc, "an expression outside of this file is not checked yet");
    return NULL;
}

const Ty *tq_default_type(OneCx *cx, const Dcl *func, uint32_t number) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, func, &params, &count) || number >= count) return ty_unknown(cx);
    const DclParam *p = &params[number];
    if (!ty_known(p->type) || !(p->type->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)) || (func->flags & DCL_F_IMPLICIT)) return p->type;
    if (!p->expr) return p->type->kind == TY_PARAM ? ty_unknown(cx) : p->type;
    const bool sibling = !func->image_id && dcl_built_here(func);
    if (!func->image_id && !sibling && tq_module(cx) && func->file < cx->module->file_count)
        ensure_file_bodies(tq_module(cx), func->file);
    TqFile *f = func->image_id ? library_tree(cx, func, false) : sibling ? sibling_tree(cx, func) : cx->checks;
    if (!f && !func->image_id && !sibling && tq_module(cx)) f = new_file(cx, tq_module(cx));
    return f ? tq_fixed_by_default(f, func, p, p->expr) : ty_unknown(cx);
}

bool tq_in_progress(OneCx *cx) {
    const TqModule *mod = cx && cx->module ? cx->module->checker : NULL;
    return mod && !mod->failed && !mod->ok && !mod->why;
}

const Ty *tq_infer_binding(OneCx *cx, const AstDecl *var, uint32_t sub, const Dcl *scope) {
    TqModule *mod = tq_module(cx);
    if (!mod || !mod->ok) return ty_unknown(cx);
    TqPlace place = {.resolved = true, .owner = scope};
    place.body = &place;
    if (scope && !dcl_sig(cx, scope, &place.sig)) return ty_unknown(cx);
    /* No file has to be open for that, and it can stand in another one: then it gets a tree of its own. What the checker
     * found is not enough, since its function types say less than those of declarations. */
    TqFile *f = cx->checks;
    bool here = false;
    for (uint32_t i = 0; f && i < var->as.var_decl.binding_count; ++i) {
        const AstPatternBinding *b = &var->as.var_decl.bindings[i];
        const AstExpr *init = b->typed_by_getter ? ast_lazy_value(b) : b->init ? b->init : tc_getter_value(b);
        here |= init && tq_node(f, init);
    }
    if (!here) {
        f = new_file(cx, mod);
        tq_walk_decl(f, var);
    }
    const Ty *t = tq_name_type(f, var, sub, &place);
    return t ? t : ty_unknown(cx);
}

bool tq_opaque_choices(OneCx *cx, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count) {
    TqFile *f = NULL;
    if (owner->image_id) f = library_tree(cx, owner, true);
    else if (owner->file == cx->file && owner->file != UINT32_MAX && open_file(cx)) f = cx->checks;
    return f && tq_opaque_result(f, owner, index, out, count);
}

const char *tq_last_gap(OneCx *cx) { return cx->checks && cx->checks->why ? cx->checks->why : "the checker gives no reason"; }
