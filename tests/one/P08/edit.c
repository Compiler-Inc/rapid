/*
 * edit.c: changes a function without asking whether it stays valid, but keeps the links and the use counts right, so
 * that the verifier has to find what is wrong and not how it was done.
 */
#include "world.h"

void edit_operand(IrInst *i, uint32_t n, IrValue *x) {
    i->operands[n]->uses--;
    i->operands[n] = x;
    x->uses++;
}

static void link_before(IrInst *i, IrInst *place) {
    i->block = place->block;
    i->prev = place->prev;
    i->next = place;
    if (place->prev) place->prev->next = i; else place->block->first = i;
    place->prev = i;
}

void edit_drop(IrInst *i) {
    for (uint32_t n = 0; n < i->operand_count; n++) i->operands[n]->uses--;
    if (i->prev) i->prev->next = i->next; else i->block->first = i->next;
    if (i->next) i->next->prev = i->prev; else i->block->last = i->prev;
}

void edit_move(IrInst *i, IrInst *place) {
    if (i == place) return;
    for (uint32_t n = 0; n < i->operand_count; n++) i->operands[n]->uses++;
    edit_drop(i);
    link_before(i, place);
    for (uint32_t r = 0; r < i->result_count; r++) i->results[r]->block = i->block;
}

void edit_again(const IrInst *i, IrInst *place) {
    Arena *arena = place->block->func->module->cx->arena;
    IrInst *copy = ONE_NEW(arena, IrInst);
    *copy = *i;
    copy->operands = ONE_NEW_N(arena, IrValue *, i->operand_count + 1);
    for (uint32_t n = 0; n < i->operand_count; n++) { copy->operands[n] = i->operands[n]; i->operands[n]->uses++; }
    link_before(copy, place);
}
