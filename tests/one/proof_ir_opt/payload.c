#include "tv.h"
#include "ir_sequence.h"
#include <stdio.h>

enum Variant { TRANSFER, PINNED, OBSERVED };

static bool check_payload(World *w, enum Variant variant) {
    const Dcl *some, *none, *field;
    const Ty *node = tv_trivial_opt_enum(w, "Node", w->Box, &some, &none);
    const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = node}}, 2);
    const Ty *cursor = tv_swift_value_struct(w, "Cursor", node, &field);
    const IrSig *sig = make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {slot(cursor, IR_INDIRECT_INOUT)}});
    IrB b = begin(w, "advance", sig, NULL);
    IrValue *base = param(&b, 0);
    IrValue *input = irb_load(&b, irb_field(&b, base, field), IR_F_COPY);
    IrBlock *yes = irb_block(&b), *no = irb_block(&b);
    IrValue *box = irb_param(&b, yes, w->Box, false, IR_OWNED);
    irb_switch_enum(&b, input, (IrCase[]){{.decl = none}, {.decl = some}}, (IrBlock *[]){no, yes}, 2);
    irb_at(&b, no);
    irb_return(&b, NULL);
    irb_at(&b, yes);
    IrValue *contents = irb_project_box(&b, box, pair);
    IrValue *tmp = irb_alloc_stack(&b, pair, NULL);
    irb_copy_addr(&b, contents, tmp, IR_F_INIT);
    IrValue *next = irb_load(&b, irb_elem(&b, tmp, 1), IR_F_TAKE);
    if (variant == OBSERVED) {
        IrFunc *observe = declare(w, "observe", make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
        irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
    }
    irb_destroy(&b, box);
    IrValue *copy = irb_copy(&b, next);
    irb_store(&b, copy, irb_field(&b, base, field), IR_F_ASSIGN);
    irb_destroy(&b, next);
    irb_dealloc_stack(&b, tmp);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    if (!ir_verify_func(w->m, b.f)) return false;
    bool *pinned = ONE_NEW_N(w->cx->arena, bool, b.f->value_count);
    pinned[input->id] = variant == PINNED;
    bool changed = ir_borrow_boxed_payloads(b.f, pinned);
    if (changed != (variant == TRANSFER) || !ir_verify_func(w->m, b.f)) return false;
    if (!changed) return input->own == IR_OWNED && next->uses == 2;
    return input->def->op == IR_LOAD_BORROW_OP && box->own == IR_GUARANTEED &&
           no->first->op == IR_END_BORROW_OP && next->uses == 1 &&
           next->def->next->op == IR_END_BORROW_OP;
}

bool tv_check_payloads(void) {
    for (int k = TRANSFER; k <= OBSERVED; ++k) {
        World *w = world_new();
        bool ok = check_payload(w, k);
        if (!ok) {
            fprintf(stderr, "FAIL boxed payload variant %d\n", k);
            print_refusals(w, 0);
        }
        world_free(w);
        if (!ok) return false;
    }
    return true;
}
