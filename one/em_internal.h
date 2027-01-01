/* Private contract for the machine-code writers. All offsets are frozen
 * before writing a body. A plan and its state last one function. */
#ifndef RAPIDC_ONE_EM_INTERNAL_H
#define RAPIDC_ONE_EM_INTERNAL_H

#include "em.h"

#include "async_frame.h"

/* Synchronous frames grow down from x29. Homes and saves are distances
 * below it, incoming stack arguments start at x29+16. Outgoing arguments
 * start at sp. A suspended function instead uses base + origin + offset.
 * No handler may retain a stack address across a suspension. */
/* Where an opened type or pack element has its metadata, and behind it its witness tables. */
typedef struct EmOpened {
    const Ty *type;
    uint32_t offset, tables;
} EmOpened;

typedef struct EmPlan {
    uint32_t frame_bytes, outgoing_bytes;
    uint32_t scratch_offset, scratch_bytes;
    uint32_t saved[29];                /* x19..x28: how far below x29, zero if unavailable; async: not zero */
    uint32_t fp_saved[16];             /* d8..d15: how far below x29, zero if unused */
    uint32_t save_bytes;               /* they lie in pairs between x29 and the slots, the way unwinding wants it */
    uint32_t result_address;           /* combined indirect result, if any */
    uint32_t error_address;            /* extra buffer for a typed error */
    uint32_t *arguments;               /* hidden argument homes by AbiCall index */
    uint32_t *owners;                  /* dynamic allocation record or stack closure context by value id */
    uint32_t *accesses;                /* persistent access record by value id */
    uint8_t base;
    uint32_t origin;
    /* A coroutine has two frames: that of x29 ends at the yield, the buffer
     * behind `base` lasts. An offset with EM_BUFFER lies in the buffer. */
    bool *lasting;                     /* by value id: used behind the yield */
    uint32_t buffer_bytes;
    bool buffer_owned;                 /* more than the caller's memory can hold, or stricter aligned: allocated */
    uint32_t *lent_arguments;          /* by token id: copies that a coroutine may read until its call ends */
    EmOpened *opened;
    uint32_t opened_count, opened_cap;
    uint32_t yielded;                  /* the part of a yield that goes to memory */
    bool frameless;                    /* omit fp/lr save/restore and sp frame adjustment */
    bool fast_tail;                    /* single-block frameless tail-forwarding thunk */
    bool dynamic_sp;                   /* EM_SYNC: untracked/runtime sp shifts; fall back to x29-relative slots */
    uint8_t *reg_homes;                /* -O/-Osize: callee-saved GPR (19, 22..28) by value id, or 0 */
    uint8_t *slot_regs;                /* -O/-Osize: promoted non-escaping scalar alloc_stack GPR by value id, or 0 */
    uint8_t *fp_reg_homes;             /* -O/-Osize: callee-saved FP reg (8..15) by value id, or 0 */
    uint8_t *fp_slot_regs;             /* -O/-Osize: promoted non-escaping scalar FP alloc_stack (8..15) by value id, or 0 */
    uint32_t reg_homes_mask;           /* bitmask of registers assigned in reg_homes[] or slot_regs[] */
} EmPlan;
#define EM_CONTEXT_BYTES 16u           /* at the start of an async context; an offset in it is never zero */
#define EM_BUFFER 0x80000000u
#define EM_CALLER_BYTES 32u            /* what the caller of a coroutine passes, aligned to 8 */

typedef struct EmMemoEntry EmMemoEntry;

/* em_memo.h: finished parts of the type that is being put together. They lie `depth` bytes above sp. */
typedef struct EmMemo {
    EmMemoEntry *entries;
    uint32_t count, room;
    uint32_t depth;
    ONE_VEC(uint32_t) outside;         /* the depth outside of each open region of a pack, whose size only the program knows */
} EmMemo;

typedef struct EmFnState {
    uint32_t mark;                     /* refusal count at entry */
    uint32_t scratch_used, held;
    const IrInst *inst;
    const IrInst *fused_through;        /* last instruction of a checked arithmetic group */
    struct EmBranches *branches;
    AfFunc *async;                     /* EM_ASYNC: the open function */
    EmMem stack_args;                  /* of the async call being prepared: they get to the stack at its end. No base: at sp */
    EmMemo *memo;
    int64_t sp_delta;                  /* bytes subtracted from x29 to reach current sp via em_adjust_sp */
    struct EmRegCache *regcache;
    const IrValue *last_cmp_val;       /* fused cmp+cset -> b.cond / cbz */
    uint32_t last_cmp_pc;
    uint32_t last_cmp_cset_pc;
    uint32_t last_cmp_nrels;
    uint8_t last_cmp_cond;
    uint8_t last_cmp_cbz_reg;          /* 0..30 if cmp xR, #0 (eq/ne, zero-ext); else 31 */
    bool has_last_cmp;
    bool tail_returned;                /* immediately preceding IR_APPLY_OP already emitted restore + b callee */
} EmFnState;

int em_cold_trap_label(EmFn *e);

static inline bool em_ok_inline(const EmFn *e) {
    return e && e->state && one_clean_since(e->cx, e->state->mark) &&
           me_ok(e->em->me) && (!e->em->rt || !e->em->rt->error);
}
#define em_ok(e) em_ok_inline(e)

/* The raw word and PC refer to the text section. em_symbol and em_runtime
 * accept names without the object prefix, as in IrFunc. EmRange.symbol
 * is the actual object symbol, including its leading underscore. */
void em_word(EmFn *e, uint32_t word);
uint32_t em_pc(EmFn *e);
bool em_range(EmModule *em, EmRange range);
/* Global storage of a type whose size only the runtime knows (em_global.c): makes room for the value, or x9 = where it is. */
bool em_global_allocate(EmFn *e, const IrGlobal *g);
bool em_global_project(EmFn *e, const IrGlobal *g);
bool em_object_error(OneCx *cx, const MeBuilder *me, SrcLoc loc);
bool em_need_foreign(void *em, const RtDecl *type);  /* rec_type.c: a record mentions a C type */
const char *em_objc_protocol(void *em, const RtDecl *proto);  /* rec_type.c: a record requires a protocol of Objective-C */
bool em_link(EmModule *em);          /* em_link.c: the libraries that a linker needs for this object, once at the end */
bool em_define_symbol(EmModule *em, SrcLoc loc, const char *name, IrLinkage linkage,
                      int section, uint32_t align_p2, uint32_t *start);
bool em_patch_branches(EmFn *e);
bool em_blocks(EmFn *e);              /* the body: all blocks in order */
bool em_debug_begin(EmModule *em);
bool em_debug_finish(EmModule *em);
bool em_unwind(EmModule *em);         /* em_unwind.c: when all code is written */
uint32_t em_saves(const EmPlan *plan); /* for EmRange */

bool em_plan(EmFn *e, EmPlan *plan);
/* A hidden argument for a parameter pack (em_pack.c). An array for it lies below sp in a region that *opened counts;
 * em_pack_close takes back that many and changes x9 only. */
bool em_pack_argument(EmFn *e, int reg, const AbiArg *arg, uint32_t *opened);
void em_pack_close(EmFn *e, uint32_t count);
/* What was at sp before the last `count` regions. In x13 unless there are none. */
EmMem em_pack_above(EmFn *e, uint32_t count);
EmMem em_slot(EmFn *e, uint32_t offset);
bool em_instruction(EmFn *e, const IrInst *inst);
void em_adjust_sp(EmFn *e, uint32_t size, bool allocate);
const AbiCall *em_call_plan(EmFn *e, const IrInst *inst);
const AbiBox *em_closure_context(EmFn *e, const IrInst *partial_apply);
bool em_super_record(EmFn *e, const IrInst *lookup, EmMem record);
bool em_class_word(EmFn *e, int reg, int base, const RtDecl *owner,
                   const RtClassMembers *layout, uint32_t offset);
/* The class of an object of `cls` or of a class below it, em_field.c. */
void em_object_class(EmFn *e, int reg, int object, const RtDecl *cls);
bool em_generic_argument(EmFn *e, int reg, const AbiArg *arg);
/* A miss leaves the register alone and does not ask the runtime. */
bool em_lookup_generic(EmFn *e, int reg, AbiArgKind kind, const Ty *type,
                       const Dcl *proto, bool *found);
bool em_recover(EmFn *e, int reg, const AbiGeneric *key);
/* The places of what em_bind_opened copied. False after a refusal. */
bool em_opened_place(EmFn *e, const Ty *opened, EmMem *metadata, EmMem *tables, uint32_t *table_count);
/* The registers and the stack pointer of a function, without parameters and results. */
void em_frame_open(EmFn *e);
void em_frame_restore(EmFn *e);
void em_frame_close(EmFn *e);
bool em_call_can_tail(const EmFn *e, const IrInst *i, const AbiCall *abi);
bool em_tail_noop_op(IrOp op);
bool em_emit_dyn_alloc_helpers(EmModule *em);
bool em_fixed_box_offset(EmFn *e, const Ty *type, uint32_t *out_offset);
bool em_pair_ok(EmMem m);
uint32_t em_pair_word(uint32_t op, int rt, int rt2, EmMem m);
bool em_can_fold_literal_apply(const EmFn *e, const IrInst *i);
uint32_t em_single_element_move(const EmFn *e, const IrInst *i);
bool em_try_fold_literal_apply(EmFn *e, const IrInst *i);
bool em_stack_function(EmModule *em, IrFunc *f, EmFrame frame);
bool em_coro_lasting(EmFn *e, EmPlan *plan);
bool em_coro_buffer(EmFn *e);
void em_coro_free(EmFn *e);
bool em_pass(EmFn *e, EmMem value, const AbiPiece *pieces, const AbiSpot *spots,
             uint32_t count, bool outgoing);
bool em_result_edge(EmFn *e, const IrInst *term, uint32_t index,
                    const AbiResults *results, EmMem value);
/* Where a stack argument of the call being written goes, and where one of this function is. */
EmMem em_outgoing(const EmFn *e, uint32_t offset);
EmMem em_incoming(EmFn *e, uint32_t offset);

/* ---- Async functions (em_async.c) ----
 * The homes, the scratch of the running instruction included, lie in the function's async context and survive a
 * suspension. Registers, a held one too, and everything at sp do not. Labels work as in any function.
 *
 * What compiler/async_*.h offers for an AfFunc can write into the function, between two em_ calls: em_async_frame is
 * the open function, em_async_module what these files need outside of one, and em_async_mem turns a place in the
 * context into their operand. Storage that lives longer than an instruction, such as that of a continuation, may be
 * taken with af_slot whenever it is needed: the size of the context is written at the end. */
AfModule *em_async_module(EmModule *em);
AfFunc *em_async_frame(EmFn *e);                  /* refuses and gives NULL outside of an async function */
AfMem em_async_mem(EmFn *e, EmMem m);
/* Ends in a runtime function that comes back later. Its other arguments are in their registers; the address to go on
 * at and our context are put into the two given here, -1: into none. from_child: it comes back with the context of a
 * child task or callee, whose first word is ours, instead of with ours. What it returns is in x0-x7, d0-d7 and x20. */
bool em_suspend(EmFn *e, const char *function, int resume_reg, int context_reg, bool from_child);
bool em_hop(EmFn *e, EmMem executor);             /* go on there; the pair is in the context */
/* Number of the piece that is being written, different for all pieces of a module; 0 outside of async functions. */
uint32_t em_async_piece(const EmFn *e);

/* The two halves of a call around the loading of its arguments, and the end of the function. */
bool em_async_call_begin(EmFn *e, const IrInst *i, const AbiCall *abi, const IrFunc *direct, AfCall *call);
bool em_async_call_end(EmFn *e, const AbiCall *abi, AfCall *call);
bool em_async_leave(EmFn *e, bool failure);
bool em_async_finish(EmModule *em);

static inline EmMem em_at(EmMem m, uint32_t displacement) {
    m.offset += displacement;
    return m;
}

#endif
