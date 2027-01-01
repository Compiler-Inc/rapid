/*
 * lw_file.c: which functions a file defines. What has a body comes first, in the order of the source; then what
 * declarations bring along without one: implicit inits and deinits, accessors, initial values, default arguments. A
 * function that cannot be made is marked and does not keep the others from being tried.
 */
#include "lw_whole.h"
#include "tq.h"

#include <string.h>

/* ---- Making and calling functions by name ---- */

static LwFn *no_function(IrModule *m, SrcLoc loc, const char *what, const char *why) {
    one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, loc, "the %s of a function is not known%s%s", what,
               why ? ", " : "", why ? why : "");
    return NULL;
}

LwFn *wf_open(IrModule *m, TlFuncRef ref, const GenSig *generics, SrcLoc loc, SrcLoc end) {
    OneCx *cx = m->cx;
    const char *symbol = sym_func(cx, ref);
    if (!symbol) return no_function(m, loc, "symbol", NULL);
    const IrSig *sig = tl_sig_of(cx, ref);
    if (!sig) return no_function(m, loc, "signature", tl_sig_gap(cx, ref));
    SymLink link;
    if (!sym_link(cx, ref, &link)) return no_function(m, loc, "linkage", NULL);
    IrFunc *func = ir_func(m, symbol, link.linkage, sig, ref.decl);
    if (!func) return NULL;
    func->linkage = link.linkage;
    func->decl = ref.decl;
    func->file = ref.decl->file;
    func->entry = (uint8_t)ref.entry;
    func->generics = generics;
    func->loc = loc;
    func->end = end;
    func->is_transparent = (ref.decl->flags & DCL_F_TRANSPARENT) != 0;
    return lw_begin(m, func, loc);
}

bool wf_call(LwFn *f, TlFuncRef ref, const Substs *subs, LwVal *args, uint32_t count, const Ty *result, LwWant want,
             LwVal *out) {
    IrFunc *func = lw_func(f, ref);
    if (!func) return false;
    const LwCallee callee = {.func = irb_func_ref(&f->b, func), .sig = func->sig, .subs = subs,
                             .pattern = tl_of_decl(f->cx, ref.decl)};
    return lw_apply(f, &callee, args, count, NULL, func->sig->error != NULL, result, want, out);
}

LwVal *wf_params(LwFn *f, uint32_t *count) {
    const IrSig *sig = f->func->sig;
    uint32_t first = sig->caller_iso ? 1u : 0u;
    LwVal *all = ONE_NEW_N(f->cx->arena, LwVal, sig->param_count + 1);
    for (uint32_t i = first; i < sig->param_count; i++) all[i - first] = lw_param(f, i);
    *count = sig->param_count - first;
    return all;
}

const Dcl *wf_param(OneCx *cx, const Dcl *owner, const char *name, const Ty *type) {
    const Dcl like = {.kind = DCL_PARAM, .flags = DCL_F_IMPLICIT | DCL_F_LET, .name = sv_from_cstr(name), .parent = owner,
                      .loc = owner->loc, .file = owner->file};
    return dcl_add_fact(cx, &like, type, NULL, NULL, 0, NULL, (DclIso){.kind = DCL_ISO_NONE});
}

const Dcl *wf_optional_case(LwFn *f, bool some) {
    const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList cases;
    if (optional && dcl_cases(f->cx, optional, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++) {
            if (sv_eq_cstr(cases.items[i]->name, some ? "some" : "none")) return cases.items[i];
        }
    }
    lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_OPTIONALS, f->b.loc, "the cases of Optional are not known");
    return NULL;
}

void wf_store_first(LwFn *f, LwVal v, IrValue *addr) {
    if (!ty_is(addr->ty, TY_REF) || (v.v && ty_is(v.v->ty, TY_REF))) { lw_put(f, v, addr); return; }
    IrValue *const both[2] = {lw_borrowed(f, v), addr};
    irb_inst(&f->b, IR_STORE_REF_OP, both, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
}

/* ---- Values that a declaration states ---- */

static bool lower_beside(IrModule *m, const TtFile *file);

/* The same to be lowered, once: the types that the text declares are lowered here. */
static TtBody *body_of_text(IrModule *m, const Dcl *decl, const AstExpr *value, const Ty *type, const Ty *written) {
    TtBody *body = tt_text_tree_as(m->cx, decl, value, type, written);
    return body && (!body->beside || lower_beside(m, body->beside)) ? body : NULL;
}

TtBody *wf_value_body(IrModule *m, const Dcl *decl, const AstExpr *value, const Ty *type) {
    return body_of_text(m, decl, value, type, type);
}

/* ---- Default arguments ---- */

static bool refuse_default(OneCx *cx, const Dcl *func, OneWhy why, const char *text) {
    return one_refuse(cx, ONE_LOWER, why, ONE_CAP_BASE, func->loc, "%s", text);
}

/* The memberwise init takes a property's initial value from the property. */
static bool default_of_field(IrModule *m, const Dcl *init, uint32_t param, const DclParam *p) {
    OneCx *cx = m->cx;
    const Dcl *type = dcl_nominal(cx, init), *field = NULL;
    const Ty *instance = type ? dcl_self_type(cx, type) : NULL;
    const GenSig *sig;
    DclList named;
    if (!ty_known(instance) || !dcl_lookup(cx, type, p->name, &named) || !dcl_sig(cx, init, &sig)) {
        return refuse_default(cx, init, ONE_WHY_UNKNOWN, "the stored properties of a type are not known");
    }
    for (uint32_t i = 0; i < named.count; i++) {
        const Dcl *d = named.items[i];
        if (d->kind == DCL_VAR && d->parent == type && !(d->flags & DCL_F_STATIC)) field = d;
    }
    if (!field) return refuse_default(cx, init, ONE_WHY_TODO, "a default argument that is no initial value of a property");
    LwFn *f = wf_open(m, (TlFuncRef){.decl = init, .entry = TL_ENTRY_DEFAULT_ARG, .index = param}, sig, init->loc, init->loc);
    if (!f) return false;
    LwVal v;
    if (wf_initial(f, field, instance, lw_want(LW_OWNED), &v)) lw_return(f, v);
    return lw_end(f);
}

bool lw_default_arg(IrModule *m, const Dcl *func, uint32_t param) {
    OneCx *cx = m->cx;
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, func, &params, &count) || param >= count) {
        return refuse_default(cx, func, ONE_WHY_UNKNOWN, "the parameters of a function with default arguments are not known");
    }
    const DclParam *p = &params[param];
    const bool copied = p->def == DCL_DEF_CLIENT && p->expr && dcl_shares_defaults(cx, func);
    if (p->def != DCL_DEF_GENERATOR && !copied) return refuse_default(cx, func, ONE_WHY_BUG, "this default argument has no function");
    if (func->kind == DCL_INIT && (func->flags & DCL_F_IMPLICIT)) return default_of_field(m, func, param, p);
    if (!p->expr) return refuse_default(cx, func, ONE_WHY_UNKNOWN, "the text of a default argument is not known");
    const Ty *type = tq_default_type(cx, func, param);
    if (!ty_known(type)) return refuse_default(cx, func, ONE_WHY_UNKNOWN, "the type of a default argument is not known");
    const Ty *written = p->autoclosure && ty_is(type, TY_FUNC) ? type->as.func.result : type;
    /* those of a case have no declaration */
    const TtBody *body = body_of_text(m, p->decl ? p->decl : func, p->expr, type, written);
    if (body && body->beside && p->decl) return refuse_default(cx, func, ONE_WHY_SOURCE, "a type cannot be nested inside a default argument value");
    return body && lw_body(m, body, (TlFuncRef){.decl = func, .entry = TL_ENTRY_DEFAULT_ARG, .index = param});
}

bool lw_make_default_arg(IrModule *m, RqItem *item) {
    const IrFunc *known = ir_find_func(m, item->symbol);
    if (known && !known->is_declaration) return !known->refused;             /* lw_file was here first */
    return lw_default_arg(m, item->key.decl, item->key.number);
}

/* ---- Bodies ---- */

typedef struct File {
    IrModule *m;
    const Dcl **slots;                                       /* declarations with a body of their own, by hash */
    uint32_t mask;
} File;

static uint32_t slot_of(const File *w, const Dcl *d) {
    uint32_t i = (d->id * 2654435769u) & w->mask;
    while (w->slots[i] && w->slots[i] != d) i = (i + 1) & w->mask;
    return i;
}

static bool has_body(const File *w, const Dcl *d) { return w->slots[slot_of(w, d)] != NULL; }

static void note_bodies(File *w, const TtFile *file) {
    uint32_t cap = 16;
    while (cap < (file->bodies.count + file->globals.count) * 2) cap *= 2;
    w->slots = ONE_NEW_N(w->m->cx->arena, const Dcl *, cap);
    w->mask = cap - 1;
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const Dcl *d = file->bodies.items[i]->decl;
        if (d) w->slots[slot_of(w, d)] = d;
    }
    for (uint32_t i = 0; i < file->globals.count; i++) {
        const TtGlobal *g = &file->globals.items[i];
        if (g->var_count) w->slots[slot_of(w, g->vars[0])] = g->vars[0];
    }
}

static bool has_cdecl_attr(const Dcl *d) {
    if (!d || !d->ast) return false;
    for (uint32_t i = 0; i < d->ast->attrs.count; i++) {
        if (sv_eq_cstr(d->ast->attrs.items[i].name, "@_cdecl") ||
            sv_eq_cstr(d->ast->attrs.items[i].name, "@c")) return true;
    }
    return false;
}

static bool lower_body(IrModule *m, const TtBody *body) {
    const Dcl *d = body->decl;
    if (body->refused) return false;                         /* the reason was given when the tree was built */
    if (!d) return one_refuse(m->cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_BASE, body->loc, "a body of the file without a declaration");
    if (d->kind == DCL_INIT) return lw_init(m, body, d);
    if (d->kind == DCL_DEINIT) return lw_deinit(m, body, d->parent);
    if (d->kind == DCL_ACCESSOR && d->acc == DCL_INIT_ACC) return lw_init_accessor(m, body);
    bool ok = lw_body(m, body, (TlFuncRef){.decl = d, .entry = TL_ENTRY_SELF});
    if (ok && d->kind == DCL_FUNC && has_cdecl_attr(d)) ok = lw_make_cdecl_thunk(m, d);
    return ok;
}

/* ---- What declarations bring along ---- */

__attribute__((weak)) bool lw_is_default_executor(OneCx *cx, const Dcl *var) {
    (void)cx;
    return !var->ast && (var->flags & DCL_F_IMPLICIT) && var->parent && var->parent->kind == DCL_ACTOR &&
           sv_eq_cstr(var->name, "unownedExecutor");
}

__attribute__((weak)) bool lw_default_executor(IrModule *m, const Dcl *var) {
    return one_refuse(m->cx, ONE_LOWER, ONE_WHY_TODO, ONE_CAP_ACTORS, var->loc, "the getter of unownedExecutor");
}

__attribute__((weak)) bool lw_init_accessor(IrModule *m, const TtBody *body) {
    return one_refuse(m->cx, ONE_LOWER, ONE_WHY_TODO, ONE_CAP_ACCESSORS, body->loc, "the init accessor of a property");
}

static bool default_args(const File *w, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (dcl_default_owner(w->m->cx, d) != d) return true;
    if (!dcl_params(w->m->cx, d, &params, &count)) {
        return refuse_default(w->m->cx, d, ONE_WHY_UNKNOWN, one_printf(w->m->cx->arena, "the parameters of a function are not known: %s", dcl_why(w->m->cx, d)));
    }
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) if (params[i].def == DCL_DEF_GENERATOR) ok = lw_default_arg(w->m, d, i) && ok;
    return ok;
}

static bool storage(const File *w, const Dcl *d) {
    OneCx *cx = w->m->cx;
    DclStorage st;
    if (lw_is_default_executor(cx, d)) return lw_default_executor(w->m, d);
    if (!dcl_storage(cx, d, &st)) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, d->loc, "it is not known how a property is stored: %s", dcl_why(cx, d));
    }
    bool ok = true, set = false;
    if (st.entry_points & ~st.written) ok = lw_accessors(w->m, d);
    if (d->kind == DCL_SUBSCRIPT) return default_args(w, d) && ok;
    const bool in_type = d->parent && dcl_is_type(d->parent);
    if (!in_type || !(st.stored || dcl_has_init_accessor(d)) || (d->flags & DCL_F_STATIC) || has_body(w, d)) return ok;
    if (dcl_value_replaced(d)) return ok;
    if (!wf_has_initial(cx, d, &set)) return false;
    return (!set || wf_stored_init(w->m, d)) && ok;
}

/* A type stands in TtFile.types itself, wherever it is nested. */
static bool member(const File *w, const Dcl *d) {
    const bool unwritten = (d->flags & DCL_F_IMPLICIT) && !has_body(w, d);
    switch (d->kind) {
    case DCL_VAR: case DCL_SUBSCRIPT: return storage(w, d);
    case DCL_CASE: return default_args(w, d);
    case DCL_DEINIT: return has_body(w, d) || lw_deinit(w->m, NULL, d->parent);
    case DCL_INIT: {
        bool ok = !unwritten || lw_implicit_init(w->m, d);
        return default_args(w, d) && ok;
    }
    case DCL_FUNC:
        if (unwritten && !d->ast) {
            return one_refuse(w->m->cx, ONE_LOWER, ONE_WHY_TODO, ONE_CAP_DERIVED, d->loc, "a derived function without a body");
        }
        return default_args(w, d);
    default: return true;
    }
}

static bool members(const File *w, const Dcl *type_or_ext) {
    DclList list;
    if (!dcl_members(w->m->cx, type_or_ext, &list)) {
        return one_refuse(w->m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, type_or_ext->loc, "the members of a type are not known");
    }
    bool ok = true;
    for (uint32_t i = 0; i < list.count; i++) ok = member(w, list.items[i]) && ok;
    return ok;
}

static bool outside_of_types(const File *w) {
    OneCx *cx = w->m->cx;
    DclList top;
    if (!dcl_top_level(cx, cx->file, &top)) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "the declarations of the file are not known");
    }
    bool ok = true;
    for (uint32_t i = 0; i < top.count; i++) {
        const Dcl *d = top.items[i];
        if (d->kind == DCL_EXTENSION) ok = members(w, d) && ok;
        else if (d->kind == DCL_VAR || d->kind == DCL_FUNC) ok = member(w, d) && ok;
    }
    return ok;
}

/* The bodies of a tree and what its types bring along. */
static bool written_bodies(const File *w, const TtFile *file) {
    bool ok = true;
    for (uint32_t i = 0; i < file->bodies.count; i++) ok = lower_body(w->m, file->bodies.items[i]) && ok;
    for (uint32_t i = 0; i < file->globals.count; i++) {
        if (!file->globals.items[i].top_level) ok = lw_global(w->m, &file->globals.items[i]) && ok;
    }
    return ok;
}

static bool members_of_types(const File *w, const TtFile *file) {
    bool ok = true;
    for (uint32_t i = 0; i < file->types.count; i++) {
        if (dcl_is_type(file->types.items[i])) ok = members(w, file->types.items[i]) && ok;
    }
    return ok;
}

static bool metadata(const File *w, const TtFile *file) {
    bool ok = true;
    for (uint32_t i = 0; i < file->types.count; i++) {
        const Dcl *type = file->types.items[i];
        if (dcl_is_type(type)) ok = rq_metadata(w->m->cx, type, type->loc) && ok;
    }
    return ok;
}

/* The types declared in a value, which has a tree of its own and is lowered once. */
static bool lower_beside(IrModule *m, const TtFile *file) {
    File w = {.m = m};
    if (!tt_verify_file(m->cx, (TtFile *)(uintptr_t)file)) return false;
    note_bodies(&w, file);
    bool ok = written_bodies(&w, file);
    ok = members_of_types(&w, file) && ok;
    ok = metadata(&w, file) && ok;
    return lw_records_of_types(m->cx, file) && ok;
}

bool lw_file(IrModule *m, const TtFile *file) {
    const Dcl *main_type = NULL;
    File w = {.m = m};
    note_bodies(&w, file);
    bool ok = written_bodies(&w, file);
    ok = outside_of_types(&w) && ok;
    ok = members_of_types(&w, file) && ok;
    for (uint32_t i = 0; i < file->types.count; i++) {
        if (file->types.items[i]->flags & DCL_F_MAIN && dcl_is_type(file->types.items[i])) main_type = file->types.items[i];
    }
    if (file->main || main_type) ok = lw_main(m, file->main, main_type) && ok;
    ok = metadata(&w, file) && ok;
    return lw_records_of_file(m->cx, file) && ok;
}
