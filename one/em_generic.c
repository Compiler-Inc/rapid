#include "em_internal.h"
#include "sym_rt.h"

static bool unavailable(EmFn *e, const char *what) {
    return one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_GENERIC_FUNCS,
                      e->state->inst ? e->state->inst->loc : e->f->loc, "%s", what);
}

bool em_recover(EmFn *e, int reg, const AbiGeneric *key) {
    if (key->arg >= e->abi->arg_count) return unavailable(e, "missing generic source");
    const AbiArg *a = e->abi->args + key->arg;
    bool has_class = false;
    if (a->ir_index == UINT32_MAX) {
        uint32_t off = e->plan->arguments[key->arg];
        if (!off) return unavailable(e, "missing hidden argument");
        em_load(e, reg, em_slot(e, off), 8);
    } else {
        IrBlock *entry = e->f->blocks.items[0];
        if (a->ir_index >= entry->params.count) return unavailable(e, "missing entry parameter");
        if (key->of_instance && e->plan->arguments[key->arg]) {     /* read at the start, since the object may be gone */
            em_load(e, reg, em_slot(e, e->plan->arguments[key->arg]), 8);
            has_class = true;
        } else {
            em_get(e, reg, entry->params.items[a->ir_index]);
        }
    }
    for (uint32_t j = 0; j < key->step_count; ++j) {
        const AbiStep *s = key->steps + j;
        if (s->kind == ABI_STEP_CONTEXT) {
            const AbiBox *box = e->f->context;
            if (!box || a->kind != ABI_ARG_ADDRESS || key->step_count != 1 ||
                (uint64_t)box->header + ((uint64_t)s->index + 1) * 8 > box->size)
                return unavailable(e, "invalid generic closure environment");
            em_load(e, reg, (EmMem){(uint8_t)reg, box->header + (int64_t)s->index * 8}, 8);
            continue;
        }
        if (s->kind == ABI_STEP_COND_CONF) {
            /* A conditional table keeps the witnesses of the additional
             * requirements in the words immediately before its address. */
            if (a->kind != ABI_ARG_SELF_WITNESS || key->step_count != 1 ||
                !s->owner || s->owner != e->abi->sig->witness_proto)
                return unavailable(e, "invalid conditional conformance source");
            em_load(e, reg, (EmMem){(uint8_t)reg, -8 * ((int64_t)s->index + 1)}, 8);
            continue;
        }
        if (s->kind != ABI_STEP_TYPE_ARG && s->kind != ABI_STEP_CONF_ARG)
            return unavailable(e, "unavailable generic projection");
        if (s->owner && (s->owner->kind == DCL_CLASS || s->owner->kind == DCL_ACTOR)) {
            const RtDecl *owner = sym_rt_decl(e->cx, s->owner);
            if (!owner)
                return one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_GENERIC_FUNCS,
                                  e->state->inst ? e->state->inst->loc : e->f->loc,
                                  "missing class metadata layout: %s", sym_rt_why(e->cx));
            if (!e->em->rt || owner->kind != RT_DECL_CLASS)
                return unavailable(e, "missing class metadata layout");
            const RtClassMembers *layout = rt_class_arguments(e->em->rt, owner);
            if (!layout || layout->field_offsets < layout->generic_args ||
                s->index >= (layout->field_offsets - layout->generic_args) / 8)
                return unavailable(e, "unknown class generic argument");
            if (!j && key->of_instance && !has_class) {
                em_object_class(e, reg, reg, owner);
            }
            if (!em_class_word(e, reg, reg, owner, layout, layout->generic_args + 8 * s->index))
                return unavailable(e, "missing class metadata base");
            continue;
        }
        if (!s->owner || (s->owner->kind != DCL_STRUCT && s->owner->kind != DCL_ENUM))
            return unavailable(e, "generic metadata base is not fixed");
        /* Value metadata starts with the kind and nominal descriptor. */
        em_load(e, reg, (EmMem){(uint8_t)reg, 16 + (int64_t)s->index * 8}, 8);
    }
    return em_ok(e);
}

static AbiArgKind generic_kind(AbiArgKind k) {
    if (k == ABI_ARG_SELF_METADATA) return ABI_ARG_METADATA;
    if (k == ABI_ARG_SELF_WITNESS) return ABI_ARG_WITNESS;
    return k;
}

bool em_lookup_generic(EmFn *e, int reg, AbiArgKind kind, const Ty *type,
                       const Dcl *proto, bool *found) {
    *found = false;
    kind = generic_kind(kind);
    /* A substitution can spell a forwarded pack as {repeat each T}.
     * Only an expansion that occupies the entire pack shares its vector. */
    if ((kind == ABI_ARG_PACK_LENGTH || kind == ABI_ARG_METADATA_PACK || kind == ABI_ARG_WITNESS_PACK) &&
        ty_is(type, TY_PACK) && type->as.pack.count == 1 &&
        ty_is(type->as.pack.elems[0], TY_PACK_EXPANSION)) type = type->as.pack.elems[0]->as.inner;
    for (uint32_t i = 0; i < e->abi->generic_count; ++i) {
        const AbiGeneric *key = e->abi->generics + i;
        if (key->type != type || key->proto != proto) continue;
        if (kind == ABI_ARG_PACK_LENGTH && key->kind == ABI_ARG_METADATA_PACK) {
            if (key->length_key >= e->abi->generic_count ||
                e->abi->generics[key->length_key].kind != ABI_ARG_PACK_LENGTH)
                return unavailable(e, "missing shared pack length");
            key = e->abi->generics + key->length_key;
        }
        if (key->kind != kind) continue;
        *found = true;
        return em_recover(e, reg, key);
    }
    return em_ok(e);
}

bool em_generic_argument(EmFn *e, int reg, const AbiArg *a) {
    AbiArgKind kind = generic_kind(a->kind);
    const Dcl *proto = a->conf ? a->conf->proto : NULL;
    bool found;
    if (!em_lookup_generic(e, reg, kind, a->type, proto, &found)) return false;
    if (found) return true;
    if (kind == ABI_ARG_METADATA && a->type) return em_metadata(e, reg, a->type);
    if (kind == ABI_ARG_WITNESS && a->conf) return em_witness_table(e, reg, a->conf);
    if (kind == ABI_ARG_GENERIC_VALUE && ty_is(a->type, TY_INTEGER)) {
        em_const(e, reg, (uint64_t)a->type->as.integer);
        return em_ok(e);
    }
    if (kind == ABI_ARG_PACK_LENGTH && ty_is(a->type, TY_PACK)) {
        for (uint32_t j = 0; j < a->type->as.pack.count; ++j)
            if (ty_is(a->type->as.pack.elems[j], TY_PACK_EXPANSION))
                return unavailable(e, "a pack expansion needs a dynamic length");
        em_const(e, reg, a->type->as.pack.count);
        return em_ok(e);
    }
    return unavailable(e, "missing call argument in generic environment");
}

/* A value parameter arrives like the metadata of a type: as an argument, or in the metadata of the type around. */
bool em_op_type_value(EmFn *e, const IrInst *i) {
    if (ty_is(i->at.ty, TY_INTEGER)) em_const(e, 9, (uint64_t)i->at.ty->as.integer);
    else {
        bool found;
        if (!em_lookup_generic(e, 9, ABI_ARG_GENERIC_VALUE, i->at.ty, NULL, &found)) return false;
        if (!found) return unavailable(e, "missing value parameter");
    }
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}
