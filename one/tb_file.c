/*
 * tb_file.c: from the declarations of a file to its bodies, globals and types.
 *
 * Bodies come in the order of the source. One that cannot be built is marked and the next one is tried. The initial
 * values of stored instance properties and the default arguments of functions are not here: whoever makes the functions
 * for them asks tt_build_value.
 */
#include "tb.h"

#include <string.h>


typedef struct Build {
    OneCx *cx;
    const TqApi *tq;
    TtFile *file;
    bool is_main;                   /* the file has code that runs in order */
} Build;

#define refuse(b, why, cap, loc, ...) one_refuse((b)->cx, ONE_TREE, ONE_WHY_##why, ONE_CAP_##cap, (loc), __VA_ARGS__)

static bool declaration(Build *b, const Dcl *d);

/* ---- Functions and accessors ---- */

static void function(Build *b, const Dcl *func) {
    *ONE_PUSH(b->cx->arena, &b->file->bodies) = tb_func(b->cx, b->tq, b->file, NULL, func);
}

static bool has_written_body(const Dcl *d) {
    const AstDecl *a = d->ast;
    return a && (a->kind == DECL_FUNC || a->kind == DECL_INIT || a->kind == DECL_DEINIT) && a->as.func_decl.has_body;
}

static bool accessors(Build *b, const Dcl *d, const DclStorage *s) {
    bool ok = true;
    for (uint32_t i = 0; i < DCL_ACC_COUNT; i++) {
        if (!(s->written & 1u << i)) continue;
        const Dcl *a = dcl_accessor(b->cx, d, (DclAcc)i);
        if (!a) ok = refuse(b, UNKNOWN, ACCESSORS, d->loc, "an accessor that is written has no declaration");
        else if (a->acc_ast && a->acc_ast->has_body) function(b, a);
    }
    return ok;
}

static bool storage_of(Build *b, const Dcl *d, DclStorage *s) {
    *s = (DclStorage){0};
    return dcl_storage(b->cx, d, s)
        || refuse(b, UNKNOWN, ACCESSORS, d->loc, "it is not known how a variable is stored");
}

/* ---- Globals and statics ---- */

typedef struct Names { ONE_VEC(const Dcl *) vars; } Names;

/* The variables of a pattern, in the order in which they are counted. False: one of them has no declaration. */
static bool pattern_names(Build *b, const AstDecl *var, const AstPattern *p, uint32_t *next, Names *out) {
    switch (p->kind) {
        case PAT_IDENT: {
            const Dcl *d = dcl_of_ast(b->cx, var, (*next)++);
            if (d) *ONE_PUSH(b->cx->arena, &out->vars) = d;
            return d || refuse(b, UNKNOWN, GLOBALS, p->loc, "a variable has no declaration");
        }
        case PAT_VALUE_BINDING: return pattern_names(b, var, p->as.binding.inner, next, out);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++)
                if (!pattern_names(b, var, p->as.tuple.elems[i].pat, next, out)) return false;
            return true;
        case PAT_WILDCARD: return true;
        default: return refuse(b, UNSUPPORTED, GLOBALS, p->loc, "a variable is declared by an unusual pattern");
    }
}

/* One binding of `let` or `var`, outside of functions. */
typedef struct Binding {
    const AstDecl *var;
    const AstPatternBinding *ast;
    uint32_t number;
    const Dcl *const *names;
    uint32_t name_count;
} Binding;

static bool has_optional_type(const Binding *g) {
    const AstType *t = g->ast->type;
    return g->var->kind == DECL_VAR && t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO);
}

static const Ty *binding_type(Build *b, const Binding *g) {
    bool is_name = g->name_count == 1 && g->ast->pattern->kind == PAT_IDENT;
    const Ty *t = is_name ? dcl_type(b->cx, g->names[0]) : b->tq->binding_type(b->tq->ctx, g->var, g->number);
    if (ty_known(t)) return t;
    refuse(b, UNKNOWN, GLOBALS, g->ast->pattern->loc, "the type of a variable is not known");
    return NULL;
}

/* The pattern of a binding in the body `f`. A plain name needs no answer of the checker. */
static TtPat *binding_pattern(TbFn *f, const Binding *g, const Ty *ty) {
    if (g->ast->pattern->kind != PAT_IDENT) return tb_pattern(f, g->ast->pattern, ty);
    TtPat *p = tb_new_pat(f, TT_P_VAR, ty, g->ast->pattern->loc);
    p->decl = g->names[0];
    return p;
}

static TtExpr *nil_value(TbFn *f, const Ty *ty, SrcLoc loc) {
    return tb_node(f, TT_E_NIL, ty, loc);
}

static void set_body(TbFn *f, TtStmtKind kind, TtExpr *e, SrcLoc loc) {
    TtStmt **stmts = ONE_NEW(f->cx->arena, TtStmt *);
    stmts[0] = tt_stmt(f->cx, kind, loc);
    stmts[0]->as.expr = e;
    f->body->stmts = stmts;
    f->body->stmt_count = 1;
}

/* `var x: Int?` begins as nil. */
static TtBody *nil_body(Build *b, const Dcl *var, const Ty *ty) {
    TtBody *body = ONE_NEW(b->cx->arena, TtBody);
    TyFunc type = {.result = ty, .escaping = true};
    body->type = ty_func(b->cx, &type);
    body->loc = body->end = var->loc;
    body->iso = dcl_isolation(b->cx, var);
    TbFn f;
    tb_open(&f, b->cx, b->tq, b->file, NULL, body, var, ty, true);
    if (!dcl_sig(b->cx, var, &body->sig) || body->iso.kind == DCL_ISO_UNKNOWN) {
        refuse(b, UNKNOWN, GLOBALS, var->loc, "signature or isolation of a variable is not known");
        tb_failed(&f);
    }
    set_body(&f, TT_S_RETURN, nil_value(&f, ty, var->loc), var->loc);
    tb_close(&f);
    return body;
}

static bool no_gaps(Build *b, const Dcl *var) {
    SrcLoc first = var->loc;
    uint32_t gaps = b->tq->gaps(b->tq->ctx, var, 0, &first);
    return !gaps || refuse(b, UNKNOWN, GLOBALS, first, "the checker has no answer for %u expressions of a value, first: %s",
                            gaps, b->tq->why(b->tq->ctx));
}

/* A global or static that is set when it is first used. */
static bool lazy_global(Build *b, const Binding *g) {
    const Ty *ty = binding_type(b, g);
    if (!ty) return false;
    if (!g->name_count) {
        return refuse(b, UNSUPPORTED, GLOBALS, g->ast->pattern->loc, "a global without a name has a value");
    }
    if (!g->ast->init && !has_optional_type(g)) {
        return refuse(b, SOURCE, GLOBALS, g->ast->pattern->loc, "a global has no initial value");
    }
    TtGlobal out = {.vars = g->names, .var_count = g->name_count};
    if (g->ast->init && !no_gaps(b, g->names[0])) return false;
    out.init = g->ast->init ? tb_initial_value(b->cx, b->tq, b->file, g->names[0], g->ast->init, ty)
                            : nil_body(b, g->names[0], ty);
    TtBody around = {.sig = out.init->sig, .type = out.init->type, .loc = g->ast->pattern->loc};
    TbFn f;
    tb_open(&f, b->cx, b->tq, b->file, NULL, &around, g->names[0], ty, true);
    out.pat = binding_pattern(&f, g, ty);
    if (!out.pat) return false;
    *ONE_PUSH(b->cx->arena, &b->file->globals) = out;
    return true;
}

typedef bool OnBinding(void *ctx, const Binding *g);

/* Every binding of a declaration with the variables that it declares. */
static bool each_binding(Build *b, const AstDecl *var, OnBinding *see, void *ctx) {
    uint32_t next = 0;
    bool ok = true;
    for (uint32_t i = 0; i < var->as.var_decl.binding_count; i++) {
        Binding g = {.var = var, .ast = &var->as.var_decl.bindings[i], .number = i};
        Names names = {0};
        if (!pattern_names(b, var, g.ast->pattern, &next, &names)) return false;
        g.names = names.vars.items;
        g.name_count = names.vars.count;
        ok = see(ctx, &g) && ok;
    }
    return ok;
}

static bool member_binding(void *ctx, const Binding *g) {
    Build *b = ctx;
    if (!g->name_count) return true;
    const Dcl *d = g->names[0];
    DclStorage s;
    if (!storage_of(b, d, &s) || !accessors(b, d, &s)) return false;
    bool in_type = tb_is_member(d);
    if (!s.stored || (in_type && !(d->flags & DCL_F_STATIC)) || (!in_type && b->is_main)) return true;
    return lazy_global(b, g);
}

/* ---- All declarations ---- */

static bool members(Build *b, const Dcl *d) {
    DclList list;
    if (!dcl_members(b->cx, d, &list)) return refuse(b, UNKNOWN, BASE, d->loc, "the members of a type are not known");
    bool ok = true;
    for (uint32_t i = 0; i < list.count; i++) ok = declaration(b, list.items[i]) && ok;
    return ok;
}

static bool subscript(Build *b, const Dcl *d) {
    DclStorage s;
    if (!storage_of(b, d, &s)) return false;
    return accessors(b, d, &s);
}

static bool declaration(Build *b, const Dcl *d) {
    switch (d->kind) {
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR:
            *ONE_PUSH(b->cx->arena, &b->file->types) = d;
            return members(b, d);
        case DCL_PROTOCOL:
            if (dcl_is_local(d)) *ONE_PUSH(b->cx->arena, &b->file->types) = d;
            return true;
        case DCL_EXTENSION: return members(b, d);
        case DCL_FUNC: case DCL_INIT: case DCL_DEINIT:
            if (has_written_body(d)) function(b, d);
            return true;
        case DCL_VAR:
            /* One Dcl per name, one round for all names of a declaration. */
            return !d->ast || d->sub || each_binding(b, d->ast, member_binding, b);
        case DCL_SUBSCRIPT: return !d->ast || subscript(b, d);
        default: return true;
    }
}

bool tb_local_type(TbFn *f, const Dcl *type) {
    if (!type || (!dcl_is_type(type) && type->kind != DCL_PROTOCOL)) return true;
    if (!f->file) return tb_refuse(f, UNSUPPORTED, CLIENT_BODIES, type->loc, "a body of another file declares a type");
    Build b = {.cx = f->cx, .tq = f->tq, .file = f->file};
    return declaration(&b, type);
}

/* ---- The main file ---- */

typedef struct Main {
    Build *b;
    TbFn f;
    ONE_VEC(TtStmt *) stmts;
} Main;

static void push_stmts(Main *m, TtStmt *const *list, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) *ONE_PUSH(m->b->cx->arena, &m->stmts) = list[i];
}

static bool main_statement(Main *m, AstStmt *s) {
    TtStmt *const *out = NULL;
    uint32_t count = 0;
    if (!tb_stmts(&m->f, &s, 1, &out, &count)) return false;
    push_stmts(m, out, count);
    return true;
}

static bool main_binding(void *ctx, const Binding *g) {
    Main *m = ctx;
    Build *b = m->b;
    DclStorage s;
    if (g->name_count) {
        if (!storage_of(b, g->names[0], &s)) return false;
        if (!s.stored) return true;
    }
    if (g->var->mods & MOD_ASYNC) {
        return refuse(b, UNSUPPORTED, STRUCTURED, g->var->loc, "an `async let` stands outside of a function");
    }
    const Ty *ty = binding_type(b, g);
    if (!ty) return false;
    TtStmt *let = tt_stmt(b->cx, TT_S_LET_VAR, g->ast->pattern->loc);
    if (g->ast->init) {
        if (g->name_count && !no_gaps(b, g->names[0])) return false;
        let->as.let_var.init = tb_result(&m->f, g->ast->init, ty);
        if (!let->as.let_var.init) return false;
    } else if (has_optional_type(g)) {
        let->as.let_var.init = nil_value(&m->f, ty, g->ast->pattern->loc);
    }
    let->as.let_var.pat = binding_pattern(&m->f, g, ty);
    if (!let->as.let_var.pat) return false;
    push_stmts(m, &let, 1);
    TtGlobal out = {.vars = g->names, .var_count = g->name_count, .pat = let->as.let_var.pat, .top_level = true};
    if (g->name_count) *ONE_PUSH(b->cx->arena, &b->file->globals) = out;
    return true;
}

static bool main_part(Main *m, const AstDecl *d) {
    switch (d->kind) {
        case DECL_STMT: return main_statement(m, d->as.stmt_decl.stmt);
        case DECL_VAR:
        case DECL_LET: return each_binding(m->b, d, main_binding, m);
        case DECL_POUND_EXPR: return refuse(m->b, UNSUPPORTED, MACROS, d->loc, "a macro is not expanded");
        default: return true;
    }
}

static TtBody *main_body(Build *b) {
    OneCx *cx = b->cx;
    SourceFile *source = cx->source;
    const bool is_async = dcl_script_waits(cx, cx->file);
    const Dcl *actor = dcl_known(cx, DCL_K_MAIN_ACTOR), *error = dcl_known(cx, DCL_K_ERROR);
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    if (is_async || cx->options->language_mode >= 6 || cx->options->default_main_actor) {
        if (!actor) refuse(b, UNKNOWN, ISOLATION, one_no_loc(), "the main actor of top-level code is not known");
        else body->iso = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = ty_nominal(cx, actor, NULL, 0)};
        body->refused = !actor;
    }
    TyFunc type = {.result = ty_void(cx), .escaping = true, .async = is_async};
    if (error) type.thrown = ty_exist(cx, &error, 1, NULL, false, NULL, 0);
    body->type = ty_func(cx, &type);
    Main m = {.b = b};
    tb_open(&m.f, cx, b->tq, b->file, NULL, body, dcl_this_module(cx), ty_void(cx), true);
    for (uint32_t i = 0; i < source->decl_count; i++)
        if (!main_part(&m, source->decls[i])) tb_failed(&m.f);
    if (m.stmts.count) {
        SrcLoc first = one_no_loc();
        (void)b->tq->gaps(b->tq->ctx, dcl_this_module(cx), 0, &first);
    }
    body->stmts = m.stmts.items;
    body->stmt_count = m.stmts.count;
    tb_close(&m.f);
    return body;
}

/* ---- What others ask for ---- */

TtFile *tt_build_file(OneCx *cx, const TqApi *tq) {
    if (!tq) return NULL;
    Build b = {.cx = cx, .tq = tq, .file = ONE_NEW(cx->arena, TtFile), .is_main = one_is_script_file(cx->module, cx->file)};
    DclList top;
    if (!dcl_top_level(cx, cx->file, &top)) {
        refuse(&b, UNKNOWN, BASE, one_no_loc(), "the declarations of the file are not known");
        return NULL;
    }
    for (uint32_t i = 0; i < top.count; i++) (void)declaration(&b, top.items[i]);
    if (b.is_main && cx->source) b.file->main = main_body(&b);
    return b.file;
}

TtBody *tt_build_body(OneCx *cx, const TqApi *tq, const Dcl *func) {
    return tq && func ? tb_func(cx, tq, NULL, NULL, func) : NULL;
}

TtBody *tt_build_value(OneCx *cx, const TqApi *tq, const AstExpr *e, const Ty *want, const Dcl *scope) {
    if (!tq || !e || !scope) return NULL;
    TtFile *file = scope->image || scope->file != cx->file ? NULL : ONE_NEW(cx->arena, TtFile);
    TtBody *body = tb_initial_value(cx, tq, file, scope, e, want);
    if (body->refused || body->stmt_count != 1) return NULL;
    if (file && file->types.count) {
        body->beside = file;
        if (!tt_check_numbers(cx, file)) return NULL;
    }
    return scope->image || tt_check_numbers_in(cx, body) ? body : NULL;
}
