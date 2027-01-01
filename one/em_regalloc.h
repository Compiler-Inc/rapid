/*
 * em_regalloc.h: -O/-Osize full GP + FP register home allocator.
 *
 * Allocates callee-saved GPRs (x19..x28) and FPRs (d8..d15), plus zero-save
 * caller-saved GPRs (x2..x8) and FPRs (d3..d7, d16..d31) in call-free leaf
 * functions, with loop-weighted copy coalescing, post-coloring alias-free
 * register sharing, dynamic bitsets, throwing-function support (reserving x21),
 * and non-overlapping scalar stack slot coloring.
 * -Onone never calls em_regalloc_plan(), so plan->reg_homes and plan->slot_regs
 * stay NULL.
 */
#ifndef RAPIDC_ONE_EM_REGALLOC_H
#define RAPIDC_ONE_EM_REGALLOC_H

#include "em_internal.h"

static inline int em_reg_of(const EmFn *e, const IrValue *v) {
    if (!e || !e->plan || !e->plan->reg_homes || !v || !e->f || v->id >= e->f->value_count)
        return 0;
    return (int)e->plan->reg_homes[v->id];
}

/* Follows static begin_access chains to check whether an address refers to a
 * register-promoted non-escaping scalar alloc_stack slot. */
static inline int em_slot_reg_of(const EmFn *e, const IrValue *addr) {
    if (!e || !e->plan || !e->plan->slot_regs || !addr || !e->f)
        return 0;
    for (int depth = 0; depth < 8 && addr; ++depth) {
        if (addr->id < e->f->value_count && e->plan->slot_regs[addr->id])
            return (int)e->plan->slot_regs[addr->id];
        if (!addr->def || addr->def->op != IR_BEGIN_ACCESS_OP ||
            (addr->def->at.flags & IR_F_DYNAMIC) || !addr->def->operand_count)
            break;
        addr = addr->def->operands[0];
    }
    return 0;
}

static inline int em_fp_reg_of(const EmFn *e, const IrValue *v) {
    if (!e || !e->plan || !e->plan->fp_reg_homes || !v || !e->f || v->id >= e->f->value_count)
        return 0;
    return (int)e->plan->fp_reg_homes[v->id];
}

static inline int em_fp_slot_reg_of(const EmFn *e, const IrValue *addr) {
    if (!e || !e->plan || !e->plan->fp_slot_regs || !addr || !e->f)
        return 0;
    for (int depth = 0; depth < 8 && addr; ++depth) {
        if (addr->id < e->f->value_count && e->plan->fp_slot_regs[addr->id])
            return (int)e->plan->fp_slot_regs[addr->id];
        if (!addr->def || addr->def->op != IR_BEGIN_ACCESS_OP ||
            (addr->def->at.flags & IR_F_DYNAMIC) || !addr->def->operand_count)
            break;
        addr = addr->def->operands[0];
    }
    return 0;
}

/* Assigns callee-saved register homes for eligible scalar SSA values and
 * non-escaping scalar alloc_stack slots under -O/-Osize. Updates *saves_io
 * with newly used registers (leaving max_holds reserved for em_hold()). */
bool em_regalloc_plan(EmFn *e, EmPlan *plan, uint32_t max_holds, uint32_t *saves_io);

/* Assigns callee-saved FP register homes (d8..d15) for eligible scalar FP SSA
 * values and non-escaping FP alloc_stack slots under -O/-Osize. */
bool em_fp_regalloc_plan(EmFn *e, EmPlan *plan, uint32_t *fp_saves_out);

/* Emits a 32- or 64-bit FP register move (no-op if dst == src). */
void em_regalloc_fmov(EmFn *e, int dst, int src, uint32_t size);

/* True if the value is an Int1 or 1-field Bool wrapper stored zero-extended. */
bool em_regalloc_is_int1(const EmFn *e, const IrValue *v);

/* True if t is FPIEEE32/64 or a 1-field trivial struct wrapper around one. */
bool em_is_scalar_fp_type(const EmFn *e, const Ty *t, uint32_t *out_size);

/* True if an address instruction result is exclusively consumed by same-block
 * foldable memory/address instructions with no intervening clobbers of its leaves. */
bool em_addr_is_dead_after_fold(EmFn *e, const IrValue *v);

/* Emits a 64-bit register move (no-op if dst == src). */
void em_regalloc_mov(EmFn *e, int dst, int src);

/* Zero-extends src to the width of v (1 bit for Int1/Bool, else 8*size bits) into dst. */
void em_regalloc_zext(EmFn *e, int dst, int src, const IrValue *v, uint32_t size);

/* True if every use of integer literal `v` is in the same block and strictly
 * folded into an ARM64 immediate by em_builtin_int.c without reading its home. */
bool em_literal_all_inline_imm(const EmFn *e, const IrInst *lit, const IrValue *v);

/* Emits parallel moves for reg-to-reg edge transfers using x14 as cycle breaker. */
typedef struct EmRegMove {
    uint8_t dst, src;
} EmRegMove;
void em_regalloc_parallel_moves(EmFn *e, EmRegMove *moves, uint32_t count);

#endif /* RAPIDC_ONE_EM_REGALLOC_H */
