/*
 * stand_in_rt.c: just enough of sym_rt.h for the layouts while one/sym_bridge.c does not exist. Descriptions of the types in
 * types.swift come from rt_source.c, those of the library from the table in rt_std.c. To be deleted then.
 */
#include "rt_source.h"
#include "sym_rt.h"

static struct { RtEmit rt; RtSource *source; } stand_in;

static bool stand_in_open(OneCx *cx) {
    static const RtDecl this_module = {.kind = RT_DECL_MODULE, .name = "M"};
    stand_in.rt = (RtEmit){.arena = cx->module->arena, .module = &this_module,
                           .minos = cx->options->min_os};
    stand_in.source = rt_source_new(&stand_in.rt);
    return stand_in.source && rt_source_add(stand_in.source, cx->source, RT_ORIGIN_FILE, NULL) &&
           rt_source_resolve(stand_in.source);
}

/* A type of which only the size is known: bytes [from, from + size) of `whole`. */
static const RtType *bytes_of(OneCx *cx, const RtDecl *whole, uint32_t from, uint32_t size) {
    RtDecl *d = ONE_NEW(cx->module->arena, RtDecl);
    *d = *whole;
    d->layout.size = size;
    if (d->layout.spare) d->layout.spare += from;
    if (d->layout.xi_offset >= from) d->layout.xi_offset -= from;
    else d->layout.xi = 0;
    if (d->layout.xi_offset >= size) d->layout.xi = 0;
    return rt_type_apply(&stand_in.rt, d, NULL, 0);
}

/* The table says how large a library struct is, not which fields it has: that is in the prelude. */
static const RtDecl *with_fields(OneCx *cx, const Dcl *d, const RtDecl *known) {
    DclList from = {0};
    if (!known || !known->layout.known || known->nfields || d->kind != DCL_STRUCT || !dcl_fields(cx, d, &from) || !from.count) return known;
    uint32_t each = known->layout.size / from.count;
    RtField *fields = ONE_NEW_N(cx->module->arena, RtField, from.count);
    for (uint32_t i = 0; i < from.count; i++) fields[i] = (RtField){.name = "f", .type = bytes_of(cx, known, i * each, each)};
    RtDecl *out = ONE_NEW(cx->module->arena, RtDecl);
    *out = *known;
    out->fields = fields;
    out->nfields = from.count;
    out->layout.known = false;
    return out;
}

const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d) {
    static ONE_VEC(struct { const Dcl *d; const RtDecl *made; }) done;
    if (dcl_module_of(d) == dcl_this_module(cx)) return rt_source_find(stand_in.source, one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr));
    for (uint32_t i = 0; i < done.count; i++) if (done.items[i].d == d) return done.items[i].made;
    const RtDecl *made = with_fields(cx, d, rt_std_decl(&stand_in.rt, one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr)));
    ONE_PUSH(cx->module->arena, &done);
    done.items[done.count - 1].d = d;
    return done.items[done.count - 1].made = made;
}

static const RtType *convert(OneCx *cx, const Ty *t);

static bool convert_elems(OneCx *cx, const Ty *t, RtType *out) {
    uint32_t count = t->as.tuple.count;
    RtElem *elems = ONE_NEW_N(cx->module->arena, RtElem, count + 1u);
    for (uint32_t i = 0; i < count; i++) if (!(elems[i].type = convert(cx, t->as.tuple.elems[i].type))) return false;
    out->elems = elems;
    out->nelems = count;
    return true;
}

static bool convert_exist(OneCx *cx, const Ty *t, RtType *out) {
    const RtDecl **protos = ONE_NEW_N(cx->module->arena, const RtDecl *, t->as.exist.proto_count + 1u);
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (!(protos[i] = sym_rt_decl(cx, t->as.exist.protos[i]))) return false;
    }
    out->protos = protos;
    out->nprotos = t->as.exist.proto_count;
    out->any_object = t->as.exist.any_object && !t->as.exist.proto_count;
    return !t->as.exist.superclass;
}

static const RtType *convert(OneCx *cx, const Ty *t) {
    RtType *out = ONE_NEW(cx->module->arena, RtType);
    switch (t->kind) {
    case TY_NOMINAL: {
        const RtDecl *d = sym_rt_decl(cx, t->as.nominal.decl);
        const RtType **args = ONE_NEW_N(cx->module->arena, const RtType *, t->as.nominal.arg_count + 1u);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) {
            if (!(args[i] = convert(cx, t->as.nominal.args[i]))) return NULL;
        }
        return d ? rt_type_apply(&stand_in.rt, d, args, t->as.nominal.arg_count) : NULL;
    }
    case TY_TUPLE: out->kind = RT_TY_TUPLE; return convert_elems(cx, t, out) ? out : NULL;
    case TY_FUNC:                                   /* a layout asks only for the convention */
        out->kind = RT_TY_FUNC;
        out->convention = t->as.func.rep == TY_REP_THICK ? RT_FN_THICK : t->as.func.rep == TY_REP_BLOCK ? RT_FN_BLOCK :
                          t->as.func.rep == TY_REP_C ? RT_FN_C : RT_FN_THIN;
        out->escaping = true;
        out->result = ONE_NEW(cx->module->arena, RtType);
        ((RtType *)(uintptr_t)out->result)->kind = RT_TY_TUPLE;
        return out;
    case TY_EXIST: out->kind = RT_TY_EXISTENTIAL; return convert_exist(cx, t, out) ? out : NULL;
    case TY_METATYPE:
    case TY_EXIST_META:
        out->kind = ty_is(t, TY_METATYPE) ? RT_TY_METATYPE : RT_TY_EXIST_METATYPE;
        out->result = convert(cx, t->as.inner);
        return out->result ? out : NULL;
    case TY_PARAM: return rt_type_param(&stand_in.rt, t->as.param.depth, t->as.param.index);
    default: return NULL;
    }
}

const RtType *sym_rt_type(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    (void)sig;
    (void)open;
    return open_count ? NULL : convert(cx, t);
}

const RtGenericSig *sym_rt_sig(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    (void)cx;
    (void)sig;
    (void)open;
    (void)open_count;
    return NULL;
}
