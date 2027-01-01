/*
 * ir_nest.c: memory of a task is given back in the opposite order in which it was taken, and what is added to a running
 * task (the value of a task local, a handler, the child of an `async let`) takes such memory until it is removed.
 *
 * Memory of an async function whose size is only known at run time comes from there as well. A temporary that was there
 * before something was added must therefore stay until that is removed, although nobody uses it any more: its end moves
 * down to where it is the last one again. The verifier looks at the result.
 */
#include "ir_pass.h"

int ir_adds_to_task(const IrInst *i) {
    if (i->op == IR_START_ASYNC_LET_OP) return 1;
    if (i->op == IR_END_ASYNC_LET_OP) return -1;
    if (i->op != IR_BUILTIN_OP) return 0;
    switch (ir_find_builtin(i->at.text)) {
    case IR_BI_PUSH_LOCAL: case IR_BI_ADD_CANCEL: case IR_BI_ADD_ESCALATION: return 1;
    case IR_BI_POP_LOCAL: case IR_BI_REMOVE_CANCEL: case IR_BI_REMOVE_ESCALATION: return -1;
    default: return 0;
    }
}

/* What is there at one point, as a list that shares its end with others. Number 0: nothing. */
typedef struct Held {
    IrValue *memory;             /* NULL: something added to the task */
    IrOp end;                    /* gives `memory` back */
    bool is_over;                /* its end was taken out and waits for what lies above */
    uint32_t below;
} Held;

typedef struct Nest {
    Arena *arena;
    ONE_VEC(Held) held;
    uint32_t top;
} Nest;

static void put(Nest *n, Held h) {
    h.below = n->top;
    n->top = n->held.count;
    *ONE_PUSH(n->arena, &n->held) = h;
}

static bool takes_memory(const IrInst *i) {
    return i->op == IR_ALLOC_STACK_OP || i->op == IR_ALLOC_PACK_OP || (i->op == IR_PARTIAL_APPLY_OP && i->at.flags & IR_F_ON_STACK);
}

/* The memory that has waited for the end of what was above it. */
static void give_back(Nest *n, IrInst *before) {
    for (Held h; h = n->held.items[n->top], n->top && h.is_over; n->top = h.below)
        ir_insert_before(before, h.end, &h.memory, 1, &(IrAttrs){0}, NULL, 0);
}

/* The list again with `at` marked. */
static void mark_over(Nest *n, uint32_t at, IrOp end) {
    ONE_VEC(Held) above = {0};
    for (; n->top != at; n->top = n->held.items[n->top].below) *ONE_PUSH(n->arena, &above) = n->held.items[n->top];
    Held h = n->held.items[at];
    n->top = h.below;
    h.is_over = true;
    h.end = end;
    put(n, h);
    while (above.count) put(n, above.items[--above.count]);
}

static void end_memory(Nest *n, IrInst *i) {
    bool added = false;
    for (uint32_t at = n->top; at; at = n->held.items[at].below) {
        const Held h = n->held.items[at];
        if (h.memory != i->operands[0]) { added = added || !h.memory; continue; }
        if (at == n->top) {
            n->top = h.below;
            give_back(n, i->next);
        } else if (added) {
            mark_over(n, at, i->op);
            ir_remove(i);
        }
        return;
    }
}

static void one_inst(Nest *n, IrInst *i) {
    if (takes_memory(i)) { put(n, (Held){.memory = i->results[0]}); return; }
    if (i->op == IR_DEALLOC_STACK_OP || i->op == IR_DEALLOC_PACK_OP) { end_memory(n, i); return; }
    const int adds = ir_adds_to_task(i);
    if (adds > 0) put(n, (Held){0});
    if (adds >= 0 || !n->top || n->held.items[n->top].memory) return;       /* the verifier has the words for the last one */
    n->top = n->held.items[n->top].below;
    give_back(n, i->next);
}

static bool adds_any(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (ir_adds_to_task(i)) return true;
    return false;
}

void ir_nest(IrFunc *f) {
    if (!f->sig->async || !f->blocks.count || !adds_any(f)) return;
    Nest n = {.arena = f->module->cx->scratch};
    *ONE_PUSH(n.arena, &n.held) = (Held){0};
    uint32_t *entry = ONE_NEW_N(n.arena, uint32_t, f->block_count + 1);
    bool *seen = ONE_NEW_N(n.arena, bool, f->block_count + 1);
    ONE_VEC(IrBlock *) work = {0};
    *ONE_PUSH(n.arena, &work) = f->blocks.items[0];
    seen[f->blocks.items[0]->id] = true;
    while (work.count) {
        IrBlock *b = work.items[--work.count];
        n.top = entry[b->id];
        for (IrInst *i = b->first, *next; i; i = next) {
            next = i->next;
            one_inst(&n, i);
        }
        for (uint32_t s = 0; b->last && s < b->last->at.succ_count; s++) {
            IrBlock *to = b->last->at.succs[s].block;
            if (seen[to->id]) continue;
            seen[to->id] = true;
            entry[to->id] = n.top;
            *ONE_PUSH(n.arena, &work) = to;
        }
    }
}
