/*
 * em.h: from IR to arm64 machine code in one Mach-O object.
 *
 * Every IR value has a home in the frame. A handler loads what it needs from homes into scratch registers, works, and
 * stores the result to the result's home. Nothing stays in a register between two instructions, so handlers need to
 * know nothing about each other.
 *
 * Three kinds of frame hide behind the same functions:
 *   sync        homes at [x29 - n]; generic arguments copied to the frame in the prologue
 *   async       homes in the async context (x22) through async_frame.h
 *   coroutine   homes that live across the yield are in the coroutine's buffer
 *
 * Scratch: x0-x17 and d0-d7, d16-d31 within one handler. x18 never. x19-x28 only through em_hold, which never gives one
 * that has a role in this function: x20 (self, context, error of an async return), x21 (error), x22 (async context).
 * x16 and x17 belong to the helpers: em_symbol, em_lea and every load or store whose offset does not fit, em_runtime and
 * jumps that are too far may overwrite both, so a handler keeps nothing in them across a call of a function of this
 * header.
 *
 * The frame is planned before the first instruction is written: em_internal.h has the plan, which the emission packages
 * share and nobody else includes. It fixes the homes, the saves, room for outgoing arguments, the places that live from
 * one instruction to another (accesses, tokens, continuations) and the scratch room that each op declares, so that no
 * offset changes afterwards. Two values share a home only if their lifetimes are apart on every path, loops included,
 * and the address of neither has escaped. At a suspension or a yield no address made from the stack pointer and no
 * held register survives; results and status are put into homes before a runtime function frees anything.
 */
#ifndef RAPIDC_ONE_EM_H
#define RAPIDC_ONE_EM_H

#include "one_abi.h"
#include "rq.h"
#include "sym_rt.h"

#include "codegen_abi.h"
#include "macho_emit.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EmPlan;      /* em_internal.h */

/* What lies where in a section: written by whoever writes it, read by gate_check. Padding is a range of its own, so that
 * alignment is never taken for code, and a function that is split at suspensions has one range for each piece. */
typedef enum EmRangeKind { EM_RANGE_CODE = 0, EM_RANGE_DATA, EM_RANGE_PAD } EmRangeKind;
typedef struct EmRange {
    EmRangeKind kind;
    int section;
    uint32_t start, end;
    const char *symbol;              /* the function or record; NULL for padding */
    bool resume;                     /* CODE: entered through a pointer in the async context, not by a call */
    bool says_saves;                 /* CODE: the frame saves the registers of `saves`; if not, em_unwind.c finds them */
    uint32_t saves;                  /* a bit for each of x19 to x28 */
} EmRange;

typedef struct EmModule {
    OneCx *cx;
    IrModule *ir;
    CgModule *cg;                    /* symbols and sections only; its structs[] and enums[] are not ours */
    MeBuilder *me;                   /* cg's builder */
    RtEmit *rt;                      /* for the rt_* functions */
    void *async;                     /* AfModule of async_frame.h; owned by em_async.c */
    struct EmDebug *debug;           /* em_debug.c: line table rows; NULL if off */
    struct Dbg *dbg;                 /* dbg_vars.c: scopes, variables and types; NULL if off */
    struct EmConstPool *strings;     /* em_const.c */
    struct ObjcMap *protocols;       /* rec_objc_protocol.c: the Objective-C records of protocols that are written */
    struct EmConfCache *conf_cache;  /* em_conf.c: memoized type/conformance accessability queries */
    uint32_t rec_def_mark;           /* rec_protocol.c: me->tracked_defs count at rec_begin */
    ONE_VEC(EmRange) ranges;         /* in the order of writing */
    bool body_open;                  /* a function body is being written: no other function may start */
} EmModule;

typedef enum EmFrame { EM_SYNC = 0, EM_ASYNC, EM_CORO } EmFrame;

typedef struct EmMem {               /* a place in memory: base register + offset */
    uint8_t base;
    int64_t offset;
} EmMem;

typedef enum EmHomeKind {
    EM_HOME_NONE = 0,                /* no bits: Void, thin metatype, unused */
    EM_HOME_SLOT,                    /* the value's bytes are in the frame. An address value: the pointer is */
    EM_HOME_FRAME_ADDR               /* address value that is the address of frame memory itself: alloc_stack */
} EmHomeKind;
typedef struct EmHome {
    EmHomeKind kind;
    uint32_t offset;                 /* from the frame's base for homes */
    uint32_t size, align;
} EmHome;

typedef struct EmFn {
    EmModule *em;
    OneCx *cx;
    IrFunc *f;
    EmFrame frame;
    const AbiCall *abi;
    EmHome *homes;                   /* by IrValue.id */
    int *labels;                     /* by IrBlock.id */
    /* Opened types and pack elements; their metadata and tables have fixed places in the frame. */
    const Ty *const *opened; uint32_t opened_count;
    const struct EmPlan *plan;
    struct EmFnState *state;         /* private to em_frame.c */
} EmFn;
#define em_refuse(e, why, cap, inst, ...) one_refuse((e)->cx, ONE_EMIT, (why), (cap), (inst)->loc, __VA_ARGS__)

/* ---- Frame (em_frame.c) ---- */
EmMem em_home(EmFn *e, const IrValue *v);                /* its bytes; for an address value see em_addr */
/* Room until the end of the instruction, out of what the plan has for this op. If that is not enough it refuses as BUG
 * and gives the start of the scratch area, so that the handler can go on; em_ok says so. */
EmMem em_scratch(EmFn *e, uint32_t size, uint32_t align);
/* A callee-saved register until the end of the instruction. -1 after a refusal: all are in use. */
int em_hold(EmFn *e);
bool em_ok(const EmFn *e);                               /* nothing in this function has refused so far */
int em_label(EmFn *e);
void em_place(EmFn *e, int label);
void em_jump(EmFn *e, int label);
void em_jump_fixed(EmFn *e, int label);
void em_jump_zero(EmFn *e, int reg, bool is64, bool if_zero, int label);
void em_jump_cond(EmFn *e, uint32_t cond, int label);
void em_jump_bit(EmFn *e, int reg, uint32_t bit, bool if_zero, int label);
/* Goes to successor `index` of the terminator: moves its edge operands to the homes of the block's parameters, behind
 * those the terminator provides, then jumps. All moves count as one: a loop that swaps two values works. The only place
 * that does this. */
bool em_edge(EmFn *e, const IrInst *term, uint32_t index);
/* Memory whose size is known at run time only. On entry x0: the size, x1: the alignment minus one; on return x0: the
 * aligned address. The plan keeps what the allocator gave, before alignment, in the place of `owner`; free uses that.
 * Last in, first out. */
bool em_dynamic_alloc(EmFn *e, const IrValue *owner);
bool em_dynamic_free(EmFn *e, const IrValue *owner);

/* ---- Values (em_value.c) ---- */
void em_load(EmFn *e, int reg, EmMem from, uint32_t size);           /* 1, 2, 4, 8; zero-extended */
void em_store(EmFn *e, int reg, EmMem to, uint32_t size);
void em_load_fp(EmFn *e, int reg, EmMem from, uint32_t size);
void em_store_fp(EmFn *e, int reg, EmMem to, uint32_t size);
void em_lea(EmFn *e, int reg, EmMem mem);
void em_copy_bytes(EmFn *e, EmMem to, EmMem from, uint32_t size);
void em_get(EmFn *e, int reg, const IrValue *v);                     /* a value of at most 8 bytes, or the address */
void em_put(EmFn *e, int reg, const IrValue *v);
void em_get_addr(EmFn *e, int reg, const IrValue *addr);             /* the pointer that an address value stands for */
/* copy, take or destroy one value of any type; both sides given as memory. EM_DESTROY: the value is at `to`. A type of unknown size goes through the runtime
 * with the metadata of tl_layout_type. */
typedef enum EmValueOp { EM_COPY = 0, EM_COPY_ASSIGN, EM_TAKE, EM_TAKE_ASSIGN, EM_DESTROY } EmValueOp;
bool em_value_op(EmFn *e, EmValueOp op, const Ty *lowered, EmMem to, EmMem from);
void em_retain(EmFn *e, int reg, const Ty *type);
void em_release(EmFn *e, int reg, const Ty *type);
bool em_enum_tag(EmFn *e, const Ty *type, EmMem value, int reg);     /* case number into reg */
bool em_enum_inject(EmFn *e, const Ty *type, const Dcl *the_case, EmMem value);

/* ---- Runtime values (em_meta.c) ---- */
bool em_metadata(EmFn *e, int reg, const Ty *type);                  /* complete metadata */
/* For functions that complete metadata and must not wait: x0 = the metadata, x1 = the state it is in. `request` as the
 * runtime has it: 0x13F asks for a complete layout, 0xFF for nothing but that it exists. With 0 it waits and x1 is not set. */
bool em_metadata_state(EmFn *e, const Ty *type, uint32_t request);
bool em_witness_table(EmFn *e, int reg, const Conf *conf);
bool em_metatype(EmFn *e, int reg, const Ty *metatype);              /* the bits of a metatype value */
bool em_size_align(EmFn *e, int size_reg, int align_reg, const Ty *type);
bool em_field_addr(EmFn *e, int reg, const Ty *base, const Dcl *field, int base_reg);
/* Where a stored property lies in an object of the class `base`. False without a report: only the runtime knows it. */
bool em_object_offset(OneCx *cx, const Ty *base, const Dcl *field, const GenSig *sig, uint32_t *out);
bool em_object_tail_offset(OneCx *cx, const Ty *base, const Ty *element, const GenSig *sig, uint32_t *out);
/* The three above are asked for formal types; a lowered one (TY_HAS_LOWERED) is a BUG, except that em_metatype takes the
 * lowered metatype and emits nothing for a thin one. */
/* An opened type or pack element: copy its metadata and `table_count` witness tables, which lie one after the other at
 * `tables`, to the place the plan has for it. The sources are not needed afterwards. The place is that of (kind, id, pack)
 * in this function and stays valid as long as the instruction that opened the type dominates. */
bool em_bind_opened(EmFn *e, const Ty *opened, EmMem metadata, EmMem tables, uint32_t table_count);

/* ---- Symbols and calls (em_call.c, em_foreign.c) ---- */
void em_symbol(EmFn *e, int reg, const char *symbol, bool here);     /* here: adrp + add, else through the GOT */
void em_runtime(EmFn *e, const char *function);                      /* bl to a C runtime function; args are set */
void em_const(EmFn *e, int reg, uint64_t value);
/* A complete call of `inst` (apply, try_apply, begin_apply) by the record. */
bool em_call(EmFn *e, const IrInst *inst, const AbiCall *abi);
bool em_foreign_call(EmFn *e, const IrInst *inst, const AbiCall *abi);
/* A call of an async function of the runtime, which has other arguments than one of Swift (em_task_wait.c). */
bool em_waits_in_runtime(const IrInst *inst);
bool em_runtime_wait(EmFn *e, const IrInst *inst);
bool em_prologue(EmFn *e);                                           /* parameters from their registers to homes */
bool em_epilogue(EmFn *e, const IrInst *inst);                       /* return, throw, unwind */

/* ---- Handlers: weak stubs in em_stubs.c, strong ones in the files of their topic ---- */
#define IR_OP(ID, name, operands, results, attributes, flags) bool em_op_##name(EmFn *e, const IrInst *i);
#include "ir_ops.def"
/* `builtin`: em_op_builtin finds the row in builtins.def and calls the handler. Also weak stubs. */
#define ONE_BUILTIN(ID, name, operands, results, who, flags) bool em_builtin_##ID(EmFn *e, const IrInst *i);
#include "builtins.def"
#undef ONE_BUILTIN

/* ---- Frames of the other kinds ---- */
bool em_async_function(EmModule *em, IrFunc *f);                     /* em_async.c */
bool em_coro_function(EmModule *em, IrFunc *f);                      /* em_coro.c */

/* ---- Module (em_module.c) ---- */
EmModule *em_module_new(OneCx *cx, IrModule *ir, CgModule *cg);
bool em_function(EmModule *em, IrFunc *f);
bool em_global(EmModule *em, IrGlobal *g);
bool em_finish(EmModule *em);                                        /* line table, async support, image info */
/* Marks the source position of the code that follows. */
void em_debug_loc(EmFn *e, SrcLoc loc);

/* Makers for rq_table.c, weak stubs */
bool em_write_dispatch_thunk(EmModule *em, RqItem *item);            /* em_method.c */
bool em_write_partial_apply(EmModule *em, RqItem *item);             /* em_closure.c */
bool em_write_box(EmModule *em, RqItem *item);                       /* em_box.c */
bool em_write_block_descriptor(EmModule *em, RqItem *item);          /* em_block.c */
bool em_write_metadata(EmModule *em, RqItem *item);                  /* rec_type.c */
bool em_write_metadata_access(EmModule *em, RqItem *item);
bool em_write_opaque_descriptor(EmModule *em, RqItem *item);
bool em_write_keypath_pattern(EmModule *em, RqItem *item);           /* rec_keypath.c */
bool em_write_witness_table(EmModule *em, RqItem *item);             /* rec_conf.c */
bool em_write_witness_table_access(EmModule *em, RqItem *item);
bool em_write_protocol(EmModule *em, RqItem *item);
bool em_write_objc_ref(EmModule *em, RqItem *item);                  /* rec_objc.c */

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_EM_H */
