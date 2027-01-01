/*
 * expand.c: runs the passes that rewrite syntax trees, in the one order that keeps the meaning, and notes what they
 * used. See expand.h for the steps.
 *
 *   macros       see the code as it was written, and what they add may use all the rest
 *   wrappers     what is left of a wrapped property is a stored one and a computed one
 *   derived      members are made from the stored properties of all files, `_x` of a wrapped one included, and under the
 *                names that are in the source: so before `lazy` gives them others
 *   lazy
 *   short forms  `if let x`, `[x]`
 */
#include "attr_words.h"
#include "expand_internal.h"
#include "mx.h"
#include "macro_expand.h"
#include "typecheck.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---- Whose file it is ----
 * pipe_open hands what is noted in `cx` over to the file that it asks about. Derived members need all files at once,
 * so all are expanded when the first one is asked for, and what concerns the others is put into their records here. */

typedef struct Turn {
    uint32_t file, refusals;
    SourceFile *source;
    uint8_t cap_used[ONE_CAP_COUNT];
} Turn;

static Turn begin_file(OneCx *cx, uint32_t index) {
    Turn t = {.file = cx->file, .refusals = cx->refusals.count, .source = cx->source};
    memcpy(t.cap_used, cx->cap_used, sizeof(t.cap_used));
    memset(cx->cap_used, 0, sizeof(cx->cap_used));
    cx->file = index;
    cx->source = cx->module->files[index].source;
    return t;
}

static void end_file(OneCx *cx, const Turn *t) {
    OneFile *f = &cx->module->files[cx->file];
    bool other = cx->file != t->file;
    for (uint32_t i = t->refusals; other && i < cx->refusals.count; i++) {
        *ONE_PUSH(cx->module->arena, &f->refusals) = cx->refusals.items[i];
    }
    if (other) cx->refusals.count = t->refusals;
    for (uint32_t c = 0; c < ONE_CAP_COUNT; c++) {
        if (other) f->cap_used[c] |= cx->cap_used[c];
        cx->cap_used[c] = t->cap_used[c] | (other ? 0 : cx->cap_used[c]);
    }
    cx->file = t->file;
    cx->source = t->source;
}

/* ---- What a file uses, before anything is rewritten ---- */

typedef struct Uses {
    OneCx *cx;
    OneFacts *facts;
    bool attached, freestanding, wrappers, lazy;
    const AstAttr *borrowed;           /* the first one with the name of a macro that macro_expand.c knows, but another meaning */
    ONE_VEC(uint32_t) other_attrs;     /* offsets of attributes that the next steps judge, sorted */
} Uses;

/* macro_expand.c goes by these names. What they mean is said by the declaration: nothing at all, or another macro. */
static bool is_borrowed(OneCx *cx, StrView name, DclAttr role, const Dcl *d) {
    static const char *const k_known[][2] = {
        {"Observable", "ObservationMacros.ObservableMacro"}, {"Entry", "SwiftUIMacros.EntryMacro"},
        {"OptionSet", "SwiftMacros.OptionSetMacro"},
    };
    for (uint32_t i = 0; i < name.len; i++) {
        if (name.ptr[i] == '<' || name.ptr[i] == '(') name.len = i;
    }
    while (name.len && isspace((unsigned char)name.ptr[name.len - 1])) name.len--;
    for (uint32_t i = name.len; i > 0; i--) {
        if (name.ptr[i - 1] != '.' && name.ptr[i - 1] != '@' && name.ptr[i - 1] != ':') continue;
        name = sv_make(name.ptr + i, name.len - i);
        break;
    }
    for (size_t i = 0; i < sizeof(k_known) / sizeof(k_known[0]); i++) {
        if (!sv_eq_cstr(name, k_known[i][0])) continue;
        const char *impl = role == DCL_ATTR_MACRO && d ? dcl_macro_impl(cx, d) : NULL;
        return !impl || strcmp(impl, k_known[i][1]) != 0;
    }
    return false;
}

/* `on`: the declaration that they stand on, NULL for a parameter. */
static void note_attrs(Uses *u, const AstAttrList *attrs, const AstDecl *on) {
    for (uint32_t i = 0; i < attrs->count; i++) {
        const Dcl *d = NULL;
        DclAttr role = one_facts_attr(u->facts, &attrs->items[i], &d);
        u->attached |= role == DCL_ATTR_MACRO;
        const char *why = role == DCL_ATTR_MACRO && d ? one_facts_misused(u->facts, &attrs->items[i], d, on) : NULL;
        if (why) one_refuse(u->cx, ONE_DESUGAR, ONE_WHY_SOURCE, ONE_CAP_MACROS, attrs->items[i].loc, "%s", why);
        u->wrappers |= role == DCL_ATTR_WRAPPER;
        if (role == DCL_ATTR_BUILT_IN) continue;
        if (!u->borrowed && is_borrowed(u->cx, attrs->items[i].name, role, d)) u->borrowed = &attrs->items[i];
        *ONE_PUSH(u->cx->scratch, &u->other_attrs) = attrs->items[i].loc.offset;
    }
}

static void note_params(Uses *u, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) note_attrs(u, &params[i].attrs, NULL);
}

static DsWalk note_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Uses *u = ctx;
    const AstDecl *d = *slot;
    (void)scope;
    if (d->kind == DECL_MACRO) {       /* nothing in it is a use, and macro_expand.c reports its attributes */
        for (uint32_t i = 0; i < d->attrs.count; i++) *ONE_PUSH(u->cx->scratch, &u->other_attrs) = d->attrs.items[i].loc.offset;
        return DS_SKIP;
    }
    note_attrs(u, &d->attrs, d);
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        note_params(u, d->as.func_decl.params, d->as.func_decl.param_count);
    }
    u->freestanding |= d->kind == DECL_POUND_EXPR && !one_is_expanded(d);
    u->lazy |= d->kind == DECL_VAR && (d->mods & MOD_LAZY) != 0;
    return DS_GO;
}

/* Those that every later stage knows: they are values of the place where they stand, or names. */
static bool is_language_pound(StrView name) {
    static const char *const k_names[] = {
        "#file", "#fileID", "#filePath", "#line", "#column", "#function", "#dsohandle", "#selector", "#keyPath",
        "#available", "#unavailable", "#isolation", "#colorLiteral", "#imageLiteral", "#fileLiteral", "#_hasSymbol",
    };
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (sv_eq_cstr(name, k_names[i])) return true;
    }
    return false;
}

static DsWalk note_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Uses *u = ctx;
    const AstExpr *e = *slot;
    (void)scope;
    if (e->kind != EXPR_POUND_EXPR) return DS_GO;
    u->freestanding |= !e->as.pound.macro && !e->as.pound.choice_count && !is_language_pound(e->as.pound.name);
    return DS_GO;
}

static int by_offset(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static Uses uses_of(OneCx *cx, OneFacts *facts, SourceFile *file) {
    Uses u = {.cx = cx, .facts = facts};
    ds_walk_file(&(DsVisitor){.ctx = &u, .decl = note_decl, .expr = note_expr}, file);
    if (u.other_attrs.count > 1) qsort(u.other_attrs.items, u.other_attrs.count, sizeof(uint32_t), by_offset);
    return u;
}

/* ---- Macros ---- */

static bool has_attr_at(const Uses *u, SrcLoc loc) {
    const uint32_t *items = u->other_attrs.items;
    return items && bsearch(&loc.offset, items, u->other_attrs.count, sizeof(uint32_t), by_offset);
}

/* macro_expand.c does not know what is declared elsewhere and reports every attribute and `#name` that it has left in
 * the tree. The next pass and one_expand_verify judge those. What it says of anything else is a refusal. */
static void take_reports(OneCx *cx, const Uses *u, const MacroExpandResult *result) {
    for (uint32_t i = 0; i < result->diag_count; i++) {
        const MacroDiag *d = &result->diags[i];
        if (d->kind != MACRO_DIAG_ERROR && (sv_starts_with_cstr(d->name, "#") || has_attr_at(u, d->loc))) continue;
        one_refuse(cx, ONE_DESUGAR, d->kind == MACRO_DIAG_ERROR ? ONE_WHY_SOURCE : ONE_WHY_UNSUPPORTED,
                   ONE_CAP_MACROS, d->loc, "a macro of the libraries cannot be expanded here");
    }
}

/* What a macro takes that expands to nothing is still checked by stock, and here by nobody else. */
static bool has_plain_args(OneCx *cx, const AstAttr *attr) {
    DsCtx c;
    AstCallArg *args;
    uint32_t count;
    ds_init(&c, cx->arena, NULL);
    if (!ds_parse_attr_args(&c, attr, &args, &count)) return false;
    for (uint32_t i = 0; i < count; i++)
        if (args[i].value->kind != EXPR_STRING) return false;
    return true;
}

typedef struct Drop {
    OneCx *cx;
    OneFacts *facts;
} Drop;

/* The attached macros that ds_macros leaves without a word expand to nothing. */
static DsWalk drop_macros(void *ctx, AstDecl **slot, const DsScope *scope) {
    const Drop *drop = ctx;
    AstAttrList *attrs = &(*slot)->attrs;
    uint32_t kept = 0;
    (void)scope;
    for (uint32_t i = 0; i < attrs->count; i++) {
        const Dcl *d = NULL;
        if (one_facts_attr(drop->facts, &attrs->items[i], &d) != DCL_ATTR_MACRO) {
            attrs->items[kept++] = attrs->items[i];
        } else if (!has_plain_args(drop->cx, &attrs->items[i])) {
            one_refuse(drop->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, attrs->items[i].loc,
                       "an argument of a macro that expands to nothing is not checked");
        }
    }
    attrs->count = kept;
    return DS_GO;
}

static void expand_macros(OneCx *cx, const Uses *u, DsCtx *c, SourceFile *file) {
    if (!u->attached && !u->freestanding) return;
    if (u->borrowed) {
        one_refuse(cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, u->borrowed->loc,
                   "an attribute has the name of a macro of the libraries and is not known to mean it");
        return;
    }
    const OneFile *f = &cx->module->files[cx->file];
    const char *slash = strrchr(f->path, '/');
    const char *id = one_printf(cx->arena, "%s/%s", cx->options->module_name, slash ? slash + 1 : f->path);
    MacroConfig cfg;
    macro_config_init_defaults(&cfg);
    cfg.file_path = f->path;
    cfg.file_id = id;
    cfg.file_name = one_has_6(cx->options, "ConciseMagicFile") ? id : f->path;
    cfg.module_name = cx->options->module_name;
    if (cx->options->language_mode == 4) {
        cfg.swift_major = 4;
        cfg.swift_minor = cx->options->language_mode_minor == 2 ? 2 : 1;
        cfg.swift_patch = cx->options->language_mode_minor == 2 ? 0 : 50;
    } else if (cx->options->language_mode == 5) {
        cfg.swift_major = 5;
        cfg.swift_minor = 10;
        cfg.swift_patch = 0;
    } else {
        cfg.swift_major = (int)cx->options->language_mode;
        cfg.swift_minor = 4;
        cfg.swift_patch = 4;
    }
    cfg.infers_types = one_facts(u->facts)->infers_types;
    cfg.type_into_value = one_facts(u->facts)->type_into_value;
    cfg.type_ctx = one_facts(u->facts)->ctx;
    cfg.previews_belong = true;
    cfg.emit_entry_modify = true;
    MacroExpandResult result = {0};
    macro_expand_file(cx->arena, file, &cfg, &result);
    bool observed = result.stats.observable_classes_expanded > 0;
    if (observed) cx->cap_used[ONE_CAP_OBSERVATION] = 1;
    take_reports(cx, u, &result);
    if (ds_macros(c, file)) ds_walk_file(&(DsVisitor){.ctx = &(Drop){cx, u->facts}, .decl = drop_macros}, file);
    /* A class that is observed and nothing else counts as that alone. */
    if (!observed || c->rewrites > 0 || c->refusal_count > 0 ||
        result.stats.entry_props_expanded > 0 || result.stats.option_sets_expanded > 0) {
        cx->cap_used[ONE_CAP_MACROS] = 1;
    }
}

/* ---- One pass after the other ---- */

typedef bool (*Pass)(DsCtx *c, SourceFile *file);

/* `next_id` runs on from pass to pass, so that no two of them make the same name. */
static void run_pass(OneCx *cx, const OneFacts *facts, Pass pass, OneCap cap, bool used, uint32_t *next_id) {
    DsCtx c;
    ds_init(&c, cx->arena, one_facts(facts));
    c.swift_major = (int)cx->options->language_mode;
    c.next_id = *next_id;
    bool ok = pass(&c, cx->source);
    *next_id = c.next_id;
    if (used || !ok || c.rewrites > 0) cx->cap_used[cap] = 1;
    if (one_take_refusals(cx, &c, cap) && !ok) one_refuse(cx, ONE_DESUGAR, ONE_WHY_BUG, cap, one_no_loc(), "a pass failed without a reason");
}

/* Whether a pass has worked on the file `cx->file`: new code may have patterns in the parser's own form. */
static bool has_new_code(const OneCx *cx) {
    static const OneCap k_caps[] = {ONE_CAP_MACROS, ONE_CAP_OBSERVATION, ONE_CAP_WRAPPERS, ONE_CAP_ACCESSORS,
                                    ONE_CAP_DERIVED, ONE_CAP_CODABLE};
    for (size_t i = 0; i < sizeof(k_caps) / sizeof(k_caps[0]); i++) {
        if (cx->cap_used[k_caps[i]] || cx->module->files[cx->file].cap_used[k_caps[i]]) return true;
    }
    return false;
}

static void expand_macros_and_wrappers(OneCx *cx, OneFacts *facts, uint32_t *next_id) {
    Uses u = uses_of(cx, facts, cx->source);
    DsCtx c;
    ds_init(&c, cx->arena, one_facts(facts));
    c.swift_major = (int)cx->options->language_mode;
    c.source = cx->module->files[cx->file].text;
    c.no_image_handle = true;
    expand_macros(cx, &u, &c, cx->source);
    *next_id = c.next_id;
    (void)one_take_refusals(cx, &c, ONE_CAP_MACROS);
    /* Also behind a refusal: it holds back the type that it is about, not the others of the file. */
    run_pass(cx, facts, ds_property_wrappers, ONE_CAP_WRAPPERS, u.wrappers, next_id);
    /* The arguments of an attribute were text until now, and may have a `#if` of their own. */
    if (has_new_code(cx)) (void)one_choose_branches(cx, cx->source);
}

/* What a macro or a wrapper has added counts too, so this looks again. */
static void expand_lazy(OneCx *cx, OneFacts *facts, uint32_t *next_id) {
    Uses u = uses_of(cx, facts, cx->source);
    if (!u.lazy) return;
    cx->cap_used[ONE_CAP_ACCESSORS] = 1;
    run_pass(cx, facts, ds_lazy, ONE_CAP_ACCESSORS, true, next_id);
}

/* ---- Short forms ---- */

static AstExpr *name_expr(OneCx *cx, AstIdent name) {
    AstExpr *e = ONE_NEW(cx->arena, AstExpr);
    bool is_self = !name.backticked && sv_eq_cstr(name.name, "self");
    e->kind = is_self ? EXPR_SELF : EXPR_IDENT;
    e->loc = name.loc;
    if (!is_self) e->as.ident = name;
    return e;
}

/* `let x` as it stands in `if let x`. */
static const AstPattern *bound_name(const AstPattern *p) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    return p && p->kind == PAT_IDENT ? p : NULL;
}

static DsWalk lengthen_conditions(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    AstStmt *s = *slot;
    AstCondition *conds = NULL;
    uint32_t count = 0;
    if (s->kind == STMT_IF || s->kind == STMT_GUARD) {
        conds = s->as.if_stmt.conds;
        count = s->as.if_stmt.cond_count;
    } else if (s->kind == STMT_WHILE) {
        conds = s->as.while_stmt.conds;
        count = s->as.while_stmt.cond_count;
    }
    for (uint32_t i = 0; i < count; i++) {
        const AstPattern *name = bound_name(conds[i].pattern);
        if (conds[i].kind == COND_BINDING && !conds[i].expr && name) conds[i].expr = name_expr(ctx, name->as.ident);
    }
    return DS_GO;
}

static DsWalk lengthen_captures(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind != EXPR_CLOSURE) return DS_GO;
    for (uint32_t i = 0; i < (*slot)->as.closure.capture_count; i++) {
        AstCaptureItem *item = &(*slot)->as.closure.captures[i];
        if (!item->init) item->init = name_expr(ctx, item->name);
    }
    return DS_GO;
}

/* ---- Step 4 ---- */

static void note_derived(void *ctx, const AstDecl *where, OneCap cap) {
    OneCx *cx = ctx;
    /* A type in a function has no declaration yet; its members count for the file that is asked about. */
    const Dcl *d = dcl_of_ast(cx, where, 0);
    if (d && d->file < cx->module->file_count) cx->module->files[d->file].cap_used[cap] = 1;
    else cx->cap_used[cap] = 1;
}

static bool refused_before(const OneCx *cx, uint32_t file) {
    const OneRefusals *r = &cx->module->files[file].refusals;
    for (uint32_t i = 0; i < r->count; i++) {
        if (r->items[i].stage == ONE_DESUGAR || r->items[i].stage == ONE_PARSE) return true;
    }
    return false;
}

/* Legacy `@_frozen` is an alias for `@frozen`; normalize it so downstream stages treat both identically. */
static DsWalk normalize_attrs(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    AstAttrList *attrs = &(*slot)->attrs;
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (sv_eq_cstr(attrs->items[i].name, "@_frozen")) attrs->items[i].name = sv_from_cstr("@frozen");
    }
    return DS_GO;
}

static void expand_module(OneCx *cx) {
    uint32_t count = cx->module->file_count;
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        Turn t = begin_file(cx, i);
        mx_collect_file(cx);
        end_file(cx, &t);
    }
    mx_prefetch_collected(cx);
    for (uint32_t i = 0; i < count; i++) {
        Turn t = begin_file(cx, i);
        ok = mx_expand_file(cx) && ok;
        end_file(cx, &t);
    }
    if (!ok) return;                   /* what is left would only be refused once more */
    OneFacts *facts = cx->facts = one_facts_new(cx);
    uint32_t *next_ids = ONE_NEW_N(cx->arena, uint32_t, count);
    for (uint32_t i = 0; i < count; i++) {
        Turn t = begin_file(cx, i);
        expand_macros_and_wrappers(cx, facts, &next_ids[i]);
        end_file(cx, &t);
    }
    /* A type with something left that is not expanded gets no members: its stored properties are not all there. */
    one_derive_members(cx, facts, note_derived, cx);
    for (uint32_t i = 0; i < count; i++) {
        Turn t = begin_file(cx, i);
        expand_lazy(cx, facts, &next_ids[i]);
        ds_walk_file(&(DsVisitor){.ctx = cx, .decl = normalize_attrs, .stmt = lengthen_conditions, .expr = lengthen_captures}, cx->source);
        if (has_new_code(cx)) one_normal_forms(cx, cx->source);
        end_file(cx, &t);
    }
}

bool one_expand_decls(OneCx *cx, SourceFile *file, uint32_t index) {
    (void)file;
    if (index != 0) return true;
    uint32_t before = cx->refusals.count, before_there = cx->module->files[0].refusals.count;
    expand_module(cx);
    return cx->refusals.count == before && cx->module->files[0].refusals.count == before_there;
}

/* ---- Nothing is left ---- */

typedef struct Check {
    OneCx *cx;
    bool ok;
} Check;

static void left_over(Check *k, OneCap cap, SrcLoc loc, const char *what) {
    k->ok = one_refuse(k->cx, ONE_DESUGAR, ONE_WHY_BUG, cap, loc, "%s was left by the expansion", what);
}

static void check_attrs(Check *k, const AstAttrList *attrs, const DsScope *scope, bool in_body) {
    if (attrs->count == 0) return;
    const Dcl *around = one_walk_scope(k->cx, scope);
    for (uint32_t i = 0; i < attrs->count; i++) {
        const Dcl *d = NULL;
        SrcLoc loc = attrs->items[i].loc;
        switch (dcl_attr_at(k->cx, &attrs->items[i], around, k->cx->file, in_body, &d)) {
            case DCL_ATTR_MACRO: left_over(k, ONE_CAP_MACROS, loc, "an attached macro"); break;
            case DCL_ATTR_WRAPPER: left_over(k, ONE_CAP_WRAPPERS, loc, "a property wrapper"); break;
            case DCL_ATTR_UNKNOWN:
                /* A type in a body has no Dcl yet, but the trees say what it is. */
                if (in_body && k->cx->facts && one_facts(k->cx->facts)->builder(k->cx->facts, &attrs->items[i])) break;
                if (in_body && k->cx->facts && one_facts(k->cx->facts)->wrapper(k->cx->facts, &attrs->items[i])) {
                    left_over(k, ONE_CAP_WRAPPERS, loc, "a property wrapper");
                    break;
                }
                k->ok = one_refuse(k->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, loc,
                                   "what an attribute refers to is not known");
                break;
            case DCL_ATTR_BUILT_IN: {
                const StrView name = attrs->items[i].name;
                if (attr_word(name) != ATTR_NOBODY) break;
                if (sv_eq_cstr(name, "@_frozen") || sv_eq_cstr(name, "@_unsafeSelfDependentResult")) break;
                k->ok = one_refuse(k->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, loc, "nothing here does what %.*s says",
                                   (int)name.len, name.ptr);
                break;
            }
            default: break;
        }
    }
}

/* `@section` and `@used` for anything but a variable that this file lays down: not a property that each value has. */
static void check_stored(Check *k, const AstDecl *d, const DsScope *scope) {
    /* A static stored property belongs to its type even when the type itself is local. */
    const AstDeclKind owner = scope && scope->decl ? scope->decl->kind : DECL_ERROR;
    const bool in_type = owner == DECL_STRUCT || owner == DECL_ENUM || owner == DECL_CLASS || owner == DECL_ACTOR ||
                         owner == DECL_EXTENSION || owner == DECL_PROTOCOL;
    const bool in_body = !in_type && one_walk_in_body(scope);
    bool stored = (d->kind == DECL_VAR || d->kind == DECL_LET) && !in_body;
    for (uint32_t b = 0; stored && b < d->as.var_decl.binding_count; b++) stored = !d->as.var_decl.bindings[b].accessor_count;
    const bool in_value = stored && in_type && !(d->mods & (MOD_STATIC | MOD_CLASS));
    for (uint32_t i = 0; (!stored || in_value) && k->ok && i < d->attrs.count; i++) {
        const StrView name = d->attrs.items[i].name;
        if (attr_word(name) != ATTR_STORED) continue;
        if (in_value)
            k->ok = one_refuse(k->cx, ONE_DESUGAR, ONE_WHY_SOURCE, ONE_CAP_BASE, d->attrs.items[i].loc,
                               "properties with attribute %.*s must be static", (int)name.len, name.ptr);
        else
            k->ok = one_refuse(k->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, d->loc, "nothing here does what %.*s says of this declaration",
                               (int)name.len, name.ptr);
    }
}

static void check_accessors(Check *k, const AstAccessor *accessors, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) check_attrs(k, &accessors[i].attrs, scope, true);
}

static DsWalk check_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Check *k = ctx;
    const AstDecl *d = *slot;
    if (d->kind == DECL_IF_CONFIG || one_is_unparsed_branch(d)) left_over(k, ONE_CAP_BASE, d->loc, "a #if");
    if (d->kind == DECL_POUND_EXPR && !one_is_expanded(d)) left_over(k, ONE_CAP_MACROS, d->loc, "a macro that declares something");
    check_attrs(k, &d->attrs, scope, one_walk_in_body(scope));
    check_stored(k, d, scope);
    for (uint32_t b = 0; (d->kind == DECL_VAR || d->kind == DECL_LET) && b < d->as.var_decl.binding_count; b++) {
        const AstPatternBinding *binding = &d->as.var_decl.bindings[b];
        check_accessors(k, binding->accessors, binding->accessor_count, scope);
    }
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
            check_attrs(k, &d->as.func_decl.params[i].attrs, scope, true);
        }
        check_accessors(k, d->as.func_decl.accessors, d->as.func_decl.accessor_count, scope);
    }
    return d->kind == DECL_MACRO ? DS_SKIP : DS_GO;
}

static DsWalk check_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    Check *k = ctx;
    const AstStmt *s = *slot;
    (void)scope;
    if (s->kind == STMT_IF_CONFIG) left_over(k, ONE_CAP_BASE, s->loc, "a #if");
    if (s->kind != STMT_SWITCH) return DS_GO;
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
        const AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
        if (sc->if_config_count > 0 || sc->directive) left_over(k, ONE_CAP_BASE, sc->loc, "a #if between cases");
    }
    return DS_GO;
}

static DsWalk check_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Check *k = ctx;
    const AstExpr *e = *slot;
    (void)scope;
    if (e->kind == EXPR_IF_CONFIG) left_over(k, ONE_CAP_BASE, e->loc, "a #if in a chain of members");
    if (one_is_directive(e)) left_over(k, ONE_CAP_BASE, e->loc, "an instruction to the compiler");
    else if (e->kind == EXPR_POUND_EXPR && !ast_is_expanded(e) && !e->as.pound.choice_count && !is_language_pound(e->as.pound.name)) {
        left_over(k, ONE_CAP_MACROS, e->loc, "a macro in an expression");
    }
    return DS_GO;
}

/* A file that is refused already may hold anything. */
bool one_expand_verify(OneCx *cx, const SourceFile *file) {
    const OneModule *m = cx->module;
    if (cx->file < m->file_count && m->files[cx->file].source == file && refused_before(cx, cx->file)) return true;
    Check k = {.cx = cx, .ok = true};
    SourceFile view = *file;           /* the walk takes slots that it could write to; these callbacks do not */
    ds_walk_file(&(DsVisitor){.ctx = &k, .decl = check_decl, .stmt = check_stmt, .expr = check_expr}, &view);
    return k.ok;
}

/* ---- Step 7: from inside the checker ----
 * The numbers of new names start at the place of the body in the source: an equal call gives an equal tree, and bodies
 * inside each other do not start at the same number. */

static void start_body(DsCtx *c, OneCx *cx, SrcLoc loc) {
    ds_init(c, cx->arena, NULL);
    c->swift_major = (int)cx->options->language_mode;
    c->next_id = loc.offset;
}

/* How `scope` can name the builder: by its name or, if that means something else there, with its module. */
static AstType *builder_name(OneCx *cx, const Dcl *scope, const Ty *builder, SrcLoc loc) {
    AstType *full = one_ast_type(cx, builder, scope, loc);
    if (!full || full->kind != TYPE_NAMED) return NULL;
    AstType *brief = ONE_NEW(cx->arena, AstType);
    *brief = *full;
    brief->as.named.base = NULL;
    if (dcl_resolve(cx, brief, scope) == builder) return brief;
    return dcl_resolve(cx, full, scope) == builder ? full : NULL;
}

bool one_expand_body(OneCx *cx, const Dcl *scope, AstStmt *const *stmts, uint32_t count, const Ty *builder,
                     AstStmt *const **out, uint32_t *out_count) {
    *out = stmts;
    *out_count = count;
    if (!builder) return true;
    SrcLoc loc = count > 0 ? stmts[0]->loc : one_no_loc();
    AstType *type = builder_name(cx, scope, builder, loc);
    const char *why = "the result builder cannot be named here";
    const Dcl *d = ty_decl(builder);
    const DsBuilder *b = type && d ? one_builder_facts(cx, d, type, &why) : NULL;
    if (!b) return one_refuse(cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_BUILDERS, loc, "%s", why);
    DsCtx c;
    start_body(&c, cx, loc);
    /* The checker keeps its answers by node, so each result has nodes of its own. */
    AstStmt **body = ONE_NEW_N(cx->arena, AstStmt *, count ? count : 1);
    for (uint32_t i = 0; i < count; i++) body[i] = ds_clone_stmt(&c, stmts[i]);
    bool ok = ds_apply_builder(&c, b, &body, &count, loc);
    if (!one_take_refusals(cx, &c, ONE_CAP_BUILDERS) || !ok) return false;
    *out = body;
    *out_count = count;
    return true;
}

AstExpr *one_interpolate(const void *data, Arena *arena, const AstExpr *e, AstExpr *start, AstExpr *result) {
    const OneModule *m = data;
    DsCtx c;
    ds_init(&c, arena, NULL);
    c.swift_major = (int)m->options->language_mode;
    c.next_id = e->loc.offset;
    AstExpr *made = ds_interpolate_with(&c, e, start, result);
    return c.refusal_count ? NULL : made;
}

const AstStmt *one_build(const void *data, Arena *arena, const TcBuildJob *job, const char **why) {
    static const struct {
        const char *name, *label, *other;      /* the method must exist with each label that is given */
        uint32_t bit;
    } k_methods[] = {
        {"buildBlock", NULL, NULL, DS_RB_BLOCK}, {"buildExpression", NULL, NULL, DS_RB_EXPRESSION},
        {"buildPartialBlock", "first", "accumulated", DS_RB_PARTIAL}, {"buildEither", "first", "second", DS_RB_EITHER},
        {"buildArray", NULL, NULL, DS_RB_ARRAY}, {"buildFinalResult", NULL, NULL, DS_RB_FINAL},
        {"buildLimitedAvailability", NULL, NULL, DS_RB_LIMITED}, {"buildOptional", NULL, NULL, DS_RB_OPTIONAL},
    };
    const OneModule *m = data;
    DsBuilder b = {.spell = job->spell, .spell_data = job->data, .block_arity_max = job->block_arity,
                   .block_arity_zero = job->block_arity_zero, .optional_name = "buildOptional"};
    for (size_t i = 0; i < sizeof(k_methods) / sizeof(k_methods[0]); i++) {
        if (job->has(job->data, k_methods[i].name, k_methods[i].label) &&
            (!k_methods[i].other || job->has(job->data, k_methods[i].name, k_methods[i].other))) b.has |= k_methods[i].bit;
    }
    if (!(b.has & DS_RB_OPTIONAL) && job->has(job->data, "buildIf", NULL)) {
        b.has |= DS_RB_OPTIONAL;
        b.optional_name = "buildIf";
    }
    DsCtx c;
    ds_init(&c, arena, NULL);
    c.swift_major = (int)m->options->language_mode;
    c.next_id = job->loc.offset;
    AstStmt **body = ARENA_ALLOC_N(arena, AstStmt *, job->count + 1);
    if (job->count) memcpy(body, job->body, sizeof(*body) * job->count);
    uint32_t count = job->count;
    const bool ok = ds_apply_builder(&c, &b, &body, &count, job->loc);
    if (!ok || c.refusal_count) {
        if (c.refusal_count) *why = c.refusals[0].why;
        return NULL;
    }
    AstStmt *all = ds_stmt(&c, STMT_DO, job->loc);
    all->as.do_stmt.body = body;
    all->as.do_stmt.body_count = count;
    return all;
}

static const AstExpr *expand_string(OneCx *cx, const Dcl *scope, const AstExpr *e, const Ty *type) {
    AstType *written = one_ast_type(cx, type, scope, e->loc);
    if (!written) {
        one_refuse(cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_INTERPOLATION, e->loc,
                   "the type of an interpolated string cannot be written down");
        return NULL;
    }
    DsCtx c;
    start_body(&c, cx, e->loc);
    const AstExpr *made = ds_interpolate(&c, e, written);
    return one_take_refusals(cx, &c, ONE_CAP_INTERPOLATION) ? made : NULL;
}

const AstExpr *one_expand_expr(OneCx *cx, const Dcl *scope, const AstExpr *e, const Ty *type) {
    if (e->kind == EXPR_STRING_INTERP) {
        if (type) return expand_string(cx, scope, e, type);
        one_refuse(cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_INTERPOLATION, e->loc,
                   "the type of an interpolated string is not given");
        return NULL;
    }
    if (e->kind != EXPR_POUND_EXPR || is_language_pound(e->as.pound.name)) return e;
    one_refuse(cx, ONE_DESUGAR, ONE_WHY_TODO, ONE_CAP_MACROS, e->loc, "macros in expressions are not expanded one by one");
    return NULL;
}

/* ---- Default arguments of the libraries ---- */

typedef struct Alone { OneCx *cx; const Dcl *scope; } Alone;

/* What the name of the macro means where the default argument is written: in the library, or in a file of this module. */
static DsMacroAnswer macro_of_default(void *ctx, const DsMacroUse *use, DsMacroImpls *out) {
    const Alone *a = ctx;
    const DclReach home = dcl_home(a->cx, a->scope);
    const bool built = dcl_built_here(a->scope);
    const bool own = home == DCL_HERE || home == DCL_SIBLING || built;
    const StrView module = use->module.len || own ? use->module : dcl_module_of(a->scope)->name;
    DclList found;
    const char **type = ONE_NEW(a->cx->arena, const char *);
    *out = (DsMacroImpls){.types = type, .why = "which macro a default argument means is not known"};
    const bool ok = built ? dcl_macros_of(a->cx, a->scope, module, use->name, true, &found)
                          : dcl_macros(a->cx, own ? a->scope->file : a->cx->file, module, use->name, true, &found);
    if (!ok) return DS_MACRO_UNKNOWN;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *macro = found.items[i];
        if (macro->ast && !one_macro_takes(macro->ast, use->pound)) continue;
        const char *impl = dcl_macro_impl(a->cx, macro);
        if (!impl || (out->count && strcmp(*type, impl) != 0)) return DS_MACRO_UNKNOWN;
        *type = impl;
        out->count = 1;
    }
    return out->count ? DS_MACRO_KNOWN : DS_MACRO_UNKNOWN;
}

void one_expand_defaults(OneCx *cx, const Dcl *func, AstDecl *d) {
    if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return;
    Alone alone = {cx, func};
    const DsFacts facts = {.ctx = &alone, .macro_impl = macro_of_default};
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        AstExpr *e = d->as.func_decl.params[i].default_val;
        if (!e || e->kind != EXPR_POUND_EXPR || ast_is_expanded(e) || is_language_pound(e->as.pound.name)) continue;
        DsCtx c;
        ds_init(&c, cx->module->arena, &facts);     /* the tree is kept for all files */
        c.swift_major = (int)cx->options->language_mode;
        c.next_id = e->loc.offset;
        c.no_image_handle = true;
        (void)ds_default_macro(&c, e);              /* if not, a call that leaves the argument out is refused */
    }
}
