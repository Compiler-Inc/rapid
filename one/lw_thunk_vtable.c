/*
 * lw_thunk_vtable.c: an override whose conventions differ from those of the method it overrides. The entry of the table
 * then holds a function that is called like the method of the superclass and calls the override.
 */
#include "lw.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P18); these lines go when they are there. */
bool lw_forward_pairs(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self, const TlSlotPair *pairs, uint32_t pair_count);
LwFn *lw_begin_thunk(IrModule *m, const RqItem *item, TlFuncRef ref, const GenSig *generics);

/* A subclass that overrides again has an entry of its own, so this always calls the same function. */
bool lw_make_vtable_thunk(IrModule *m, RqItem *item) {
    const Dcl *decl = item->key.decl;
    const GenSig *generics = NULL;
    const bool known = dcl_sig(m->cx, decl, &generics);
    const TlFuncRef thunk = {.decl = decl, .base = item->key.decl2, .entry = TL_ENTRY_VTABLE_THUNK};
    LwFn *f = lw_begin_thunk(m, item, thunk, generics);
    if (!f) return false;
    const uint32_t count = f->func->sig->param_count;
    const TlSlotPair *pairs;
    uint32_t pair_count;
    if (!known || !count || !tl_override_slots(m->cx, thunk, &pairs, &pair_count)) {
        lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, item->loc, "the signature of an override is not known");
    } else if (f->b.block) {
        const TtRef ref = {.decl = decl, .subs = generics ? ty_substs_identity(m->cx, generics) : NULL,
                           .allocating = decl->kind == DCL_INIT};     /* the other entry of an init is in no table */
        LwCallee callee;
        if (lw_callee(f, &ref, NULL, &callee)) lw_forward_pairs(f, &callee, 1, lw_param(f, count - 1), pairs, pair_count);
    }
    return lw_end(f);
}
