#ifndef RAPIDC_ASYNC_CONTINUATION_H
#define RAPIDC_ASYNC_CONTINUATION_H

#include "async_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * with[Checked|Unsafe][Throwing]Continuation and the resume operations, for a
 * result of any type.
 *
 * Operands of this file and of async_sequence.h:
 *   - An AfMem holds the value itself. If the value's AfType has no abi, or the
 *     comment says "address", the AfMem holds the 8-byte address of the value.
 *   - The base must be sp, x19 or x22-x29. Functions that take an AfFunc may
 *     suspend and accept only context slots (base x22).
 *   - Void has the metadata symbol _$sytN.
 *   - A thick function value is 16 bytes, code or descriptor first, then context.
 *   - Functions with (MeBuilder *, int text, ...) emit ordinary calls, in
 *     synchronous or async code. They clobber x0-x17, x20, x21, x30 and the
 *     caller-saved vector registers. Synchronous callers must have saved x20,
 *     x21, x29 and x30.
 */

typedef struct {
    AfType result;      /* T. meta is needed when checked, and when abi is NULL or
                         * says that the type cannot be moved with a plain copy. */
    bool throwing;      /* Failure is any Error, otherwise Never */
    bool checked;       /* CheckedContinuation, otherwise UnsafeContinuation */
} AfContinuationType;

/* One use of with...Continuation. Fill in the first part, then
 *     af_continuation_begin(f, &c);
 *     ... the body, inline and synchronous, using c.handle ...
 *     af_continuation_await(f, &c);
 * or replace the body by af_continuation_call for a closure. The body must reach
 * the await on every path (the closure cannot throw), and must not suspend. */
typedef struct {
    AfContinuationType type;
    const char *function;   /* checked: the text of #function, for the diagnostics */
    AfMem result;           /* uninitialized storage for T in the async context.
                             * Initialized (owned) where await falls through. */
    bool has_executor;      /* hop to executor as soon as the task resumes. Without */
    AfMem executor;         /* it the function runs wherever it was resumed. */
    AfBlock thrown;         /* throwing: reached when resumed with an error, */
    AfMem error;            /* which this slot then owns. T stays uninitialized. */

    /* Set by af_continuation_begin. The 8-byte slot holds an UnsafeContinuation
     * itself, or the address of a CheckedContinuation. The body borrows it. To
     * let a checked one escape, copy it with the metadata below. */
    AfMem handle;
    AfMem context, metadata;
    AfResume at;
    int state;
} AfContinuation;

void af_continuation_begin(AfFunc *f, AfContinuation *c);
/* Call a thick (Unsafe|CheckedContinuation<T, E>) -> Void. It is borrowed. */
void af_continuation_call(AfFunc *f, const AfContinuation *c, AfMem body);
void af_continuation_await(AfFunc *f, AfContinuation *c);

/* Leave the metadata of the continuation type itself in x0. */
void af_continuation_metadata(MeBuilder *m, int text, AfContinuationType type);

/* c.resume(returning:). handle is as in AfContinuation and borrowed, value is
 * consumed. For an empty T, such as Void, value may be NULL. */
void af_resume_returning(MeBuilder *m, int text, AfContinuationType type, AfMem handle,
                         const AfMem *value);
/* c.resume(throwing:). error holds an any Error, which is consumed. */
void af_resume_throwing(MeBuilder *m, int text, AfContinuationType type, AfMem handle,
                        AfMem error);
/* c.resume(with:). result_address is the address of a Result<T, E> with the E of the
 * continuation. The Result is consumed, so copy one that is still needed. */
void af_resume_with(MeBuilder *m, int text, AfContinuationType type, AfMem handle,
                    AfMem result_address);

/* ---- Shared with async_sequence.c. Not for other callers. ---- */

/* Value witness offsets. */
enum { AFQ_DESTROY = 8, AFQ_COPY = 16, AFQ_TAKE = 32, AFQ_GET_TAG = 48, AFQ_PUT_TAG = 56,
       AFQ_SIZE = 64, AFQ_ENUM_TAG = 88, AFQ_PUT_ENUM_TAG = 104 };

/* A stretch of code with scratch words. x21 stays at the bottom of the words, so
 * values of any size can be allocated below it. */
typedef struct {
    MeBuilder *m;
    int t;
    uint32_t bytes, used;
} Afq;

/* Which Failure completes a generic argument list. */
typedef struct {
    enum { AFQ_NO_FAILURE, AFQ_NEVER, AFQ_ANY_ERROR } kind;
    AfMeta type, witness;
} AfqFailure;

void afq_open(Afq *q, MeBuilder *m, int text, uint32_t words);
void afq_close(Afq *q);
AfMem afq_word(Afq *q);                         /* a scratch word */
AfMem afq_mem(Afq *q, AfMem mem);               /* a caller's operand */
AfMeta afq_settle(Afq *q, AfMeta meta);         /* afterwards loading it is no call */
AfqFailure afq_settle_failure(Afq *q, AfqFailure failure);
void afq_apply(Afq *q, const char *accessor, AfMeta element, AfqFailure failure); /* x0 */
void afq_alloca(Afq *q);                        /* x0: metadata in, address out */
void afq_witness(MeBuilder *m, int t, int metadata, uint32_t offset);
void afq_value(MeBuilder *m, int t, int reg, const CgAbiType *abi, AfMem value);
/* Move the value to the address in x0. meta must be settled. */
void afq_take(MeBuilder *m, int t, AfType type, AfMem value);
bool afq_empty(AfType type);
bool afq_slot(AfFunc *f, AfMem mem);

#ifdef __cplusplus
}
#endif
#endif
