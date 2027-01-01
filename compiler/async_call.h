#ifndef RAPIDC_ASYNC_CALL_H
#define RAPIDC_ASYNC_CALL_H

#include "async_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Signatures, calls, closures and thunks on top of async_frame.h.
 *
 * Describe a function type once (AfSignature), let af_plan assign registers and
 * stack, then use the plan on both sides:
 *
 *     AfArgs in;
 *     AfFunc *f = af_enter_plan(mod, &plan, "_symbol", AF_PUBLIC, &in);
 *     ... in.params[i] are operands in the async context ...
 *     af_invoke(f, &callee_plan, callee, &call);      any number of times
 *     af_give(f, &plan, &in, results);                or af_raise
 *     af_end(f); af_args_free(&in);
 *
 * Ownership is that of the Swift convention and is never changed here, except by
 * af_thunk: parameters are borrowed (owned if the signature says so), results and
 * errors are owned by whoever receives them. Moving a value leaves its old memory
 * uninitialized.
 *
 * Functions that take a MeBuilder emit ordinary calls, in synchronous or async code.
 * They clobber x0-x17, x20 and the caller-saved vector registers. Memory bases are
 * sp, x19 or x21-x28 for them, and x22 for the others. sp works there too, except for
 * what an async call receives by address: the native stack is gone when it runs.
 */

/* An operand. by_address: mem holds the 8-byte address of the value. */
typedef struct {
    AfMem mem;
    bool by_address;
} AfValue;

static inline AfValue af_value(AfMem mem) { AfValue v = { mem, false }; return v; }
static inline AfValue af_value_at(AfMem address) { AfValue v = { address, true }; return v; }

/* ---- Register pieces of a value ---- */

/* size is the width of the register part. Only bytes of it belong to the value. An
 * integer of 16 bytes takes a pair of registers. */
typedef struct {
    uint32_t offset;
    uint8_t size, bytes;
    bool fp;
} AfLane;

typedef struct {
    AfLane *at;
    int count;
    size_t cap;
    bool failed, finished;
} AfLanes;

/* The exact pieces of a struct or tuple: add every scalar leaf in offset order (sizes
 * 1, 2, 4, 8, 16; fp for floating point and vectors), then finish, which merges small
 * integers like the stock compiler. An enum with payload is not split into the leaves
 * of its payload: add its whole size with af_lanes_add_bytes. */
void af_lanes_add(AfLanes *lanes, uint32_t offset, uint32_t size, bool fp);
void af_lanes_add_bytes(AfLanes *lanes, uint32_t offset, uint32_t size);
bool af_lanes_finish(AfLanes *lanes);
void af_lanes_free(AfLanes *lanes);

/* ---- Signatures ---- */

typedef struct {
    AfType type;
    /* Finished pieces, borrowed until af_plan returns. NULL derives them from type.abi,
     * which only works when the layout leaves no doubt. Otherwise af_plan refuses: a
     * mixed struct, for example, or one element of several results that is larger than
     * 32 bytes and not trivial, since it might hold an `Any`. */
    const AfLanes *lanes;
    /* Pass or return the address: inout, generic (T in a generic context), and every
     * address-only type, for example a struct with a stored `Any` or weak reference.
     * Implied when type.abi is NULL, resilient or an opaque existential. */
    bool indirect;
    /* Parameters: the receiver, last in the list. It uses x20 if it is passed by
     * address, a reference to a class or a class-bound generic type (CG_ABI_CLASS or
     * CG_ABI_ANYOBJECT), or a metatype, and is an ordinary last parameter otherwise. */
    bool self;
    /* The value is a thick or Objective-C metatype. Its layout is that of a pointer, so
     * this has to be said for the receiver of a static or class method. */
    bool metatype;
    /* Parameters: the callee consumes it. Only af_thunk looks at this. */
    bool owned;
} AfSlotType;

typedef enum { AF_NO_ERROR, AF_ANY_ERROR, AF_TYPED_ERROR } AfErrorMode;

typedef struct {
    const AfSlotType *results;  /* one for every element of a returned tuple */
    int nresults;
    /* Include isolation arguments, also the implicit first one of a
     * nonisolated(nonsending) function: an (any Actor)? of 16 bytes. */
    const AfSlotType *params;
    int nparams;
    int ngenerics;      /* trailing metadata and witness tables, in signature order */
    int nwitness;       /* 2 for a protocol witness entry: Self and its table, last */
    AfErrorMode error;
    AfSlotType error_type;      /* for AF_TYPED_ERROR */
    bool synchronous;   /* an ordinary Swift function, error in x21 */
    bool context;       /* a closure body: x20 is its captured context (borrowed) */
} AfSignature;

typedef enum { AF_AT_GP, AF_AT_FP, AF_AT_STACK } AfPlaceKind;

typedef struct {
    AfPlaceKind kind;
    uint8_t reg;
    uint32_t stack;
    AfLane lane;
} AfPlace;

/* Where one value travels. address: its address does, in the single place. */
typedef struct {
    int first, count;
    bool address;
} AfRoute;

/* Read only for callers. Free it with af_plan_free. */
typedef struct {
    AfSlotType *results, *params;
    AfRoute *result_routes, *param_routes, *generic_routes;
    int nresults, nparams, ngenerics;   /* ngenerics includes nwitness */
    int nwitness;
    AfErrorMode error;
    AfSlotType error_type;
    AfRoute error_route;        /* direct typed error, or the address for it */
    bool synchronous, context;
    int self;                   /* index of the parameter in x20, or -1 */
    /* Direct results that need more than four registers go through one buffer. */
    bool buffered;
    AfRoute buffer_route;
    /* The direct results as one tuple. packed: elements share registers. */
    uint32_t buffer_size, buffer_align, *buffer_offsets;
    bool packed;
    AfRoute pack_route;
    uint32_t stack_bytes;
    uint8_t result_gp, result_fp;
    AfPlace *places;
    int nplaces;
    size_t cap_places;
} AfPlan;

/* False after me_fail. out needs no initialization and must be freed in any case. */
bool af_plan(MeBuilder *m, const AfSignature *signature, AfPlan *out);
void af_plan_free(AfPlan *plan);

/* ---- The callee's side ---- */

typedef struct {
    AfValue *params;    /* one for each parameter, valid in the whole function */
    AfMem *results;     /* for an indirect result: a slot with the address to fill */
    AfMeta *generics;   /* usable as they are */
    AfMem error;        /* for an indirect typed error: a slot with its address */
    AfMem context;      /* a slot with the captured context, if the plan has one */
    AfMem buffer;
} AfArgs;

/* af_begin with the right options, then save all arguments in the context. NULL after an
 * error, also an earlier one: then in is empty and no body can be emitted. */
AfFunc *af_enter_plan(AfModule *mod, const AfPlan *plan, const char *symbol,
                      AfLinkage linkage, AfArgs *in);
void af_args_free(AfArgs *in);

/* Return. Direct results are moved out of results[i]. Indirect results must already
 * be initialized at in->results[i], and results[i] is ignored. */
void af_give(AfFunc *f, const AfPlan *plan, const AfArgs *in, const AfValue *results);
/* Throw, consuming the error: an `any Error` box or the typed value. With an error of
 * unknown layout, initialize it at in->error first and pass NULL. */
void af_raise(AfFunc *f, const AfPlan *plan, const AfArgs *in, const AfValue *error);

/* ---- The caller's side ---- */

/* The memory of results and of error must be uninitialized and overlap no argument.
 * Results are initialized when af_invoke falls through. on_error is reached with
 * error initialized: an owned `any Error` box (8 bytes) or the typed error. */
typedef struct {
    const AfValue *params;      /* borrowed or consumed, as the callee declares */
    const AfMeta *generics;     /* ngenerics + nwitness of them */
    const AfValue *results;
    AfValue error;
    AfBlock on_error;
} AfCallArgs;

/* For a synchronous plan the callee is a function symbol, a function pointer in
 * memory (AF_CALLEE_DESCRIPTOR) or a synchronous thick closure. callee.throws and
 * callee.results are set here. */
void af_invoke(AfFunc *f, const AfPlan *plan, AfCallee callee, const AfCallArgs *args);

/* Fetch the callee of a dynamic call: the entry at offset in a witness table, or in the
 * class metadata of an object. value holds the table or the object. */
void af_witness_entry(MeBuilder *m, int text, AfMem table, uint32_t offset, AfMem out);
void af_vtable_entry(MeBuilder *m, int text, AfMem object, uint32_t offset, AfMem out);

/* ---- Values ---- */

/* Copy into uninitialized memory, move, and destroy. type.meta is needed for any type
 * that is not trivial, a String, collection, closure or class reference. */
void af_copy_value(MeBuilder *m, int text, AfType type, AfValue to, AfValue from);
void af_move_value(MeBuilder *m, int text, AfType type, AfValue to, AfValue from);
void af_destroy_value(MeBuilder *m, int text, AfType type, AfValue value);

/* ---- Closures ---- */

/* A captured value. A type of unknown layout, or one whose metadata is not a constant,
 * names the earlier capture that holds its metadata: metadata_from is 1 + its index. */
typedef struct {
    AfType type;
    int metadata_from;
} AfCapture;

/* The heap context of a closure. The layout is private to the code that makes it.
 * Exception: the first capture of an @isolated(any) closure is its isolation, an
 * (any Actor)? of 16 bytes that is nil for a nonisolated function. */
typedef struct {
    AfCapture *fields;
    uint32_t *offsets;          /* of the fields with a known layout */
    int count;
    uint32_t size, align;
    char *metadata;
} AfBox;

/* Emit the box's metadata and destructor, outside of any function. */
bool af_box_define(AfModule *mod, AfBox *box, const char *symbol,
                   const AfCapture *captures, int count);
void af_box_free(AfBox *box);
/* Allocate a context, consuming the captures. object receives one reference. */
void af_box_make(MeBuilder *m, int text, const AfBox *box, const AfValue *captures,
                 AfMem object);
/* The address of a capture, as a borrowed operand that lives as long as address and
 * the object do. */
AfValue af_box_field(MeBuilder *m, int text, const AfBox *box, AfMem object, int index,
                     AfMem address);
/* Build a thick async function value from a descriptor (symbol + "Tu") and an owned
 * context, or from a function without captures (object NULL). */
void af_closure(MeBuilder *m, int text, const char *descriptor, const AfMem *object,
                AfMem out);

/* ---- Thunks ---- */

typedef enum {
    AF_SOURCE_PARAM,    /* index of an outer parameter */
    AF_SOURCE_CAPTURE,  /* index of a field of the box */
    AF_SOURCE_GENERIC,  /* metadata only: index of an outer generic argument */
    AF_SOURCE_META      /* metadata only: a constant */
} AfSourceKind;

typedef struct {
    AfSourceKind kind;
    int index;
    AfMeta meta;
} AfSource;

/* A whole async function with the signature outer that calls something with the
 * signature inner and passes everything on. The signatures may differ in how a value
 * is passed (direct, by address, x20, on the stack), in ownership, and in effects
 * (synchronous to async, nonthrowing to throwing, typed error to any Error). Result i
 * becomes result i, with the same type. Uses:
 *   - partial application and forwarders: outer.context, box, parameters from captures;
 *   - reabstraction: the same, with the original closure as a capture (callee_capture);
 *   - protocol witness and overriding entries: outer.nwitness = 2;
 *   - a synchronous function as an async one: inner.synchronous.
 * The callee runs on the executor of the caller. For an isolated synchronous callee
 * write the few calls by hand, with af_hop before af_invoke. */
typedef struct {
    const char *symbol;
    AfLinkage linkage;
    const AfPlan *outer, *inner;
    const AfBox *box;           /* the context of outer, or NULL */
    AfCallee callee;
    int callee_capture;         /* 1 + index of a captured thick function, or 0 */
    uint32_t vtable_offset;     /* AF_CALLEE_DESCRIPTOR: in the class of inner's self */
    const AfSource *params, *generics;
    AfMeta error_witness;       /* typed to any Error: the Error conformance */
} AfThunk;

bool af_thunk(AfModule *mod, const AfThunk *thunk);

/* Turn a typed error of a known type into an owned `any Error` box, consuming it. address
 * is 8 bytes of scratch. An error that is or holds an NSError becomes that NSError. */
void af_box_error(MeBuilder *m, int text, AfType type, AfMeta witness, AfValue error,
                  AfMem out, AfMem address);

#ifdef __cplusplus
}
#endif
#endif
