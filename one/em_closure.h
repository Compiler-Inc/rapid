/*
 * em_closure.h: what em_closure.c, em_box.c and em_block.c share, and what the frame asks about closures on the stack.
 *
 * A closure has two parts that are not its body: the code that makes its context, and three things that read it again,
 * the forwarder, the destroy function and, for blocks, the copy helpers. The first is a handler and writes machine code.
 * The others are written as IR and go through the emitter like any function. So they throw, suspend, pass arguments on
 * the stack and handle types of unknown size without a word about it here.
 */
#ifndef RAPIDC_ONE_EM_CLOSURE_H
#define RAPIDC_ONE_EM_CLOSURE_H

#include "em_internal.h"

enum {
    EM_OBJECT_HEADER = 16,       /* metadata and reference count */
    EM_METADATA_POINT = 16,      /* a box's metadata pointer leads behind the destroy function and the empty witness table */
    EM_HEAP_MASK = 7,            /* least alignment of a heap object, minus one */
};

/* ---- Functions that the emitter adds (em_box.c) ---- */

/* The context as a parameter: self of a method, which is the register that a closure's context comes in. It is an address
 * without ownership, since whoever calls keeps the context alive. */
IrSlotTy em_context_slot(OneCx *cx);
/* A private function with an open body. With a context, its last parameter is that context, and its types are those that the
 * callee of the closure declares. False after a refusal. */
bool em_add_func(EmModule *em, const char *symbol, const IrSig *sig, const AbiBox *context, SrcLoc loc, IrB *out);
IrValue *em_ir_word(IrB *b, uint64_t n);
IrValue *em_ir_at(IrB *b, IrValue *pointer, uint32_t offset);            /* pointer + offset */
IrValue *em_ir_addr(IrB *b, IrValue *pointer, const Ty *type);           /* the same place as an address */
/* A C function of the runtime that only looks at its arguments and returns nothing. */
void em_ir_call(IrB *b, const char *function, IrValue *const *args, uint32_t count);

/* ---- Walking through a context ----
 * Captures behind one of unknown size have no fixed offset, so they are visited in order, all of them. */
typedef struct EmWalk {
    IrB *b;
    const AbiBox *box;
    IrValue *base;               /* the context, a raw pointer */
    IrValue *end, *mask;         /* NULL as long as offsets are known: bytes so far, alignment minus one so far */
} EmWalk;
EmWalk em_walk(IrB *b, const AbiBox *box, IrValue *context_param);
/* Where capture `k` lies. `type`: the capture's, as code in this function has to name it. */
IrValue *em_walk_capture(EmWalk *w, uint32_t k, const Ty *type);
void em_walk_end(EmWalk *w, IrValue **size, IrValue **mask);

/* ---- For the frame ----
 * The context that a partial_apply makes; NULL after a refusal. One on the stack is box->size bytes in the frame, 16 aligned, at
 * plan->owners[result id]. Its size is always known, for what has none is captured by address there. */
const AbiBox *em_closure_context(EmFn *e, const IrInst *partial_apply);

/* ---- Records and code ---- */
void em_mov(EmFn *e, int to, int from);
void em_record_begin(EmModule *em, const char *symbol, uint32_t *start);   /* in the constant data, 8 aligned */
bool em_record_end(EmModule *em, const char *symbol, uint32_t start);

#endif
