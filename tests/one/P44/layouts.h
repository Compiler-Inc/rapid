/*
 * layouts.h: just enough of sym_rt.h for layouts while one/sym_bridge.c does not exist. A type becomes a record with the
 * same fields; whatever only the run time knows is a parameter. Names and generic arguments are left out. To be deleted then.
 */
#include "sym_rt.h"

static const RtType *layout_type(OneCx *cx, const Ty *t);

/* References are one word, integers of another size than 64 bits a record of known size. */
static const RtType *layout_builtin(OneCx *cx, StrView name) {
    RtType *out = ONE_NEW(cx->module->arena, RtType);
    uint32_t bits = 0;
    const char *digits = sv_starts_with_cstr(name, "Int") ? name.ptr + 3 : name.ptr + name.len;
    while (digits < name.ptr + name.len) bits = bits * 10 + (uint32_t)(*digits++ - '0');
    out->kind = RT_TY_BUILTIN;
    if (sv_eq_cstr(name, "NativeObject") || sv_eq_cstr(name, "BridgeObject")) out->name = "Bo";
    else if (sv_eq_cstr(name, "RawPointer") || sv_eq_cstr(name, "Word") || bits == 64) out->name = "Bi64_";
    if (out->name || !bits || bits > 64) return out->name ? out : NULL;
    const uint32_t size = bits <= 8 ? 1 : bits <= 16 ? 2 : 4;
    RtDecl *decl = ONE_NEW(cx->module->arena, RtDecl);
    *decl = (RtDecl){.kind = RT_DECL_STRUCT, .name = "",
                     .layout = {.known = true, .size = size, .align = size, .bitwise_takable = true, .pod = true}};
    *out = (RtType){.kind = RT_TY_NOMINAL, .decl = decl};
    return out;
}

static const RtType *layout_struct(OneCx *cx, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    const Substs *subs = t->as.nominal.arg_count ? ty_nominal_substs(cx, t, NULL) : NULL;
    DclList fields;
    if (!dcl_fields(cx, d, &fields) || (t->as.nominal.arg_count && !subs)) return NULL;
    RtField *made = ONE_NEW_N(cx->module->arena, RtField, fields.count + 1u);
    for (uint32_t i = 0; i < fields.count; i++) {
        const Ty *type = dcl_type(cx, fields.items[i]);
        if (subs && ty_known(type)) type = ty_subst(cx, type, subs, NULL);
        made[i] = (RtField){.name = "", .type = ty_known(type) ? layout_type(cx, type) : NULL};
        if (!made[i].type) return NULL;
    }
    RtDecl *decl = ONE_NEW(cx->module->arena, RtDecl);
    *decl = (RtDecl){.kind = RT_DECL_STRUCT, .name = "", .fields = made, .nfields = fields.count};
    RtType *out = ONE_NEW(cx->module->arena, RtType);
    *out = (RtType){.kind = RT_TY_NOMINAL, .decl = decl};
    return out;
}

static const RtType *layout_tuple(OneCx *cx, const Ty *t) {
    RtType *out = ONE_NEW(cx->module->arena, RtType);
    RtElem *elems = ONE_NEW_N(cx->module->arena, RtElem, t->as.tuple.count + 1u);
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        elems[i].type = layout_type(cx, t->as.tuple.elems[i].type);
        if (!elems[i].type) return NULL;
    }
    *out = (RtType){.kind = RT_TY_TUPLE, .elems = elems, .nelems = t->as.tuple.count};
    return out;
}

static const RtType *layout_type(OneCx *cx, const Ty *t) {
    switch (t->kind) {
    case TY_BUILTIN: return layout_builtin(cx, t->as.builtin);
    case TY_TUPLE: return layout_tuple(cx, t);
    case TY_NOMINAL:
        if (t->as.nominal.decl->kind == DCL_STRUCT) return layout_struct(cx, t);
        return t->as.nominal.decl->kind == DCL_CLASS ? layout_builtin(cx, sv_from_cstr("NativeObject")) : NULL;
    case TY_EXIST:                                           /* only errors occur */
        return dcl_is_known(cx, t->as.exist.proto_count == 1 ? t->as.exist.protos[0] : NULL, DCL_K_ERROR)
                   ? layout_builtin(cx, sv_from_cstr("NativeObject")) : NULL;
    case TY_FUNC:                                            /* only thin ones occur */
        return t->as.func.rep == TY_REP_THIN ? layout_builtin(cx, sv_from_cstr("RawPointer")) : NULL;
    case TY_METATYPE: return layout_builtin(cx, sv_from_cstr("RawPointer"));
    case TY_PARAM: case TY_ASSOC: case TY_PACK_ELEMENT: case TY_PACK_EXPANSION: case TY_OPAQUE: {
        RtType *out = ONE_NEW(cx->module->arena, RtType);
        out->kind = RT_TY_PARAM;
        return out;
    }
    default: return NULL;
    }
}

__attribute__((weak)) const RtType *sym_rt_type(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *open,
                                                uint32_t open_count) {
    (void)sig, (void)open, (void)open_count;
    return layout_type(cx, t);
}

/* One parameter without requirements. */
__attribute__((weak)) const RtGenericSig *sym_rt_sig(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    static const unsigned one = 1;
    static const RtGenericSig any = {.params_per_depth = &one, .ndepths = 1};
    (void)cx, (void)sig, (void)open, (void)open_count;
    return &any;
}
