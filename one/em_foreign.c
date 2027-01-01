#include "em_internal.h"

/* Fill the second word of objc_super before the final arguments are
 * placed. The first word will come from the receiver in x0. Lookup
 * starts above the lexical class, even on a more derived receiver. */
bool em_super_record(EmFn *e, const IrInst *lookup, EmMem record) {
    const Ty *type = lookup->operands[0]->ty;
    bool metatype = ty_is(type, TY_METATYPE);
    if (metatype) type = type->as.inner;
    if (ty_is(type, TY_SELF)) type = type->as.inner;
    const Dcl *cls = ty_is(type, TY_NOMINAL) ? type->as.nominal.decl : NULL;
    if (!cls || cls->kind != DCL_CLASS)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CALLS, lookup, "missing lexical class");
    if (dcl_reach(e->cx, cls) == DCL_OBJC) {
        SymLink link;
        if (!sym_link_data(e->cx, cls, NULL, &link))
            return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CALLS, lookup, "unavailable lexical class");
        const char *slot = rq_objc_class_ref(e->cx, cls, lookup->loc);
        if (!slot) return false;
        em_symbol(e, 0, slot, true);
        em_load(e, 0, (EmMem){0, 0}, 8);
    } else if (!em_metadata(e, 0, type)) return false;
    if (metatype) em_runtime(e, "object_getClass");
    em_store(e, 0, em_at(record, 8), 8);
    return em_ok(e);
}

bool em_foreign_call(EmFn *e, const IrInst *i, const AbiCall *abi) {
    if (!abi || !abi->is_c)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_C_INTEROP, i, "missing foreign call convention");
    IrRep rep = abi->sig->rep;
    if (rep == IR_REP_OBJC_METHOD) {
        const IrValue *target = i->operands[0];
        if (!ty_is(target->ty, TY_LFUNC) || !target->ty->as.lfunc || target->ty->as.lfunc->rep != rep ||
            (target->def && target->def->op == IR_FUNCTION_REF_OP))
            return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CALLS, i, "missing message selector");
        if (!one_use(e->cx, ONE_EMIT, ONE_CAP_OBJC_CALLS, i->loc)) return false;
    } else if (rep != IR_REP_C && rep != IR_REP_BLOCK)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_C_INTEROP, i, "unknown foreign convention");
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_C_INTEROP, i->loc)) return false;
    return em_call(e, i, abi);
}
