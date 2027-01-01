/*
 * dcl_opaque.c: the `some` results of a function, property or subscript.
 *
 * They are numbered in the order in which they stand in the type. Their signature is that of the declaration with one more
 * depth, one parameter for each.
 */
#include "dcl_lists.h"
#include "tq.h"

/* ---- Finding them ---- */

typedef ONE_VEC(const AstType *) Somes;

static void collect(Arena *arena, const AstType *t, Somes *out) {
    if (!t) return;
    switch (t->kind) {
    case TYPE_OPAQUE: *ONE_PUSH(arena, out) = t; return;
    case TYPE_OPTIONAL:
    case TYPE_IUO:
    case TYPE_ARRAY:
    case TYPE_PACK_EXPANSION: collect(arena, t->as.unary.inner, out); return;
    case TYPE_ATTRIBUTED: collect(arena, t->as.attributed.inner, out); return;
    case TYPE_METATYPE: collect(arena, t->as.metatype.base, out); return;
    case TYPE_DICT:
        collect(arena, t->as.dict.key, out);
        collect(arena, t->as.dict.value, out);
        return;
    case TYPE_INLINE_ARRAY: collect(arena, t->as.inline_array.elem_type, out); return;
    case TYPE_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) collect(arena, t->as.tuple.elems[i].type, out);
        return;
    case TYPE_NAMED:
        collect(arena, t->as.named.base, out);
        for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) collect(arena, t->as.named.generic_args[i], out);
        return;
    case TYPE_FUNC: collect(arena, t->as.func.ret_type, out); return;
    default: return;
    }
}

/* The declaration that the results belong to: a getter answers for its property. */
static const Dcl *owner_of(const Dcl *d) {
    return dl_storage_of(d);
}

static const AstType *result_of(const Dcl *d) {
    const AstDecl *a = d->ast;
    if (!a) return NULL;
    if (d->kind == DCL_FUNC || d->kind == DCL_SUBSCRIPT) return a->as.func_decl.ret_type;
    if (d->kind != DCL_VAR || (a->kind != DECL_VAR && a->kind != DECL_LET)) return NULL;
    /* `var a, b: some P` cannot be written, so a binding with such a type has one name. */
    uint32_t names = 0;
    for (uint32_t i = 0; i < a->as.var_decl.binding_count; i++) {
        const AstPattern *p = a->as.var_decl.bindings[i].pattern;
        while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        if (p && p->kind == PAT_IDENT && sv_eq(p->as.ident.name, d->name)) return a->as.var_decl.bindings[i].type;
        names++;
    }
    return names == 1 ? a->as.var_decl.bindings[0].type : NULL;
}

static Somes somes_of(OneCx *cx, const Dcl *owner) {
    Somes s = {0};
    collect(cx->arena, result_of(owner), &s);
    return s;
}

uint32_t dcl_opaque_count(OneCx *cx, const Dcl *owner) {
    return somes_of(cx, owner_of(owner)).count;
}

/* ---- What is promised ---- */

static const Ty *about(OneCx *cx, const Ty *t, const Ty *subject) {
    if (t->kind == TY_PARAM) return subject;
    return t->kind == TY_ASSOC ? ty_assoc(cx, about(cx, t->as.assoc.base, subject), t->as.assoc.assoc, NULL) : NULL;
}

static bool add_promises(OneCx *cx, const AstType *some, const Dcl *owner, const Ty *subject, GenParam *param, DlReqs *reqs) {
    DlHeritage h = {0};
    if (!dl_bound(cx, some->as.unary.inner, owner, &h)) return false;
    param->not_copyable = h.not_copyable;
    param->not_escapable = h.not_escapable;
    for (uint32_t i = 0; i < h.protos.count; i++) {
        *ONE_PUSH(cx->arena, reqs) = (GenReq){.kind = GEN_CONFORMS, .subject = subject, .proto = h.protos.items[i].proto};
    }
    if (h.first_type) *ONE_PUSH(cx->arena, reqs) = (GenReq){.kind = GEN_SUPERCLASS, .subject = subject, .type = h.first_type};
    if (h.any_object) *ONE_PUSH(cx->arena, reqs) = (GenReq){.kind = GEN_ANY_OBJECT, .subject = subject};
    for (uint32_t i = 0; i < h.reqs.count; i++) {
        GenReq r = h.reqs.items[i];
        r.subject = about(cx, r.subject, subject);
        if (!ty_known(r.subject)) return false;
        *ONE_PUSH(cx->arena, reqs) = r;
    }
    return true;
}

static const GenSig *make_sig(OneCx *cx, const Dcl *owner) {
    const GenSig *outer;
    const Somes somes = somes_of(cx, owner);
    if (!somes.count || !dcl_sig(cx, owner, &outer)) return NULL;
    const uint32_t depth = outer ? outer->depth_count : 0, before = outer ? outer->param_count : 0;
    uint32_t *counts = ONE_NEW_N(cx->arena, uint32_t, depth + 1u);
    GenParam *params = ONE_NEW_N(cx->arena, GenParam, before + somes.count);
    DlReqs reqs = {0};
    for (uint32_t i = 0; i < depth; i++) counts[i] = outer->depth_counts[i];
    for (uint32_t i = 0; i < before; i++) params[i] = outer->params[i];
    for (uint32_t i = 0; outer && i < outer->req_count; i++) *ONE_PUSH(cx->arena, &reqs) = outer->reqs[i];
    counts[depth] = somes.count;
    for (uint32_t i = 0; i < somes.count; i++) {
        if (!add_promises(cx, somes.items[i], owner, ty_param(cx, depth, i, false), &params[before + i], &reqs)) return NULL;
    }
    return ty_sig(cx, counts, depth + 1u, params, reqs.items, reqs.count);
}

const GenSig *dcl_opaque_sig(OneCx *cx, const Dcl *owner) {
    owner = owner_of(owner);
    DlCell *c = dl_cell(cx, owner, DL_OPAQUE_SIG);
    if (dl_open(cx, c)) {
        const GenSig *sig = make_sig(cx, owner);
        if (!dl_close(cx, c, sig != NULL, sig, 1)) (void)dcl_unknown(cx, owner, "what its `some` result promises is not known");
    }
    return c->items;
}

/* ---- What is behind them ---- */

bool dcl_set_opaque(OneCx *cx, const Dcl *owner, const Ty *const *types, uint32_t count) {
    owner = owner_of(owner);
    if (!count || dcl_opaque_count(cx, owner) != count) return false;
    const Ty **copy = ONE_NEW_N(dl_arena(cx), const Ty *, count);
    for (uint32_t i = 0; i < count; i++) copy[i] = types[i];
    DlCell *c = dl_cell(cx, owner, DL_OPAQUE_GIVEN);
    c->state = DL_KNOWN;
    c->items = copy;
    c->count = count;
    return true;
}

bool dcl_opaque_choices(OneCx *cx, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count) {
    *out = NULL;
    *count = 0;
    owner = owner_of(owner);
    const DlCell *given = dl_cell(cx, owner, DL_OPAQUE_GIVEN);
    if (given->state == DL_KNOWN) {
        if (index >= given->count) return true;
        DclBehind *one = ONE_NEW(cx->arena, DclBehind);
        *one = (DclBehind){((const Ty *const *)given->items)[index], 0};
        *out = one;
        *count = ty_known(one->type);
        return true;
    }
    if (owner->flags & DCL_F_DYNAMIC) return false;
    if (!owner->image && owner->file != cx->file) return false;
    const bool open = owner->flags & (DCL_F_INLINABLE | DCL_F_TRANSPARENT) || dcl_home(cx, owner) == DCL_CLIENT;
    if (owner->image && !open) return false;
    if (owner->kind == DCL_VAR && dcl_is_local(owner) && index == 0) {
        const Ty *t = dcl_type(cx, owner);
        if (ty_known(t) && t->kind != TY_OPAQUE) {
            DclBehind *one = ONE_NEW(cx->arena, DclBehind);
            *one = (DclBehind){t, 0};
            *out = one;
            *count = 1;
            return true;
        }
    }
    if (!tq_opaque_choices(cx, owner, index, out, count)) *count = 0;
    return true;
}

/* Only the file that declares it knows, as every file is compiled by itself, and nobody if a replacement may come at run
 * time. What a library hands out could be known too, but nothing depends on it: its record is there at run time, and
 * so no body has to be checked to use a function. TY_UNKNOWN: the stock compiler would know, we do not. */
const Ty *dcl_opaque_underlying(OneCx *cx, const Dcl *owner, uint32_t index) {
    const DclBehind *all;
    uint32_t count;
    owner = owner_of(owner);
    if (owner->image && dl_cell(cx, owner, DL_OPAQUE_GIVEN)->state != DL_KNOWN) return NULL;
    if (!dcl_opaque_choices(cx, owner, index, &all, &count)) return NULL;
    return !count ? ty_unknown(cx) : count == 1 ? all[0].type : NULL;
}
