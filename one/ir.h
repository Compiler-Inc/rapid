/*
 * ir.h: the one intermediate representation, for all Swift code, synchronous and asynchronous.
 *
 * It is the stock compiler's SIL in shape and meaning: basic blocks with parameters instead of phi nodes; whole
 * values, never registers; explicit ownership. A value is either an object or an address.
 *
 * Ownership rules, checked by ir_verify on every path:
 *   owned       consumed exactly once
 *   guaranteed  never consumed. A borrow of its own (result letter g) is valid until its end_borrow; a parameter until
 *               the function returns; a part of a value (letter p) as long as that value, without an end_borrow
 *   unowned     copied by the very next use
 *   none        trivial value, address or metatype: no rule
 *   stack       alloc_stack, alloc_pack, partial_apply on the stack and begin_apply are closed last in, first out
 *   edges       what a terminator hands to a successor is checked on that edge only: see "Successors" in ir_ops.def
 * Types whose size is not known here (TlClass.address_only) exist only behind addresses.
 *
 * Types: those of values are lowered; those in attributes, Substs and Conf are formal, except where ir_ops.def says
 * otherwise. All are reduced under IrFunc.generics (ty.h). A metatype value always has a representation.
 *
 * Stages: lowering makes RAW functions: `mark_uninit` and `assign` say that somebody must still find out whether
 * memory is set, `assign_or_init` which of two functions is meant. ir_init.c does that and reports nothing: a file
 * that uses a variable too early is refused. Then the function is CANONICAL and may be emitted.
 *
 * There is no optimizer. -O input gives the same correct code.
 */
#ifndef RAPIDC_ONE_IR_H
#define RAPIDC_ONE_IR_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IrModule IrModule;
typedef struct IrFunc IrFunc;
typedef struct IrBlock IrBlock;
typedef struct IrInst IrInst;
typedef struct IrValue IrValue;
typedef struct IrGlobal IrGlobal;
typedef struct IrSig IrSig;
struct AbiForeign;         /* one_abi.h */
struct AbiBox;

/* ---- Lowered signatures ---- */

typedef enum IrConv {
    /* parameters */
    IR_IN_OWNED = 0,       /* object, consumed by the callee        @owned */
    IR_IN_GUARANTEED,      /* object, kept alive by the caller      @guaranteed */
    IR_IN_TRIVIAL,         /* object without ownership              (nothing) */
    IR_INDIRECT_IN,        /* address, callee takes the value       @in */
    IR_INDIRECT_IN_GUARANTEED, /*                                   @in_guaranteed */
    IR_INDIRECT_INOUT,     /*                                       @inout */
    IR_INDIRECT_ALIASABLE, /* captured variable of a closure that does not escape   @inout_aliasable */
    IR_PACK_GUARANTEED, IR_PACK_OWNED, IR_PACK_INOUT,
    /* results and errors */
    IR_OUT_OWNED,          /* @owned */
    IR_OUT_TRIVIAL,
    IR_OUT_UNOWNED,        /* C and Objective-C: the caller must copy     @unowned */
    IR_OUT_AUTORELEASED,   /* Objective-C                                 @autoreleased */
    IR_OUT_INNER_POINTER,  /* @unowned_inner_pointer */
    IR_OUT_GUARANTEED,     /* @guaranteed */
    IR_OUT_GUARANTEED_ADDRESS, /* @guaranteed_address */
    IR_OUT_INOUT,          /* @inout direct return */
    IR_INDIRECT_OUT,       /* @out: an address parameter, before all others */
    IR_PACK_OUT,
} IrConv;

typedef enum IrRep {
    IR_REP_THICK = 0,      /* function + context */
    IR_REP_THIN,
    IR_REP_METHOD,         /* self comes last, in the self register if its form allows */
    IR_REP_WITNESS,        /* a witness: Self's metadata and witness table are passed too */
    IR_REP_CLOSURE,        /* the body of a closure: captures come last */
    IR_REP_OBJC_METHOD,
    IR_REP_C,
    IR_REP_BLOCK,
    IR_REP_KEYPATH_GETTER, IR_REP_KEYPATH_SETTER, IR_REP_KEYPATH_EQUALS, IR_REP_KEYPATH_HASH,
} IrRep;

typedef enum IrCoro { IR_CORO_NONE = 0, IR_CORO_YIELD_ONCE, IR_CORO_YIELD_ONCE_2 } IrCoro;

typedef struct IrSlotTy {
    const Ty *ty;          /* lowered: function types inside are TY_LFUNC */
    IrConv conv;
    bool isolated;         /* parameter that carries the isolation; its actor is the start executor */
    bool sending;
} IrSlotTy;

/* Order of the arguments of a call and of the parameters of an entry block, the same everywhere:
 *   1. an address for each IR_INDIRECT_OUT and IR_PACK_OUT result, in order;
 *   2. an address for the error, if ir_sig_error_addr says so;
 *   3. the parameters: the caller's isolation first if caller_iso is set, self or captures last.
 * Everything else that travels in registers (generic arguments, contexts, selectors) is made by the emitter from the
 * instruction and is no argument here; one_abi.h says which argument of a call record is which of these.
 * An error is `any Error`, an owned object, or it is typed. A typed error whose convention is IR_INDIRECT_OUT is written
 * to that address: `throw` has no operand, the error successor of try_apply has no parameter, and the caller owns what
 * is there. That is so for every error type that is a parameter: `map<T, E>(_: (Element) throws(E) -> T) throws(E)`.
 * With E = Never nothing changes: the slot stays, the address is passed, and the error block is unreachable (or a plain
 * apply with IR_F_NOTHROW is used, with the same operands). So ir_sig_subst never drops an error. */
struct IrSig {
    IrRep rep;
    IrCoro coro;
    bool async, sendable, noescape, pseudogeneric;
    bool erased_iso;             /* @isolated(any): the closure carries an Optional<any Actor>, see partial_apply */
    bool caller_iso;             /* nonisolated(nonsending): params[0] is the actor of the caller. An ordinary parameter,
                                  * `isolated`, that no source code wrote: every call passes it as an operand */
    const Dcl *witness_proto;    /* IR_REP_WITNESS: the protocol. Self is the (instance) type of the last parameter */
    const struct AbiForeign *foreign;  /* IR_REP_C, OBJC_METHOD, BLOCK: signedness, C records, the variadic boundary.
                                  * NULL: nothing to add. Compared by content when signatures are interned */
    const GenSig *generics;      /* parameters bound by a call; NULL if none */
    const IrSlotTy *params; uint32_t param_count;     /* in ABI order; self or captures last */
    const IrSlotTy *results; uint32_t result_count;
    const IrSlotTy *yields; uint32_t yield_count;
    const IrSlotTy *error;       /* NULL: does not throw */
    uint32_t id;
};
/* A signature does not know the formal function type it came from: `() -> Void` and `@MainActor () -> Void` are one
 * IrSig. Where the runtime needs the formal type, the instruction has it (init_existential_addr).
 * Every member but `id` takes part in interning, substitution, comparison by the verifier and the text form. */
/* The parameter that is self; UINT32_MAX: none. It is the last one of the representations that have a self. The body of a
 * block is a C function whose parameter 0 is the block storage: that one is the block itself and is passed once. */
static inline uint32_t ir_sig_self(const IrSig *sig) {
    bool has = sig->rep == IR_REP_METHOD || sig->rep == IR_REP_WITNESS || sig->rep == IR_REP_OBJC_METHOD;
    return has && sig->param_count ? sig->param_count - 1u : UINT32_MAX;
}

/* Interned like types, in the module's arena: same signature, same pointer. */
const IrSig *ir_sig(OneCx *cx, const IrSig *sig);
/* Of a call: generic parameters replaced, `generics` NULL. `in`: the signature of the calling function (ty.h). */
const IrSig *ir_sig_subst(OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in);
/* Use the same abstraction pattern as a substituted argument for lowered
 * values in a body. Formal metatypes and conformances stay in source form. */
const Ty *ir_subst_lowered(OneCx *cx, const Ty *ty, const Substs *subs, const GenSig *in);
static inline bool ir_conv_is_addr(IrConv c) {
    return (c >= IR_INDIRECT_IN && c <= IR_PACK_INOUT) || c == IR_INDIRECT_OUT || c == IR_PACK_OUT;
}
static inline bool ir_conv_is_direct_addr(IrConv c) {
    return c == IR_OUT_GUARANTEED_ADDRESS || c == IR_OUT_INOUT;
}
/* Number of results that are parameters of the entry block, in front of the others. */
uint32_t ir_sig_indirect_results(const IrSig *sig);
/* The error is written to an address that the caller passes, right behind those of the results. */
static inline bool ir_sig_error_addr(const IrSig *sig) { return sig->error && ir_conv_is_addr(sig->error->conv); }
/* Position of parameter 0 among the arguments. */
static inline uint32_t ir_sig_first_param(const IrSig *sig) {
    return ir_sig_indirect_results(sig) + (ir_sig_error_addr(sig) ? 1u : 0u);
}

/* ---- Values ---- */

typedef enum IrOwn { IR_NONE = 0, IR_OWNED, IR_GUARANTEED, IR_UNOWNED } IrOwn;

struct IrValue {
    const Ty *ty;                /* lowered */
    bool is_addr;
    IrOwn own;
    IrInst *def;                 /* NULL: parameter of `block` */
    IrBlock *block;
    uint32_t index;              /* among the results of def, or the parameters of block */
    uint32_t id;                 /* dense in the function: index for side tables */
    uint32_t uses;               /* number of operands that are this value; kept by builder and editing functions */
    const Dcl *var;              /* variable it stands for, for debug info; may be NULL */
};

/* ---- Instructions ---- */

typedef enum IrOp {
    IR_OP_NONE = 0,
#define IR_OP(ID, name, operands, results, attributes, flags) IR_##ID##_OP,
#include "ir_ops.def"
    IR_OP_COUNT
} IrOp;

enum {                           /* the words of the last column of ir_ops.def */
    IR_OPF_0 = 0, IR_OPF_TERM = 1, IR_OPF_RAW = 2, IR_OPF_LATE = 4, IR_OPF_SUSPEND = 8, IR_OPF_CALL = 16,
    IR_OPF_YIELD = 32,
    IR_OPF_TERM_CALL = IR_OPF_TERM | IR_OPF_CALL,
    IR_OPF_TERM_SUSPEND = IR_OPF_TERM | IR_OPF_SUSPEND,
    IR_OPF_TERM_YIELD = IR_OPF_TERM | IR_OPF_YIELD,
};
typedef struct IrOpInfo {
    const char *name, *operands, *results, *attributes;
    uint32_t flags;              /* IR_OPF_*, tested as bits */
} IrOpInfo;
extern const IrOpInfo ir_op_info[IR_OP_COUNT];

enum {                           /* IrInst.at.flags */
    IR_F_TAKE       = 1u << 0,
    IR_F_COPY       = 1u << 1,
    IR_F_INIT       = 1u << 2,
    IR_F_ASSIGN     = 1u << 3,
    IR_F_TRIVIAL    = 1u << 4,
    IR_F_OBJC       = 1u << 5,
    IR_F_DYNAMIC    = 1u << 6,   /* begin_access: checked at run time */
    IR_F_ON_STACK   = 1u << 7,
    IR_F_NOTHROW    = 1u << 8,   /* the callee can throw by type, but will not */
    IR_F_AWAIT      = 1u << 9,   /* call of an async function */
    IR_F_ALLOCATING = 1u << 10,
    IR_F_MUTABLE    = 1u << 11,
    IR_F_EXACT      = 1u << 12,
    IR_F_THROWS     = 1u << 13,
    IR_F_NOESCAPE   = 1u << 14,
    IR_F_IMPLICIT   = 1u << 15,  /* no line of its own in debug info */
    IR_F_ISOLATED_ANY = 1u << 16, /* partial_apply: operand 1 is the isolation */
};
/* at.number of a cond_br: which way it goes is known before the program runs. Both ways stay, but what stands behind the
 * other one is no part of the program: it needs no return, and the stock compiler warns that it is never executed.
 * In the text: `cond_br [always] %1, bb1, bb2`. */
enum { IR_OPEN = 0, IR_ALWAYS, IR_NEVER };
typedef enum IrAccess { IR_ACCESS_INIT = 0, IR_ACCESS_READ, IR_ACCESS_MODIFY, IR_ACCESS_DEINIT } IrAccess;
typedef enum IrStrKind { IR_STR_UTF8 = 0, IR_STR_C, IR_STR_OBJC_SELECTOR, IR_STR_LOG, IR_STR_BYTES } IrStrKind;
typedef enum IrCastTake { IR_CAST_TAKE_ALWAYS = 0, IR_CAST_TAKE_ON_SUCCESS, IR_CAST_COPY } IrCastTake;
typedef enum IrUninit {
    IR_UNINIT_VAR = 0, IR_UNINIT_ROOT_SELF, IR_UNINIT_DERIVED_SELF, IR_UNINIT_DELEGATING_SELF, IR_UNINIT_OUT
} IrUninit;
/* What mark_unresolved_non_copyable_value allows: SIL's [no_consume_or_assign], [consumable_and_assignable],
 * [assignable_but_not_consumable]; INIT: only the first assignment. */
typedef enum IrMoveCheck { IR_MOVE_NONE = 0, IR_MOVE_ALL, IR_MOVE_ASSIGN, IR_MOVE_INIT } IrMoveCheck;

/* The parameters of a successor are first those that the terminator itself provides (a payload, a result, an error: table
 * "Successors" in ir_ops.def), then its edge operands. These stand behind the terminator's own operands, one successor
 * after the other: succs[0].first is the number of own operands, succs[i + 1].first = succs[i].first + succs[i].count.
 * A value that goes along two edges is an operand twice, and an owned one is then consumed once on each path. */
typedef struct IrSucc {
    IrBlock *block;
    uint32_t first, count;
} IrSucc;

typedef struct IrCase {
    const Dcl *decl;             /* enum case; NULL for a number or the default */
    uint64_t number;
    bool is_default;
} IrCase;                        /* case i goes to successor i, or picks operand i + 1 of select_enum */

typedef struct IrAttrs {         /* which ones are used: ir_ops.def; the others are zero */
    const Ty *ty, *ty2;
    const Dcl *decl;
    const Substs *subs;
    const Conf *const *confs; uint32_t conf_count;
    IrFunc *func, *func2;
    IrGlobal *global;
    const IrSig *sig;
    StrView text;
    uint64_t number;
    uint32_t index;
    uint32_t flags;              /* IR_F_* */
    const IrCase *cases; uint32_t case_count;
    IrSucc *succs; uint32_t succ_count;
} IrAttrs;

/* What a debugger can see at an instruction: the variables of its scope and of those around it. Nothing else reads it, so
 * the code cannot depend on it. */
typedef struct IrScope {
    struct IrScope *parent;      /* NULL: the outermost one */
    const Dcl *var;
    IrValue *value;              /* the variable, or its address. A pass that takes it away leaves no place to look at */
    uint32_t id;                 /* index in IrFunc.scopes, larger than that of the parent */
    bool is_param;               /* a parameter or a capture: visible in the whole function */
    bool is_made_here;           /* `self` of an init that makes its own: visible in the whole function, but not passed */
} IrScope;

struct IrInst {
    IrOp op;
    SrcLoc loc;
    const IrScope *scope;        /* NULL: no variables */
    IrBlock *block;
    IrInst *prev, *next;
    IrValue **operands; uint32_t operand_count;
    IrValue *const *results; uint32_t result_count;
    IrAttrs at;
};
/* Whether it can run code that we do not see: the flags of the op, for `builtin` its row in builtins.def. The word 0 in
 * the table does not prove the opposite: copies, destroys, allocations, casts, metatypes, dynamic accesses and whatever
 * asks for metadata or a witness may end in a call, depending on types. ir_may_call says false only for ops that never
 * do, and for the others only if their types and flags settle it; when in doubt true. */
bool ir_may_call(const IrInst *i);
/* The task may be suspended in it: SUSPEND, or a call with IR_F_AWAIT. Only async functions have such instructions. */
bool ir_may_suspend(const IrInst *i);
/* Control goes back to the caller of a coroutine and returns: `yield`. Only functions with sig->coro have it. It is not a
 * suspension of the task, but no register and no stack address of the coroutine survives it either. */
bool ir_may_yield(const IrInst *i);
/* Number of operands that are the instruction's own, without those of its edges. */
static inline uint32_t ir_own_operands(const IrInst *i) {
    return i->at.succ_count ? i->at.succs[0].first : i->operand_count;
}

/* ---- builtins.def ---- */
typedef enum IrBuiltin {
    IR_BI_NONE = 0,
#define ONE_BUILTIN(ID, name, operands, results, who, flags) IR_BI_##ID,
#include "builtins.def"
#undef ONE_BUILTIN
    IR_BI_COUNT
} IrBuiltin;
enum { IR_BI_LOWER = 0, IR_BI_EMIT };
enum { IR_BIF_0 = 0, IR_BIF_CALL = 1, IR_BIF_NORETURN = 2 };
typedef struct IrBuiltinInfo {
    const char *name, *operands, *results;
    uint8_t who, flags;
} IrBuiltinInfo;
extern const IrBuiltinInfo ir_builtins[IR_BI_COUNT];
IrBuiltin ir_find_builtin(StrView name);                    /* NONE: no row */

struct IrBlock {
    uint32_t id;                 /* dense; the entry block is the first one */
    IrFunc *func;
    ONE_VEC(IrValue *) params;
    IrInst *first, *last;
    ONE_VEC(IrBlock *) preds;    /* filled by ir_preds */
};

/* ---- Functions, globals, module ---- */

typedef enum IrLinkage {
    IR_PUBLIC = 0,               /* exported */
    IR_PUBLIC_NON_ABI,           /* linkonce_odr hidden, also in clients: always-emit-into-client bodies */
    IR_HIDDEN,                   /* seen by the other files of the module */
    IR_SHARED,                   /* linkonce_odr hidden: made wherever it is needed */
    IR_PRIVATE,
    IR_EXTERNAL,                 /* a declaration only; the definition is elsewhere */
    IR_EXTERNAL_WEAK,            /* the same; null on older systems */
} IrLinkage;

typedef enum IrStage { IR_RAW = 0, IR_CANONICAL } IrStage;
enum { IR_ENTRY_NONE = 0, IR_ENTRY_SCRIPT = 1, IR_ENTRY_MAIN = 2 };

/* A piece of the source text. */
typedef struct IrSpan { SrcLoc first, last; } IrSpan;
static inline bool ir_span_has(const IrSpan *s, SrcLoc at) {
    return (at.line > s->first.line || (at.line == s->first.line && at.col >= s->first.col)) &&
           (at.line < s->last.line || (at.line == s->last.line && at.col <= s->last.col));
}

struct IrFunc {
    const char *symbol;          /* mangled, without the leading underscore of the object format */
    IrLinkage linkage;
    const IrSig *sig;
    const GenSig *generics;      /* parameters that types in the body refer to; may differ from sig for closures */
    const Dcl *decl;             /* NULL: none */
    const IrValue *self_from;    /* of a closure that knows dynamic Self: the parameter that holds the object or its type */
    uint8_t entry;               /* TlEntry: which function of `decl` it is, once it is defined. For debug info */
    uint8_t program_entry;       /* IR_ENTRY_*: emitted in __TEXT,__swift5_entry */
    uint32_t file;               /* whose places loc, end and those of the instructions are: file of the module.
                                  * ONE_NO_FILE: none, the text is that of a library */
    SrcLoc loc, end;
    IrStage stage;
    bool is_declaration;         /* no blocks */
    bool is_thunk, is_transparent, is_dynamic_replaceable;
    bool is_autoclosure;         /* what an init has set may be read in it before the rest is, see ir_init.c */
    bool refused;                /* its lowering failed; the file will not be written */
    uint8_t inlinable_ext;       /* 0 = normal, 1 = materialized IR_EXTERNAL, 2 = materialized IR_EXTERNAL_WEAK */
    bool template_helper;        /* a local definition needed only if a template was used */
    bool file_bound;             /* body needs file-local metadata or witnesses */
    ONE_VEC(IrBlock *) blocks;
    uint32_t value_count, block_count, opened_count;
    IrModule *module;
    uint32_t id;
    const IrFunc *spec_origin;   /* non-NULL only for a private specialization */
    uint8_t const_variants;
    bool is_const_spec;
    const IrFunc *opt_cycle;     /* representative of a recursive component, if any */
    ONE_VEC(IrScope *) scopes;   /* in the order in which they were opened: a parent is in front of its children */
    const struct AbiBox *context;    /* NULL, or: the key arguments of `generics` are not passed. They are words of the
                                      * closure context, the last parameter, at context->generics_offset */
    struct IrRace *race;         /* ir_region.h; NULL: made by the compiler, nobody wrote its body */
    struct IrTouches *touches;   /* ir_access.c: what it does with variables that it gets by address; NULL: not asked yet */
    ONE_VEC(IrSpan) defers;      /* the `defer` statements of the body: what is written in them stands where they are left */
};
#define IR_FUNC_CONTEXT 1            /* `context` is there; goes away when nobody asks any more */

/* A place in the bytes of a global that holds the address of a function. */
typedef struct IrGlobalRef { uint32_t at; IrFunc *func; } IrGlobalRef;

struct IrGlobal {
    const char *symbol;
    uint32_t file;               /* owning partition unless per_object */
    IrLinkage linkage;
    const Ty *ty;
    const Dcl *decl;
    IrFunc *addressor;           /* NULL: plain storage */
    IrFunc *init_once;           /* runs once and fills this and possibly other globals */
    const char *token;           /* symbol of the once-token */
    bool is_declaration, is_let;
    bool is_static;              /* `bytes` is the whole value: no code at run time */
    bool is_partition_local;     /* private optimizer storage with no observable identity */
    bool is_tls;                 /* thread-local variable: accessed through its TLV descriptor thunk */
    bool per_object;             /* private data with no shared identity, emitted wherever referenced */
    const uint8_t *bytes; uint32_t byte_count;
    const IrGlobalRef *refs; uint32_t ref_count;     /* in the order of their places */
    StrView section;             /* @section: `segment,name`; empty: wherever values of its kind go */
    bool is_used;                /* @used: the linker keeps it, though nothing refers to it */
    uint32_t id;
};

typedef struct IrKeyPathPart {
    enum { IR_KP_STORED = 0, IR_KP_GETTABLE, IR_KP_SETTABLE, IR_KP_CHAIN, IR_KP_FORCE, IR_KP_WRAP, IR_KP_TUPLE } kind;
    const Dcl *decl;             /* property or subscript */
    const Substs *subs;
    const Ty *ty;                /* after this part */
    uint32_t index;
    IrFunc *getter, *setter, *equals, *hash;
    const Ty *const *arg_types; uint32_t arg_count;   /* captured subscript arguments: operands of `keypath` */
    const Conf *const *hashable;
} IrKeyPathPart;
typedef struct IrKeyPath {
    const GenSig *generics;
    const Ty *root, *value;
    const IrKeyPathPart *parts; uint32_t part_count;
} IrKeyPath;
/* The identity of a key path: all of it but the functions, so that they can be asked for before they are known. Text
 * form and typed tree give the same one. */
bool ir_keypath_same(const IrKeyPath *a, const IrKeyPath *b);
uint64_t ir_keypath_hash(const IrKeyPath *kp);

struct IrModule {
    OneCx *cx;
    ONE_VEC(IrFunc *) funcs;
    uint32_t next_func;          /* first slot that may contain a new body */
    ONE_VEC(IrGlobal *) globals;
    ONE_VEC(const IrKeyPath *) keypaths;
    struct IrNames *names;       /* symbol -> function or global */
    struct IrSpecCache *specializations;
    struct IrArrayAccess *array_accesses; /* simple collection witnesses before storage lowering */
    IrModule *template_owner;    /* non-NULL during isolated template lowering */
    struct IrTemplateLoader *templates;
    bool specs_closed;           /* worklist exhausted its expansion budget */
    bool opt_high_level;
};

IrModule *ir_module_new(OneCx *cx);
/* During partition emission the writers share an immutable body graph. Only
 * symbol headers are rebound, scoped to one object in the current worker. */
typedef struct IrPartition {
    IrModule *whole;
    IrFunc *funcs;
    IrGlobal *globals;
} IrPartition;
IrModule *ir_partition_begin(OneCx *cx, IrModule *whole, const bool *local, const bool *storage, IrPartition *save);
void ir_partition_end(IrPartition *save);
/* The function with that symbol, made as a declaration if there is none. A second signature for the same symbol is a
 * bug and refused: NULL. */
IrFunc *ir_func(IrModule *m, const char *symbol, IrLinkage linkage, const IrSig *sig, const Dcl *decl);
IrFunc *ir_find_func(IrModule *m, const char *symbol);
IrGlobal *ir_find_global(IrModule *m, const char *symbol);
IrGlobal *ir_global(IrModule *m, const char *symbol, IrLinkage linkage, const Ty *ty, const Dcl *decl);
IrGlobal *ir_cache_word(IrModule *m, const char *symbol);
uint32_t ir_add_keypath(IrModule *m, const IrKeyPath *kp);

/* ---- Builder ----
 * Puts instructions at the end of `block`. The shortcuts compute result types and ownership from the operands and the
 * table; they are the only way to make instructions, so that a wrong operand is found where it is made. In a shadow
 * or test run a wrong one is refused with ONE_WHY_BUG and an `undef` comes back, so that lowering goes on. */

typedef struct IrB {
    IrModule *m;
    IrFunc *f;
    IrBlock *block;              /* NULL after a terminator: what follows cannot be reached */
    SrcLoc loc;
    bool implicit;
    const IrScope *scope;
} IrB;

IrB ir_builder(IrFunc *f);                                  /* starts the body: entry block and its parameters */
IrBlock *irb_block(IrB *b);                                 /* a new block, not yet placed at */
IrValue *irb_param(IrB *b, IrBlock *block, const Ty *ty, bool is_addr, IrOwn own);
void irb_at(IrB *b, IrBlock *block);
static inline bool irb_reachable(const IrB *b) { return b->block != NULL; }
uint32_t irb_new_opened(IrB *b);                            /* id for ty_opened and ty_pack_element */

/* The general form. `at` is copied, with its lists; NULL: no attributes. Results follow from the op, the operands and
 * `at`, which is why the attributes have to be complete here and are not changed later. Only for ops with result letter
 * x whose comment says so, `result_types` gives them; else NULL, 0.
 *     irb_inst(b, IR_WITNESS_METHOD_OP, NULL, 0, &(IrAttrs){ .ty = t, .decl = req, .confs = &c, .conf_count = 1,
 *              .sig = s }, NULL, 0)->results[0] */
IrInst *irb_inst(IrB *b, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
                 const Ty *const *result_types, uint32_t result_count);

IrValue *irb_alloc_stack(IrB *b, const Ty *ty, const Dcl *var);
void irb_dealloc_stack(IrB *b, IrValue *addr);
IrValue *irb_alloc_box(IrB *b, const Ty *ty, const Dcl *var);
IrValue *irb_project_box(IrB *b, IrValue *box, const Ty *ty);
IrValue *irb_load(IrB *b, IrValue *addr, uint32_t how);     /* IR_F_TAKE or IR_F_COPY; TRIVIAL chosen by type */
IrValue *irb_load_borrow(IrB *b, IrValue *addr);
void irb_store(IrB *b, IrValue *value, IrValue *addr, uint32_t how);  /* IR_F_INIT or IR_F_ASSIGN */
void irb_assign(IrB *b, IrValue *value, IrValue *addr);
IrValue *irb_mark_uninit(IrB *b, IrValue *v, IrUninit kind, const Dcl *decl);
void irb_copy_addr(IrB *b, IrValue *from, IrValue *to, uint32_t how); /* IR_F_TAKE | IR_F_INIT */
void irb_destroy_addr(IrB *b, IrValue *addr);
IrValue *irb_begin_access(IrB *b, IrValue *addr, IrAccess kind, bool dynamic);
void irb_end_access(IrB *b, IrValue *access);
IrValue *irb_copy(IrB *b, IrValue *v);                      /* v itself if trivial */
void irb_destroy(IrB *b, IrValue *v);                       /* nothing if trivial */
IrValue *irb_borrow(IrB *b, IrValue *v);
void irb_end_borrow(IrB *b, IrValue *v);
IrValue *irb_int(IrB *b, const Ty *builtin, int64_t value);
IrValue *irb_float(IrB *b, const Ty *builtin, uint64_t bits);
IrValue *irb_string(IrB *b, StrView bytes, IrStrKind kind);
IrValue *irb_func_ref(IrB *b, IrFunc *f);
IrValue *irb_global_addr(IrB *b, IrGlobal *g, bool may_need_init);
IrValue *irb_metatype(IrB *b, const Ty *metatype);          /* with its representation; never one without */
IrValue *irb_index_addr(IrB *b, IrValue *base, IrValue *n);
IrValue *irb_struct(IrB *b, const Ty *ty, IrValue *const *fields, uint32_t count);
IrValue *irb_field(IrB *b, IrValue *base, const Dcl *field);         /* struct or class, object or address */
IrValue *irb_tuple(IrB *b, const Ty *ty, IrValue *const *elems, uint32_t count);
IrValue *irb_elem(IrB *b, IrValue *base, uint32_t index);            /* object or address */
IrValue *const *irb_destructure(IrB *b, IrValue *v, uint32_t *count);
IrValue *irb_enum(IrB *b, const Ty *ty, const Dcl *the_case, IrValue *payload);
/* The direct result; NULL without one. With several: use irb_inst. */
IrValue *irb_apply(IrB *b, IrValue *callee, const Substs *subs, IrValue *const *args, uint32_t arg_count,
                   uint32_t flags);
void irb_try_apply(IrB *b, IrValue *callee, const Substs *subs, IrValue *const *args, uint32_t arg_count,
                   uint32_t flags, IrBlock *normal, IrBlock *error);
/* Optional<any Actor>, what a closure with erased_iso carries. NULL: the library has no actors. */
const Ty *ir_isolation_type(OneCx *cx);
/* `isolation`: for a `result` with erased_iso, else NULL. What happens to the captures: ir_ops.def. */
IrValue *irb_partial_apply(IrB *b, IrValue *callee, const Substs *subs, IrValue *isolation, IrValue *const *captures,
                           uint32_t count, const IrSig *result, bool on_stack);
IrValue *irb_builtin(IrB *b, const char *name, const Substs *subs, const Ty *result, IrValue *const *args,
                     uint32_t arg_count);
IrValue *irb_cast(IrB *b, IrOp op, IrValue *v, const Ty *to);        /* any op with attributes "T" and one operand */
void irb_cond_fail(IrB *b, IrValue *flag, const char *message);
void irb_br(IrB *b, IrBlock *to, IrValue *const *args, uint32_t count);
void irb_cond_br(IrB *b, IrValue *cond, IrBlock *yes, IrBlock *no);    /* with edge operands: irb_inst */
void irb_switch_enum(IrB *b, IrValue *v, const IrCase *cases, IrBlock *const *blocks, uint32_t count);
void irb_return(IrB *b, IrValue *v);                        /* v NULL: no direct result */
void irb_return_all(IrB *b, IrValue *const *values, uint32_t count);  /* one per direct result, in their order */
void irb_throw(IrB *b, IrValue *error);                     /* NULL: it is in the memory of ir_sig_error_addr */
void irb_unreachable(IrB *b);

/* ---- Lists (ir_list.c) ---- */
/* The one stored property of the type `Self?`, with the type arguments of the class itself and neither weak nor unowned.
 * NULL if there is none, or if there are several: such objects make no list. */
const Dcl *ir_list_link(OneCx *cx, const DclList *fields, const Ty *self, const GenSig *sig);
/* Destroys what `link` holds, after all other fields of `self`, without a call for each object. False: Optional is not known. */
bool irb_destroy_list(IrB *b, const Dcl *link, IrValue *self);

/* ---- Changing finished functions (passes only) ---- */
IrInst *ir_insert_before(IrInst *place, IrOp op, IrValue *const *operands, uint32_t operand_count,
                         const IrAttrs *at, const Ty *const *result_types, uint32_t result_count);
void ir_remove(IrInst *inst);                               /* its results must have no users: IrValue.uses is 0 */
/* by[v->id] takes the place of v, NULL: v stays. One walk over the function, so a pass collects all its replacements and
 * calls this once. There is no function for a single value. */
void ir_replace_uses(IrFunc *f, IrValue *const *by);
void ir_preds(IrFunc *f);
/* Blocks so that each comes after those that dominate it; unreachable ones left out. */
IrBlock *const *ir_order(IrFunc *f, Arena *arena, uint32_t *count);
typedef struct IrDom IrDom;                                 /* valid until a block or branch changes */
IrDom *ir_dom(IrFunc *f, Arena *arena);                     /* linear; needs ir_preds */
bool ir_dominates(const IrDom *d, const IrBlock *a, const IrBlock *b);  /* constant time */

/* ---- Passes and checks ---- */
bool ir_verify_func(IrModule *m, IrFunc *f);                /* refuses with ONE_WHY_BUG and says what and where */
bool ir_verify(IrModule *m);
/* RAW to CANONICAL (ir_init.c). It also inserts what depends on the point where self is complete: in an async init of an
 * actor that is isolated to self, the code before that point runs on the caller's executor and the rest on the actor, so
 * `hop_to_executor self` goes right behind that point on every path. Until it does, such an init is refused with
 * ONE_CAP_ACTORS. */
bool ir_init_pass(IrModule *m, IrFunc *f);
/* Raw functions only: overlapping accesses that can be proven (ir_access.c). Changes nothing; refuses with ONE_WHY_SOURCE. */
bool ir_access_pass(IrModule *m, IrFunc *f);     /* ir_access.c: two accesses that overlap, one of which changes something */
bool ir_escape_pass(IrModule *m, IrFunc *f);     /* ir_escape.c: a closure that can escape keeps what belongs to the caller */

/* ---- Text ----
 * SIL's syntax as the stock compiler prints it, cut down to what is needed to rebuild the module:
 *
 *   decls { class C { var n: Int }  func f(_ x: Int) -> Int }
 *   sil hidden [ossa] @$s1M1fyS2iF : $@convention(thin) (Swift.Int) -> Swift.Int {
 *   bb0(%0 : $Swift.Int):
 *     return %0
 *   }
 *
 * Differences: type names are full; `decls` holds Swift declarations as in the typed-tree text; attributes that have
 * no place in SIL are written `[name=value]`. tools/sil_to_ir turns stock output into this form. Lowered function
 * types are written as SIL writes them: `$@callee_guaranteed (@guaranteed Swift.String) -> @out $0_0`.
 *
 * The form in full, with SIL's words where SIL has any:
 *
 *   sil_stage raw | canonical
 *   decls { imports and declarations of the module, unqualified, as in source, without bodies }
 *   opaque @"M.shape()" { "M.Circle" }                          as in tt.h
 *   sil_global [private|hidden|shared] [let] [addressor=@s] [once=@s] [token=@s] @sym : $T
 *   sil [non_abi|hidden|shared|private] [transparent] [thunk] [dynamically_replacable] [weak_imported] [ossa] @sym : $<sig>
 *   sil .. @sym : $<sig> {
 *   bb0(%0 : @owned $T, %1 : @guaranteed $T, %2 : $T, %3 : $*T, %4 : @unowned $T):
 *     %5 = load [copy] %3
 *   }
 *
 * - Without a linkage word: IR_PUBLIC with a body, IR_EXTERNAL without one. `//` comments up to the end of the line.
 * - Values are numbered in text order: parameters of a block, then results. A type starts with `$`, so a parameter type is
 *   `$$0_0`. Slots keep `@sil_isolated`, `@sil_sending` and, for caller_iso, `@sil_implicit_leading_param`. A witness has
 *   `@convention(witness_method: M.P)`.
 * - The type of an operand is never written; all else of SIL's line is, with full names: `store %1 to [init] %2`,
 *   `struct $M.A (%1, %2)`, `enum $T, #Swift.Optional.some!enumelt, %1`, `apply %1<Swift.Int>(%2) : $<sig as declared>`,
 *   `try_apply %1(%2) : $<sig>, normal bb1, error bb2`, `cond_br %1, bb1, bb2(%3)`,
 *   `switch_enum %1, case #M.E.a!enumelt: bb1, default bb2`, `checked_cast_br [exact] M.A in %1 to M.B, bb1, bb2`,
 *   `class_method %1, #M.C.f!getter : <formal type>, $<sig>`, `witness_method $T, #M.P.f : <formal type> : $<sig>`,
 *   `begin_access [modify] [dynamic] %1`, `open_existential_addr immutable_access %1 to $*T`.
 * - Members: `#`, the full path of the type, `.`, the base name, SIL's suffix (`!getter`, `!allocator`, `!enumelt`, ..). SIL
 *   leaves labels out, so the reader finds an overload by the formal type behind `:`. If two are left it refuses. Operators
 *   stand in quotes, `#Swift.Equatable."=="`.
 * - Unlike SIL: `alloc_box $T`, `project_box %1, $T`, `dealloc_box %1, $T`, `load_ref [take] %1`, `store_ref %1 to [init] %2`,
 *   `mark_uninit [var|rootself|derivedself|delegatingself|out] %1`, `thin_to_thick %1 to $<sig>`, `take_enum_data_addr`,
 *   `throw` without operand for throw_addr, `switch_value %1, case 0: bb1, default bb2`,
 *   `open_pack_element %1 of $each $0_0, id 3`, `unconditional_checked_cast M.A in %1 to M.B`.
 * - alloc_stack, alloc_box and debug_value may end in `, let|var, name "x"`; a reader without a declaration for it goes on.
 * - Several direct results are values of their own, not a tuple: `(%1, %2) = apply ..`, `return %1, %2`; the normal block of
 *   a try_apply has a parameter for each. Without any: `apply ..`, `return`.
 * - IR_F_AWAIT is not written: the reader sets it for a callee whose signature is `@async`. */
void ir_print_sig(OneText *out, const IrSig *sig);
void ir_print_func(OneText *out, const IrFunc *f);
void ir_print(OneText *out, const IrModule *m);
IrModule *ir_parse(OneCx *cx, const char *text, const char **why);   /* NULL: *why is "line:col: reason" */
const IrSig *ir_parse_sig(OneCx *cx, const char **text, const char **why);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_H */
