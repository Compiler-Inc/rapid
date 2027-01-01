/*
 * ir_list.c: how an object lets go of the next one of its kind. A deinit that destroyed it like any other field would call
 * itself once for each object of a list, and a long list would need more stack than there is. So the fields of such a class
 * are destroyed in their order without the link, and then the list behind it goes away in a loop.
 *
 * Whoever destroys the fields of a class asks here: fd (lw_deinit.c), fE and fETo (rec_value.c).
 */
#include "ir.h"

/* The two cases of Optional. */
static bool cases_of(OneCx *cx, IrCase out[2]) {
    const Dcl *optional = dcl_known(cx, DCL_K_OPTIONAL);
    DclList all;
    if (!optional || !dcl_cases(cx, optional, &all) || all.count != 2) return false;
    for (uint32_t i = 0; i < 2; i++) {
        const DclParam *values;
        uint32_t count;
        if (!dcl_params(cx, all.items[i], &values, &count)) return false;
        out[count ? 0 : 1] = (IrCase){.decl = all.items[i]};
    }
    return out[0].decl && out[1].decl;
}

const Dcl *ir_list_link(OneCx *cx, const DclList *fields, const Ty *self, const GenSig *sig) {
    const Dcl *link = NULL;
    for (uint32_t i = 0; i < fields->count; i++) {
        const Ty *formal = ty_of_member(cx, self, fields->items[i], sig);
        DclStorage st;
        if (!ty_known(formal) || ty_wrapped(cx, formal) != self) continue;
        if (!dcl_storage(cx, fields->items[i], &st) || st.is_ref) continue;
        if (link) return NULL;
        link = fields->items[i];
    }
    return link;
}

/* `rest` holds a reference to the list that is left. While an object is still there, its link is copied out of it, so
 * that its own deinit is never the last owner of the next one. */
bool irb_destroy_list(IrB *b, const Dcl *link, IrValue *self) {
    if (!irb_reachable(b)) return true;
    IrCase cases[2] = {{0}, {0}};                                      /* an object, none */
    if (!cases_of(b->m->cx, cases)) return false;
    IrValue *field = irb_field(b, self, link);
    const Ty *held = field->ty;
    IrValue *nil = irb_enum(b, held, cases[1].decl, NULL), *rest = irb_alloc_stack(b, held, NULL);
    IrValue *access = irb_begin_access(b, field, IR_ACCESS_MODIFY, false);
    IrValue *first = irb_load(b, access, IR_F_TAKE);
    irb_store(b, nil, access, IR_F_INIT);
    irb_end_access(b, access);
    irb_store(b, first, rest, IR_F_INIT);
    IrBlock *round = irb_block(b), *object = irb_block(b), *alone = irb_block(b), *shared = irb_block(b), *last = irb_block(b);
    IrBlock *done = irb_block(b);
    irb_br(b, round, NULL, 0);

    irb_at(b, round);
    IrValue *found = irb_param(b, object, self->ty, false, IR_OWNED);
    irb_switch_enum(b, irb_load(b, rest, IR_F_COPY), cases, (IrBlock *const[]){object, last}, 2);

    irb_at(b, object);
    irb_destroy(b, found);
    irb_cond_br(b, irb_inst(b, IR_IS_UNIQUE_OP, &rest, 1, NULL, NULL, 0)->results[0], alone, shared);

    irb_at(b, alone);
    IrValue *whole = irb_load_borrow(b, rest);
    IrValue *inside = irb_inst(b, IR_UNCHECKED_ENUM_DATA_OP, &whole, 1, &(IrAttrs){.decl = cases[0].decl}, NULL, 0)->results[0];
    access = irb_begin_access(b, irb_field(b, inside, link), IR_ACCESS_READ, false);
    IrValue *next = irb_load(b, access, IR_F_COPY);
    irb_end_access(b, access);
    irb_end_borrow(b, whole);
    irb_store(b, next, rest, IR_F_ASSIGN);
    irb_br(b, round, NULL, 0);

    irb_at(b, shared);
    irb_br(b, done, NULL, 0);
    irb_at(b, last);
    irb_br(b, done, NULL, 0);
    irb_at(b, done);
    irb_destroy_addr(b, rest);
    irb_dealloc_stack(b, rest);
    return true;
}
