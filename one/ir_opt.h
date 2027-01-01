/*
 * ir_opt.h: ownership-preserving canonical IR optimization passes.
 *
 * Every pass is individually switchable via IrOptPass bitmask.
 * At -Onone only IR_OPT_ALL_NONE runs (unchanged baseline cleanup).
 * At -O and -Osize IR_OPT_ALL_OPT runs, preserving exact observable behavior
 * (stdout, exit codes, traps and their order, deinit order, exclusivity,
 * concurrency, debug scopes, ownership, borrows, and stack LIFO order).
 */
#ifndef RAPIDC_ONE_IR_OPT_H
#define RAPIDC_ONE_IR_OPT_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Keep the defining block on each result in sync when moving an
 * instruction or splicing a continuation into another block. */
static inline void ir_opt_set_block(IrInst *i, IrBlock *block) {
    i->block = block;
    for (uint32_t r = 0; r < i->result_count; ++r) i->results[r]->block = block;
}

static inline void ir_opt_set_tail_block(IrInst *first, IrBlock *block) {
    for (IrInst *i = first; i; i = i->next) ir_opt_set_block(i, block);
}

typedef enum IrOptPass {
    IR_OPT_FORWARD_NOOPS = 1u << 0, /* identity casts, trivial copy/borrow/move forwarding */
    IR_OPT_CSE_PURE      = 1u << 1, /* intra-block pure side-effect-free CSE */
    IR_OPT_DCE_PURE      = 1u << 2, /* worklist dead pure instruction elimination */
    IR_OPT_CONST_FOLD    = 1u << 3, /* constant folding, algebraic identities, extract/cond_fail */
    IR_OPT_CFG_FOLD      = 1u << 4, /* constant cond_br folding & unreachable block cleanup */
    IR_OPT_STACK_FWD_DSE = 1u << 5, /* intra-block store-to-load forwarding & DSE on alloc_stack */
    IR_OPT_COPY_THREAD   = 1u << 6, /* redundant copy/move & empty-block jump threading */
    IR_OPT_STDLIB_INTRIN = 1u << 7, /* lower concrete Swift.Int/UInt/Bool/FP stdlib ops to IR builtins */
    IR_OPT_INLINE        = 1u << 8, /* inline small acyclic canonical leaf functions */

    IR_OPT_ALL_NONE = IR_OPT_FORWARD_NOOPS | IR_OPT_CSE_PURE | IR_OPT_DCE_PURE,
    IR_OPT_ALL_OPT  = IR_OPT_ALL_NONE | IR_OPT_CONST_FOLD | IR_OPT_CFG_FOLD |
                      IR_OPT_STACK_FWD_DSE | IR_OPT_COPY_THREAD | IR_OPT_STDLIB_INTRIN |
                      IR_OPT_INLINE,
} IrOptPass;

/* Returns the default pass mask enabled for the module's optimization level. */
uint32_t ir_opt_default_mask(const IrModule *m);

/* Human-readable name for a single IrOptPass flag. */
const char *ir_opt_pass_name(IrOptPass pass);

/* Runs only the passes selected in pass_mask on a verified canonical function. */
bool ir_opt_func_with(IrModule *m, IrFunc *f, uint32_t pass_mask);

/* Runs the default passes for m->cx->options->optimize on a canonical function. */
bool ir_opt_func(IrModule *m, IrFunc *f);
/* The exact value bits of a fixed-width scalar integer literal. */
bool ir_opt_integer_literal(const IrValue *v, uint64_t *value, uint32_t *width);

/* Module pipeline. Components are returned in callee-first order. */
IrFunc **ir_opt_order(Arena *arena, IrFunc *const *batch, uint32_t count);
bool ir_opt_discover(IrModule *m, IrFunc *f);
bool ir_opt_func_phase1(IrModule *m, IrFunc *f);
bool ir_opt_func_phase2(IrModule *m, IrFunc *f);
bool ir_opt_finish_projections(IrModule *m, IrFunc *f);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_H */
