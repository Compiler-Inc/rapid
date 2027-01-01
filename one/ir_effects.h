/*
 * ir_effects.h: shared escape, alias, purity, and side-effect analysis.
 *
 * Provides one canonical source of truth for:
 *   - Instruction effect flags (readonly, readnone, may_trap, may_release,
 *     may_throw, may_suspend, may_yield, speculatable).
 *   - Memory root / access-path resolution & conservative may_alias queries.
 *   - Flow-insensitive escape analysis (noescape for stack slots, boxes,
 *     heap objects, closures, and function parameters).
 *   - Module-level interprocedural function summaries (fixed-point over direct
 *     calls; external/indirect calls are conservatively unknown).
 *
 * Every query is strictly conservative when in doubt.
 */
#ifndef RAPIDC_ONE_IR_EFFECTS_H
#define RAPIDC_ONE_IR_EFFECTS_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum IrEffectFlags {
    IR_EFF_NONE             = 0,
    IR_EFF_READ_MEM         = 1u << 0,  /* reads non-local / heap / global / arg memory */
    IR_EFF_WRITE_MEM        = 1u << 1,  /* writes non-local / heap / global / arg memory */
    IR_EFF_READ_LOCAL       = 1u << 2,  /* reads a provably non-escaping alloc_stack */
    IR_EFF_WRITE_LOCAL      = 1u << 3,  /* writes a provably non-escaping alloc_stack */
    IR_EFF_ALLOC            = 1u << 4,  /* allocates heap memory (alloc_ref / alloc_box / ...) */
    IR_EFF_RELEASE          = 1u << 5,  /* may decrement refcount, run deinit, or free */
    IR_EFF_TRAP             = 1u << 6,  /* may trap (cond_fail, div/rem, checked trunc, trap) */
    IR_EFF_THROW            = 1u << 7,  /* may throw an error */
    IR_EFF_SUSPEND          = 1u << 8,  /* may suspend an async task */
    IR_EFF_YIELD            = 1u << 9,  /* may yield a coroutine */
    IR_EFF_MAY_CALL         = 1u << 10, /* may call unseen or side-effecting code */
    IR_EFF_BARRIER          = 1u << 11, /* atomic ordering barrier / fence */
    IR_EFF_DEBUG            = 1u << 12, /* debug_value / non-semantic marker */
    IR_EFF_NON_SPECULATABLE = 1u << 13, /* unsafe to speculate above a guarding branch */

    IR_EFF_ALL_MEM = IR_EFF_READ_MEM | IR_EFF_WRITE_MEM,
    IR_EFF_UNKNOWN = IR_EFF_ALL_MEM | IR_EFF_ALLOC | IR_EFF_RELEASE |
                     IR_EFF_TRAP | IR_EFF_THROW | IR_EFF_MAY_CALL |
                     IR_EFF_BARRIER | IR_EFF_NON_SPECULATABLE,
} IrEffectFlags;

typedef enum IrMemRootKind {
    IR_ROOT_UNKNOWN = 0,
    IR_ROOT_STACK,   /* alloc_stack */
    IR_ROOT_BOX,     /* alloc_box */
    IR_ROOT_OBJECT,  /* alloc_ref / alloc_ref_dynamic / alloc_error_box */
    IR_ROOT_PARAM,   /* entry-block parameter */
    IR_ROOT_GLOBAL,  /* global_addr / global_init_addr */
    IR_ROOT_STRING,  /* string_literal */
} IrMemRootKind;

enum { IR_EFFECTS_MAX_PATH = 8 };

typedef enum IrPathStepKind {
    IR_PSTEP_FIELD = 1, /* struct_element_addr or ref_element_addr (decl) */
    IR_PSTEP_TUPLE = 2, /* tuple_element_addr (index) */
} IrPathStepKind;

typedef struct IrPathStep {
    uint8_t kind;       /* IrPathStepKind */
    uint32_t index;     /* tuple element index */
    const Dcl *decl;    /* field declaration */
} IrPathStep;

/* Decomposed address/object provenance used by alias queries. */
typedef struct IrAccessPath {
    const IrValue *root;
    IrMemRootKind kind;
    IrPathStep steps[IR_EFFECTS_MAX_PATH];
    uint32_t step_count;
    bool has_dynamic;   /* crossed index_addr, tail_addr, cast, enum payload, etc. */
    bool truncated;     /* exceeded IR_EFFECTS_MAX_PATH */
} IrAccessPath;

/* Interprocedural summary for a single function. */
typedef struct IrFuncEffects {
    const IrFunc *func;
    uint32_t flags;         /* aggregated IrEffectFlags */
    bool has_body;
    bool readonly;          /* no writes, alloc, release, trap, throw, suspend, yield, barrier */
    bool readnone;          /* readonly and no non-local memory reads */
    bool noreturn;          /* body exists and has no return/throw exits */
    bool nounwind;          /* cannot throw */
    uint64_t arg_reads;     /* bit i set if entry param i may be read (i < 64) */
    uint64_t arg_writes;    /* bit i set if entry param i may be written (i < 64) */
    uint64_t arg_escapes;   /* bit i set if entry param i may escape (i < 64) */
} IrFuncEffects;

/* Module-wide table of function effect summaries. */
typedef struct IrModuleEffects {
    const IrModule *module;
    Arena *arena;
    uint32_t func_count;    /* capacity = max func->id + 1 */
    IrFuncEffects **by_id;  /* indexed by IrFunc.id */
} IrModuleEffects;

/* Per-function escape and effect analysis context. */
typedef struct IrEffects {
    const IrFunc *func;
    const IrModuleEffects *mod_effects; /* optional; may be NULL */
    Arena *arena;
    uint32_t value_count;
    bool *escaped;          /* indexed by IrValue.id (< value_count) */
    uint32_t func_flags;    /* aggregated IrEffectFlags over all instructions */
} IrEffects;

/* Build module-level bottom-up fixed-point summaries (conservative on unknown/indirect). */
IrModuleEffects *ir_effects_module(const IrModule *m, Arena *arena);

/* Look up a function's summary in `me` (returns conservative summary if missing). */
const IrFuncEffects *ir_effects_func_summary(const IrModuleEffects *me, const IrFunc *f);

/* Analyze a single function (with optional module summaries `me`, may be NULL). */
IrEffects *ir_effects_analyze(const IrFunc *f, Arena *arena, const IrModuleEffects *me);

/* ---- Escape & Provenance queries ---- */

/* True iff `v` is proven not to escape the function (alloc_stack, alloc_box,
 * alloc_ref, partial_apply, or entry param). Returns false for NULL or unknown. */
bool ir_effects_noescape(const IrEffects *ef, const IrValue *v);

/* Resolve the root object/storage and static field/tuple path of `v`. */
IrAccessPath ir_effects_path(const IrValue *v);

/* Return just the root value behind projections, casts, and borrow wrappers. */
const IrValue *ir_effects_root(const IrValue *v);

/* Conservative alias query: returns false ONLY when `a` and `b` are proven
 * disjoint (distinct local allocs, distinct globals, non-escaping local vs
 * param/global, or same base with disjoint static field/tuple paths). */
bool ir_effects_may_alias(const IrEffects *ef, const IrValue *a, const IrValue *b);

/* ---- Instruction-level queries ---- */

/* Compute IrEffectFlags bitmask for instruction `i`. */
uint32_t ir_effects_inst(const IrEffects *ef, const IrInst *i);

/* Pure/effect predicates: */
bool ir_effects_readonly(const IrEffects *ef, const IrInst *i);
bool ir_effects_readnone(const IrEffects *ef, const IrInst *i);
bool ir_effects_may_trap(const IrEffects *ef, const IrInst *i);
bool ir_effects_may_release(const IrEffects *ef, const IrInst *i);
bool ir_effects_may_throw(const IrEffects *ef, const IrInst *i);
bool ir_effects_is_speculatable(const IrEffects *ef, const IrInst *i);

/* Mod-ref queries against a specific address `addr`: */
bool ir_effects_inst_may_write_addr(const IrEffects *ef, const IrInst *i, const IrValue *addr);
bool ir_effects_inst_may_read_addr(const IrEffects *ef, const IrInst *i, const IrValue *addr);

/* Convenience builtin classification (used by ir_effects_inst and scalar passes). */
uint32_t ir_effects_builtin(const IrInst *i);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_EFFECTS_H */
