/*
 * ir_opt_utf8.h: general canonical IR passes for byte-scanning loops,
 * nothrow small-callee inlining, dead stack-closure cleanup, inverted
 * branch simplification, and hoisted loop bounds-check elimination.
 */
#ifndef RAPIDC_ONE_IR_OPT_UTF8_H
#define RAPIDC_ONE_IR_OPT_UTF8_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs general canonical IR cleanups and loop optimizations on f.
 * Returns true if f was modified. */
bool ir_opt_utf8_pass(IrModule *m, IrFunc *f, Arena *arena);

/* Check the literal separator before inlining opens its initializer. */
bool ir_opt_utf8_split(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_thread_bool_joins(IrModule *m, IrFunc *f);

typedef enum {
    IR_UTF8_SLICE_NONE, IR_UTF8_SLICE_READ, IR_UTF8_SLICE_NEXT, IR_UTF8_SLICE_STEP,
    IR_UTF8_SLICE_RANGE
} IrUtf8SliceOp;

IrUtf8SliceOp ir_opt_utf8_slice_op(const IrInst *call);
bool ir_opt_utf8_slice_indices(IrModule *m, IrFunc *f, Arena *arena);

/* Runs late canonical lowerings (fixed-width int / literal / witness-ext ops
 * and zero-ARC direct native Array<T> reads) after IPO/inlining.
 * Returns true if f was modified. */
bool ir_opt_utf8_late_pass(IrModule *m, IrFunc *f, Arena *arena);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_UTF8_H */
