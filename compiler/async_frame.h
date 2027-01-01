#ifndef RAPIDC_ASYNC_FRAME_H
#define RAPIDC_ASYNC_FRAME_H

#include "codegen_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Building blocks for arm64 Swift async functions of any shape.
 *
 * An async function is split at every suspension into funclets that tail call
 * each other. Everything that must survive a suspension lives in slots of the
 * function's own async context. Between operations of this interface:
 *   - x22 holds the function's own async context,
 *   - x29 is a tagged async frame record and sp is 16-byte aligned,
 *   - x0-x17 and d0-d7, d16-d31 are free, x18 is reserved,
 *   - x20 and x21 are free, and synchronous throwing calls use x21 (async code must
 *     hand x21 back unchanged, so every funclet saves and restores it),
 *   - x19 and x23-x28 must not be changed, because the scheduler expects them back,
 *     unless AfOptions.saved_registers lets every funclet save and restore them.
 * No register other than x22 is live at the start of a block.
 *
 * Every function reports failure through the MeBuilder (me_fail), which makes the
 * object unwritable. Callers can emit a whole body and check me_ok once. Tables
 * grow, and anything that cannot be represented is refused, never truncated. After
 * a failure all functions do nothing, and a NULL AfFunc is accepted everywhere.
 *
 * Nothing here retains, releases or destroys a value. It moves bytes and leaves
 * ownership to the caller.
 */

/* A memory operand. base is a register number, 31 is sp. Async code normally
 * uses context slots (base 22). Synchronous code may use sp or x19-x28. */
typedef struct {
    uint8_t base;
    uint32_t off;
} AfMem;

/* Where runtime metadata or a witness table comes from. */
typedef enum {
    AF_META_SYMBOL,   /* the symbol's address, loaded through the GOT. _$sytN, _$sypN and
                       * alike work as they are, af_meta adds their offset */
    AF_META_ACCESSOR, /* call the accessor with x0 = 0, the result is in x0 */
    AF_META_MEM       /* already stored at mem */
} AfMetaKind;

typedef struct {
    AfMetaKind kind;
    const char *symbol;
    AfMem mem;
} AfMeta;

/* A Swift type as the async emitters see it. abi is NULL when the layout is only
 * known at run time. Such values are always indirect and use the witnesses in
 * their metadata. Owned strings are borrowed for the duration of a call. */
typedef struct {
    const CgAbiType *abi;
    AfMeta meta;
} AfType;

typedef struct AfFunc AfFunc;

typedef struct {
    CgModule *mod;
    int text;
    char **entries, **returns, **continuations; /* names owned by the builder */
    int nentries, nreturns, ncontinuations;
    size_t cap_entries, cap_returns, cap_continuations;
    unsigned unique;    /* for private symbol names */
    AfFunc *open;       /* only one function can be under construction */
    bool poison;        /* tests: overwrite free registers and scratch after every
                         * suspension and at every block */
} AfModule;

void af_module_init(AfModule *m, CgModule *mod);
/* Write the funclet tables once, after the last async function. */
void af_module_finish(AfModule *m);
void af_module_free(AfModule *m);

typedef enum { AF_LOCAL, AF_PRIVATE_EXTERN, AF_PUBLIC, AF_WEAK_PRIVATE_EXTERN } AfLinkage;

typedef struct {
    const char *symbol;     /* entry symbol; the descriptor is symbol + "Tu" */
    AfLinkage linkage;
    bool throws;            /* the caller reads an error or zero in x20 */
    uint32_t stack_bytes;   /* native scratch at sp, valid only within one funclet,
                             * at most 256 KB */
    uint32_t incoming_bytes; /* stack arguments passed to this function */
    bool saved_registers;   /* x19 and x23-x28 are free too, but do not survive a suspension or a block */
} AfOptions;

typedef int AfBlock;
typedef int AfResume;

/* Start a function. Its arguments are still in their incoming registers. Finish it
 * before starting another one, and emit nothing else into the text section. */
AfFunc *af_begin(AfModule *m, const AfOptions *options);
/* Fails if the object already defines symbol. For everything that defines names itself. */
bool af_free_symbol(MeBuilder *m, const char *symbol);
/* Finish and free it. Fails on unplaced blocks, an open call or a last path that does
 * not end in a return, throw, jump or af_unreachable. */
bool af_end(AfFunc *f);
/* Give up and free it, without an error. The object has half a function and must not be written. */
void af_abandon(AfFunc *f);

MeBuilder *af_builder(AfFunc *f);
int af_text(const AfFunc *f);

/* A context slot, uninitialized. It stays valid until af_end, in every funclet.
 * Alignment above 16 is refused. */
AfMem af_slot(AfFunc *f, uint32_t size, uint32_t align);

/* Moves between registers and memory of 1, 2, 4 or 8 bytes. Loads zero-extend.
 * Any offset is allowed; large ones use x16. They also work in synchronous code. */
void af_load(MeBuilder *m, int text, int reg, AfMem from, uint32_t size);
void af_store(MeBuilder *m, int text, int reg, AfMem to, uint32_t size);
void af_load_fp(MeBuilder *m, int text, int reg, AfMem from, uint32_t size);  /* 2, 4, 8 or 16 */
void af_store_fp(MeBuilder *m, int text, int reg, AfMem to, uint32_t size);
void af_address(MeBuilder *m, int text, int reg, AfMem mem);
/* Load metadata into reg. AF_META_ACCESSOR clobbers everything a call does. */
void af_meta(MeBuilder *m, int text, int reg, AfMeta meta);
static inline AfMem af_at(AfMem mem, uint32_t offset) { mem.off += offset; return mem; }

/* Read an incoming stack argument. The entry copies them all to the context, so this
 * works anywhere in the function. af_incoming_slot returns that copy as an operand. */
void af_incoming(AfFunc *f, int reg, uint32_t offset, uint32_t size);
AfMem af_incoming_slot(AfFunc *f, uint32_t offset, uint32_t size);

/* Blocks may be reached from any funclet, before or after any suspension.
 * Emission falls through into af_place. Native scratch survives only a jump
 * within one funclet, so do not rely on it across blocks. A branch that is not taken
 * keeps all registers. Call some af_ function at least every 512 KB of code, so that
 * conditional branches can be kept in range. */
AfBlock af_block(AfFunc *f);
void af_place(AfFunc *f, AfBlock block);
void af_jump(AfFunc *f, AfBlock block);
void af_branch_zero(AfFunc *f, int reg, bool is_64, bool if_zero, AfBlock block);
void af_branch_cond(AfFunc *f, uint32_t cond, AfBlock block);

/* The NSError that an error is or holds, or nil: (address, type, Error table) -> owned object.
 * An `any Error` made from a value of a class or an unknown type is that object if there is one. */
#define AF_EMBEDDED_ERROR "_$ss24_getErrorEmbeddedNSErroryyXlSgxs0B0RzlF"

/* An async call. af_call_begin allocates the callee's context and clobbers what a
 * call does. A callee in memory is read there, so mem may use any base. The closure and
 * its context are borrowed until the call returns. Then load the
 * arguments into x0-x7, d0-d7 and x20, without making another call, and finish with
 * af_call_end. An indirect result address is the first argument, in x0 and not x8.
 * Afterwards the results are in x0-x7 and d0-d7, an error or zero is in
 * x20 for a throwing callee, x22 is restored and the callee's context is freed.
 * We resume on the callee's executor: hop back if this function is isolated.
 * Between begin and end there may be no block, branch or suspension. */
typedef enum {
    AF_CALLEE_SYMBOL,     /* symbol names the callee's descriptor (...Tu) */
    AF_CALLEE_DESCRIPTOR, /* mem holds a pointer to a descriptor (vtable, witness) */
    AF_CALLEE_CLOSURE     /* mem holds a thick value; its context is loaded into x20 */
} AfCalleeKind;

typedef struct {
    AfCalleeKind kind;
    const char *symbol;
    AfMem mem;
    bool throws;
    uint16_t results;     /* AF_RESULTS, or 0 to preserve all result registers */
} AfCallee;

/* The callee returns at most gp values in x0... and fp values in d0... Optional: it
 * only saves the code that keeps the others. */
#define AF_RESULTS(gp, fp) ((uint16_t)(1u | (unsigned)(gp) << 1 | (unsigned)(fp) << 5))

typedef struct {
    AfCallee callee;
    AfMem context, entry;
    uint32_t stack_bytes;
    bool open;
} AfCall;

void af_call_begin(AfFunc *f, AfCall *call, AfCallee callee);
/* Pass size bytes from a context slot on the stack at offset. They are copied in
 * af_call_end. The callee pops them. */
void af_call_stack(AfFunc *f, AfCall *call, uint32_t offset, AfMem from, uint32_t size);
void af_call_end(AfFunc *f, AfCall *call);

/* Any other suspension: tail call a runtime entry that later resumes us. Load its
 * other arguments first. resume_reg and context_reg receive the resume address and our
 * context (-1 for none). x22 always carries our context into the runtime.
 * resumes_callee is set when x22 on resumption is a child context whose first word is
 * ours, and clear when it is our own context. Results stay in x0-x7, d0-d7 and x20. */
typedef struct {
    const char *symbol;
    int resume_reg, context_reg;
    bool resumes_callee;
    AfResume at;        /* from af_resume_point, or 0 or -1 for none */
} AfSuspend;

void af_suspend(AfFunc *f, const AfSuspend *how);
/* For entries that find the resume address in memory: name the point first, store its
 * address, then pass it to af_suspend. */
AfResume af_resume_point(AfFunc *f);
void af_resume_address(AfFunc *f, int reg, AfResume point);

/* Continue on the executor pair stored at executor. A zero pair is the generic one. */
void af_hop(AfFunc *f, AfMem executor);

/* Return with results already in registers, or with the error in x20. Each ends the
 * current path. af_return clears x20 for a throwing function. */
void af_return(AfFunc *f);
void af_throw(AfFunc *f);
/* End the current path with a trap, for example after a call that never returns. */
void af_unreachable(AfFunc *f);

#ifdef __cplusplus
}
#endif
#endif
