/*
 * ir_opt_array.h: checked contiguous-buffer fast-path lowering for Swift.Array.
 */
#ifndef RAPIDC_ONE_IR_OPT_ARRAY_H
#define RAPIDC_ONE_IR_OPT_ARRAY_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Specializes concrete trivial Swift.Array<T> subscript getter/setter/modify
 * and count.getter calls into checked contiguous-buffer fast paths, preserving
 * exact cond_fail bounds checks, COW uniqueness checks on mutation, and
 * fallback to the original stdlib call for non-native/bridged/shared storage. */
bool ir_opt_array_pass(IrModule *m, IrFunc *f, Arena *arena);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_ARRAY_H */
