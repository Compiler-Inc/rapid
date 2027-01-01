/*
 * ir_edit.c: changes to finished functions, for the passes. It keeps IrValue.uses right.
 */
#include "ir_priv.h"

IrInst *ir_insert_before(IrInst *place, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
                         const Ty *const *result_types, uint32_t result_count) {
    IrFunc *f = place->block->func;
    IrB b = {.m = f->module, .f = f, .block = place->block, .loc = place->loc, .scope = place->scope};
    return ir_make(&b, place, op, operands, operand_count, at, result_types, result_count);
}

void ir_remove(IrInst *inst) {
    IrFunc *f = inst->block->func;
    for (uint32_t i = 0; i < inst->result_count; i++) {
        if (!inst->results[i]->uses) continue;
        one_refuse(f->module->cx, ONE_VERIFY, ONE_WHY_BUG, ONE_CAP_BASE, inst->loc,
                   "%s is removed while its result is used", ir_op_info[inst->op].name);
        f->refused = true;
        return;
    }
    for (uint32_t i = 0; i < inst->operand_count; i++) inst->operands[i]->uses--;
    if (inst->prev) inst->prev->next = inst->next; else inst->block->first = inst->next;
    if (inst->next) inst->next->prev = inst->prev; else inst->block->last = inst->prev;
    inst->block = NULL;
    inst->prev = inst->next = NULL;
}

/* What finally stands for `v`: a replacement can be replaced itself. Every value on the way learns the end, so all
 * lookups together take linear time. Values made after `by` was filled are not in it. */
static IrValue *final_value(IrValue *v, IrValue *const *by, IrValue **final, uint32_t known) {
    IrValue *end = v;
    for (uint32_t steps = 0; steps < known; steps++) {     /* a circle would be a mistake of the pass */
        if (end->id >= known || final[end->id] || !by[end->id] || by[end->id] == end) break;
        end = by[end->id];
    }
    if (end->id < known && final[end->id]) end = final[end->id];
    for (IrValue *w = v; w != end && w->id < known && !final[w->id];) {
        IrValue *next = by[w->id];
        final[w->id] = end;
        w = next;
    }
    return end;
}

void ir_replace_uses(IrFunc *f, IrValue *const *by) {
    uint32_t known = f->value_count;
    IrValue **final = ONE_NEW_N(f->module->cx->scratch, IrValue *, known ? known : 1);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                IrValue *v = i->operands[n];
                if (!by[v->id]) continue;
                IrValue *w = final_value(v, by, final, known);
                v->uses--;
                w->uses++;
                i->operands[n] = w;
            }
        }
    }
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        IrValue *v = f->scopes.items[s]->value;
        if (v->id < known && by[v->id]) f->scopes.items[s]->value = final_value(v, by, final, known);
    }
}
