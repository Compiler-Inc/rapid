/*
 * em_regcache.h: conservative per-basic-block ARM64 register and frame-slot cache.
 */
#ifndef RAPIDC_ONE_EM_REGCACHE_H
#define RAPIDC_ONE_EM_REGCACHE_H

#include "em_internal.h"

/* Invalidates the entire cache (block entry, calls, unknown control flow). */
void em_regcache_clear(EmFn *e);

/* Invalidates all cached frame-slot facts (both regs[] and slots[]),
 * preserving pure EM_REG_CONST register entries. */
void em_regcache_clear_slots(EmFn *e);

/* Invalidates a single general-purpose register (or clears all if reg == 29). */
void em_regcache_clobber_reg(EmFn *e, int reg);

/* Called from em_word() after emitting one 32-bit ARM64 instruction word.
 * Decodes the instruction and conservatively invalidates affected state
 * (or the entire cache for any control-flow, system, or unrecognized word). */
void em_regcache_on_word(EmFn *e, uint32_t word);

/* Called from em_symbol() around emitting an address load into reg. */
void em_regcache_on_symbol(EmFn *e, int reg);

/* Called from em_lea() after computing an address from m into reg. */
void em_regcache_on_lea(EmFn *e, int reg, EmMem m);

/* Attempts to satisfy em_const(e, reg, value) from the cache.
 * Returns true if handled (0 instructions or 1 mov), false to emit normally. */
bool em_regcache_const(EmFn *e, int reg, uint64_t value);

/* Records that em_const(e, reg, value) just materialized value into reg. */
void em_regcache_did_const(EmFn *e, int reg, uint64_t value);

/* Attempts to satisfy em_load(e, reg, from, size) from the cache.
 * Returns true if handled (0 instructions, 1 mov/zext, or 1 movz), false to emit normally. */
bool em_regcache_load(EmFn *e, int reg, EmMem from, uint32_t size);

/* Records that em_load(e, reg, from, size) just loaded from memory (zero-extended). */
void em_regcache_did_load(EmFn *e, int reg, EmMem from, uint32_t size);

/* Checks whether em_store(e, reg, to, size) can be skipped or should use xzr.
 * Returns true if the store is completely redundant and should be skipped.
 * Otherwise writes the effective source register (may substitute 31 for known 0) to *reg_io. */
bool em_regcache_before_store(EmFn *e, int *reg_io, EmMem to, uint32_t size);

/* Emits a store instruction word whose exact effective address is known to be `to`
 * of width `size`, invalidating only overlapping frame slots instead of clearing all. */
void em_regcache_emit_store_word(EmFn *e, EmMem to, uint32_t size, uint32_t word);

/* Records that em_store(e, reg, to, size) just wrote reg to memory. */
void em_regcache_did_store(EmFn *e, int reg, EmMem to, uint32_t size);

/* Records a known constant for canonical frame slot `to` without emitting a
 * store (only valid when the caller guarantees the slot is consumed before any
 * cache/slot clear). Returns false if the slot cannot be tracked safely. */
bool em_regcache_virtual_const(EmFn *e, EmMem to, uint32_t size, uint64_t value);

/* Emits real stores for any virtual_only constants overlapping `[at, at+size)`
 * so raw memory reads or same-slot copies observe initialized stack bytes. */
void em_regcache_materialize_range(EmFn *e, EmMem at, uint32_t size);

/* Finds a register (0..17 or 31 for xzr) whose low `size` bytes match `from`
 * for use directly as the source of em_store in copy_small, avoiding a load.
 * Returns -1 on miss. */
int em_regcache_find_store_reg(EmFn *e, EmMem from, uint32_t size);

#endif /* RAPIDC_ONE_EM_REGCACHE_H */
