/* arm64 ABI. The caller and the callee use the same declared locations.
 * No record means the layout or convention is unknown. Counts may be zero.
 * Module-owned except plans referring to opened types, which are file-owned. */
#ifndef RAPIDC_ONE_ABI_H
#define RAPIDC_ONE_ABI_H

#include "tl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AbiTable AbiTable;

typedef enum AbiClass {
    ABI_WORD = 0, ABI_PAIR, ABI_FLOAT, ABI_VECTOR
} AbiClass;
typedef struct AbiPiece {
    uint32_t offset;         /* value-relative start of the memory covered */
    uint8_t size;            /* bytes safe to read or write, excluding trailing padding */
    uint8_t width;           /* physical bytes, power of two through 16 */
    uint8_t bits;            /* significant low bits, 0 means all size bytes. A callee stores an
                              * i1 argument as a whole byte, and the continuation of an async call
                              * an i1 result, so whoever sends one clears the other bits. */
    AbiClass cls;            /* PAIR needs both x registers or one 16-byte stack slot */
    bool sign_extend, zero_extend;
} AbiPiece;

typedef enum AbiWhere { ABI_X = 0, ABI_D, ABI_STACK, ABI_NONE, ABI_CONTEXT, ABI_MEMORY } AbiWhere;
typedef struct AbiSpot {
    AbiWhere where;
    uint8_t reg;             /* first register for a pair, pointer register for MEMORY */
    uint32_t offset;         /* STACK from sp at the call, CONTEXT from x22 */
} AbiSpot;

/* C scalars, foreign aggregates and variadic arguments retain source facts
 * lost in lowering, including the distinction between a word and a record.
 * Slots are in signature order including an explicit receiver, excluding
 * synthesized arguments. A variadic call uses a signature expanded with
 * promoted tail slots. The boundary counts explicit fixed arguments. */
typedef enum AbiForeignKind {
    ABI_F_AUTO = 0, ABI_F_SIGNED, ABI_F_UNSIGNED, ABI_F_RECORD, ABI_F_HOMOGENEOUS
} AbiForeignKind;
typedef struct AbiForeignSlot {
    AbiForeignKind kind;
    const AbiPiece *members; /* one per homogeneous member */
    uint32_t member_count;
} AbiForeignSlot;
typedef struct AbiForeign {
    const AbiForeignSlot *params;
    AbiForeignSlot result;
    uint32_t fixed_args;
    bool variadic;
} AbiForeign;

typedef enum AbiArgKind {
    ABI_ARG_VALUE = 0, ABI_ARG_ADDRESS, ABI_ARG_RESULT_ADDRESS,
    ABI_ARG_ERROR_ADDRESS, ABI_ARG_CONTEXT, ABI_ARG_METADATA, ABI_ARG_WITNESS,
    ABI_ARG_PACK_LENGTH, ABI_ARG_SELF_METADATA, ABI_ARG_SELF_WITNESS,
    ABI_ARG_SELECTOR, ABI_ARG_BLOCK, ABI_ARG_ISOLATION, ABI_ARG_ASYNC_CONTEXT,
    ABI_ARG_GENERIC_VALUE, ABI_ARG_METADATA_PACK, ABI_ARG_WITNESS_PACK,
    ABI_ARG_CORO_BUFFER, ABI_ARG_CONTINUATION
} AbiArgKind;
typedef struct AbiArg {
    AbiArgKind kind;
    uint32_t index;          /* index within params/results, or key for generics */
    uint32_t ir_index;       /* flattened entry order, UINT32_MAX for a hidden slot */
    const Ty *type;
    const Conf *conf;
    const AbiPiece *pieces;  /* memory for the value, or one pointer for an address */
    const AbiSpot *spots;
    uint32_t count;          /* one spot per piece, including hidden arguments */
    bool temporary;          /* caller must materialize memory for a by-value slot */
} AbiArg;

typedef struct AbiResult {
    uint32_t index;          /* index in sig->results or sig->yields */
    uint32_t first, count;   /* its slice of the piece array */
    uint32_t offset;         /* offset in the combined return buffer */
    uint32_t size, align;
} AbiResult;
typedef struct AbiResults {
    const AbiResult *slots; uint32_t count;
    const AbiPiece *pieces;
    const AbiSpot *spots;    /* NULL if indirect, except a yield's one pointer */
    uint32_t piece_count;
    uint32_t size, align;    /* combined direct results */
    bool indirect;
} AbiResults;

/* A path starts at an argument. Metadata steps use a word offset from the
 * declaring type's generic arguments. Witness steps use the requirement
 * index in the owning protocol, including associated conformances. A condition
 * is the table that a conditional conformance to the owner keeps for its
 * index-th own requirement, in front of its entries: word -1 - index. */
typedef enum AbiStepKind {
    ABI_STEP_TYPE_ARG = 0, ABI_STEP_CONF_ARG, ABI_STEP_ASSOC_TYPE,
    ABI_STEP_ASSOC_CONF, ABI_STEP_BASE_CONF, ABI_STEP_SUPERCLASS, ABI_STEP_COND_CONF,
    ABI_STEP_CONTEXT         /* word index after the closure's object header */
} AbiStepKind;
typedef struct AbiStep {
    AbiStepKind kind;
    uint32_t index;
    const Dcl *owner;
    uint32_t subject;        /* generic key for metadata, UINT32_MAX if unused */
} AbiStep;
typedef struct AbiGeneric {
    AbiArgKind kind;
    uint32_t index;          /* flattened parameter or requirement index */
    const Ty *type;          /* declared subject */
    const Dcl *proto;        /* witness key only */
    uint32_t arg;            /* starting index in AbiCall.args */
    bool of_instance;        /* obtain dynamic metadata first */
    const AbiStep *steps;
    uint32_t step_count;     /* zero for a separately passed argument */
    uint32_t length_key;     /* ABI_ARG_METADATA_PACK only, index in this environment */
} AbiGeneric;

typedef enum AbiStatus {
    ABI_STATUS_NONE = 0, ABI_STATUS_ERROR_OBJECT, ABI_STATUS_NONZERO
} AbiStatus;
typedef enum AbiSizeSource {
    ABI_SIZE_FIXED = 0, ABI_SIZE_ASYNC_DESCRIPTOR, ABI_SIZE_CORO_ALLOCATOR
} AbiSizeSource;
typedef struct AbiResume {
    /* A synchronous yield returns its continuation in x0. A four-word
     * value has MEMORY spots for the tail behind a shared pointer. For
     * larger values the only piece is the address of the entire value,
     * with size and alignment still describing the value itself. */
    AbiResults yields;
    /* Async entry and normal/error transfer both have the callee in
     * x22. Its parent is at +0 and its continuation is at +8. */
    AbiSpot continuation, context;
    AbiSizeSource size_source;
    uint32_t size, align;    /* fixed buffer or minimum size */
} AbiResume;
typedef struct AbiCall {
    const IrSig *sig;        /* declared */
    const IrSig *applied;    /* after substitution, otherwise sig */
    const AbiArg *args; uint32_t arg_count;
    const AbiGeneric *generics; uint32_t generic_count; /* in ABI environment order */
    AbiResults results, error;
    AbiStatus status;
    AbiSpot status_spot;
    const AbiResume *resume; /* async or coroutine */
    uint32_t stack_size;     /* outgoing stack arguments, 16-byte aligned */
    bool is_async, may_throw, is_c, swift_tail;
    uint16_t discriminator;  /* 0 without pointer authentication */
} AbiCall;

bool abi_explode(OneCx *cx, const Ty *lowered, const GenSig *in,
                 const AbiPiece **pieces, uint32_t *count);
const AbiCall *abi_call(OneCx *cx, const IrSig *sig);
/* An entry may recover its keys from a closure context. Such a record
 * belongs to the function's arena and does not change the shared ABI. */
const AbiCall *abi_entry(OneCx *cx, const IrFunc *f);
const AbiCall *abi_call_with(OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in);
const AbiCall *abi_foreign_call(OneCx *cx, const IrSig *sig, bool variadic, uint32_t fixed_args);
void abi_print(OneText *out, const AbiCall *c);

/* A single recipe is shared by the allocator, invoke thunk and destructor.
 * Unknown offsets after a dynamic field are UINT32_MAX. Walk fields in
 * order, rounding up to their alignment, then advancing by their size.
 * A dynamic value uses its substituted metadata's size and alignment.
 * Each key of the environment takes a word. A heap context outlives the packs
 * of its creator: it holds those of swift_allocateMetadataPack and
 * swift_allocateWitnessTablePack. */
typedef enum AbiCaptureKind {
    ABI_CAPTURE_VALUE = 0, ABI_CAPTURE_ALIAS, ABI_CAPTURE_DYNAMIC
} AbiCaptureKind;
typedef struct AbiCapture {
    AbiCaptureKind kind;
    const Ty *type;
    uint32_t offset, size, align;
} AbiCapture;
typedef struct AbiContext {
    const IrSig *callee;     /* last capture_count parameters are bound */
    const IrSig *closure;    /* signature of the resulting function value */
    const Substs *subs;
    const GenSig *in;
    uint32_t capture_count;
    bool dynamic_callee, on_stack, isolated_any;
} AbiContext;
typedef struct AbiBox {
    AbiContext plan;
    uint32_t header, isolation_offset, code_offset, context_offset;
    uint32_t generics_offset, generic_count;
    const AbiGeneric *generics;
    const AbiCapture *captures;
    uint32_t count, size, align;
    bool fixed;
} AbiBox;
const AbiBox *abi_context(OneCx *cx, const AbiContext *plan);

#ifdef __cplusplus
}
#endif

#endif
