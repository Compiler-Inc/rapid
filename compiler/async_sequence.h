#ifndef RAPIDC_ASYNC_SEQUENCE_H
#define RAPIDC_ASYNC_SEQUENCE_H

#include "async_continuation.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * for await over any AsyncSequence, creating and feeding AsyncStream and
 * AsyncThrowingStream, and conforming a type to the two protocols. The operand
 * rules are those of async_continuation.h.
 */

/* ---- for await ---- */

typedef enum {
    AF_FAIL_NEVER,   /* Failure is Never: no error path */
    AF_FAIL_ANY,     /* Failure is any Error: the error is passed on as it is */
    AF_FAIL_BOXED,   /* any other or unknown Failure, turned into an any Error */
    AF_FAIL_TYPED    /* the Failure value itself, for typed throws */
} AfFailure;

/* One loop. Fill in the first part, then
 *     af_for_await_begin(f, &loop);
 *     ... the body, which owns the element in loop.value ...
 *     af_for_await_end(f, &loop);
 * The element is destroyed or moved out on every path that leaves the body or reaches
 * its end. The end of the body continues the loop. In the body, with the element gone,
 *     continue            af_jump(f, loop.next)
 *     break               af_jump(f, loop.leave)
 *     return or throw     af_for_await_abandon(f, &loop), then leave
 *     a false where       af_for_await_skip(f, &loop), which destroys the element
 * After af_for_await_end the loop is over and the iterator is gone. The loop uses task
 * memory, so whatever the body takes from swift_task_alloc must be returned in it. */
typedef struct {
    AfMeta type, witness;   /* the sequence S, and S: AsyncSequence */
    AfMem sequence;         /* address of the S, consumed: copy a borrowed one first */
    AfType element;         /* abi NULL if the layout is not known. meta may be left
                             * out (all zero); it is then found through the witness. */
    AfFailure failure;
    AfType failure_type;    /* AF_FAIL_TYPED: gives the meaning of typed_error */
    AfMem typed_error;      /* AF_FAIL_TYPED: uninitialized storage */
    AfBlock thrown;         /* unless AF_FAIL_NEVER: reached with the iterator gone and
                             * the error, owned, in loop.error or typed_error */
    bool untyped_next;      /* call next() instead of next(isolation:). Required when
                             * the deployment target is older than macOS 15 or iOS 18.
                             * Excludes AF_FAIL_TYPED. */
    bool isolated;          /* pass isolation, an (any Actor)?, to next(isolation:). */
    AfMem isolation;        /* It is borrowed and must stay valid through the loop. */
    bool has_executor;      /* hop back to executor after every next */
    AfMem executor;

    /* Set by af_for_await_begin. value holds the element, or its address if
     * element.abi is NULL. element_type is a slot with its metadata. */
    AfMem value, element_type, error;
    AfBlock next, leave;

    AfMem sequence_type, sequence_witness, iterator_type, iterator_witness;
    AfMem iterator, optional, failure_meta, failure_buffer, status;
    AfBlock failed;
    bool optional_allocated, failure_allocated;
    int state;
} AfForAwait;

void af_for_await_begin(AfFunc *f, AfForAwait *loop);
void af_for_await_skip(AfFunc *f, const AfForAwait *loop);
void af_for_await_abandon(AfFunc *f, const AfForAwait *loop);
void af_for_await_end(AfFunc *f, AfForAwait *loop);

/* Leave the witness table of a conformance without conditional requirements in x0.
 * conformance is the symbol of its descriptor (...Mc). */
void af_witness_table(MeBuilder *m, int text, const char *conformance, AfMeta type);

/* ---- AsyncStream and AsyncThrowingStream ---- */

/* AsyncStream<Element>, or AsyncThrowingStream<Element, any Error>. No other Failure can be
 * created, because every initializer of the library requires any Error. */
typedef struct {
    AfMeta element;
    bool throwing;
} AfStreamType;

typedef enum {
    AF_STREAM, AF_STREAM_ITERATOR, AF_STREAM_CONTINUATION, AF_STREAM_YIELD_RESULT,
    AF_STREAM_POLICY, AF_STREAM_TERMINATION
} AfStreamPart;

/* Leave the metadata of the stream or a nested type in x0. All of them have run-time
 * layouts, so every operand below that has such a type is given by address. */
void af_stream_metadata(MeBuilder *m, int text, AfStreamType type, AfStreamPart part);

typedef struct {
    enum { AF_UNBOUNDED, AF_BUFFER_OLDEST, AF_BUFFER_NEWEST } kind;
    AfMem limit;    /* an Int. Unused for AF_UNBOUNDED. */
} AfBuffering;

/* makeStream(of:bufferingPolicy:). Initializes both results. */
void af_stream_make(MeBuilder *m, int text, AfStreamType type, AfBuffering buffering,
                    AfMem stream_address, AfMem continuation_address);
/* AsyncStream(_:bufferingPolicy:_:). build is a borrowed thick (Continuation) -> Void
 * that takes the continuation's address in x0. */
void af_stream_create(MeBuilder *m, int text, AfStreamType type, AfBuffering buffering,
                      AfMem build, AfMem stream_address);
/* AsyncStream(unfolding:onCancel:) and AsyncThrowingStream(unfolding:). produce is a thick
 * () async [throws] -> Element? with an indirect result, whose address it takes in x0.
 * on_cancel is a thick () -> Void, or NULL for nil and for a throwing stream. Both are
 * consumed. */
void af_stream_unfolding(MeBuilder *m, int text, AfStreamType type, AfMem produce,
                         const AfMem *on_cancel, AfMem stream_address);

/* The continuation is borrowed everywhere below. */

/* yield(_:). The element is consumed, and given by address. NULL stands for Void. result
 * is the address of uninitialized memory for the YieldResult, NULL to drop it. */
void af_stream_yield(MeBuilder *m, int text, AfStreamType type, AfMem continuation_address,
                     const AfMem *element_address, const AfMem *result_address);
/* yield(with:). Borrows a Result<Element, Failure>, given by address. */
void af_stream_yield_with(MeBuilder *m, int text, AfStreamType type, AfMem continuation_address,
                          AfMem value_address, const AfMem *result_address);
/* finish() and finish(throwing:). error is an any Error, consumed, or NULL
 * for nil. */
void af_stream_finish(MeBuilder *m, int text, AfStreamType type, AfMem continuation_address,
                      const AfMem *error);
/* onTermination = handler. A thick @Sendable (Termination) -> Void that takes the
 * address of a Termination in x0. It is consumed. NULL stands for nil. */
void af_stream_on_termination(MeBuilder *m, int text, AfStreamType type,
                              AfMem continuation_address, const AfMem *handler);

/* ---- Conforming a type ---- */

/* The witness of next(), or of next(isolation:) if isolated is set, as an open function
 * that has stored its arguments. Emit the body or a call of the user's method, and end
 * every path with one of the three functions below. The witness starts on the executor
 * of its caller. */
typedef struct {
    bool isolated;
    AfMem self;             /* address of the iterator, inout */
    AfMem result;           /* address of uninitialized memory for the Element? */
    AfMem isolation;        /* isolated: a borrowed (any Actor)? */
    AfMem failure;          /* isolated: address of uninitialized memory for a Failure */
    AfMem type, witness;    /* the iterator type and its AsyncIteratorProtocol table */
} AfNextWitness;

AfFunc *af_next_witness_begin(AfModule *m, const char *symbol, AfLinkage linkage,
                              bool isolated, AfNextWitness *w);
/* The element was initialized at the address in w->result. element is its metadata. */
void af_next_witness_some(AfFunc *f, const AfNextWitness *w, AfMeta element);
void af_next_witness_none(AfFunc *f, const AfNextWitness *w, AfMeta element);
/* Throw. The error is consumed: an any Error for next(), a Failure of the given type for
 * next(isolation:). */
void af_next_witness_throw(AfFunc *f, const AfNextWitness *w, AfType failure, AfMem error);

/* A complete witness of one requirement for a type that implements only the other one.
 * isolated selects the requirement to emit. */
void af_next_witness_forward(AfModule *m, const char *symbol, AfLinkage linkage, bool isolated);

/* Conformance records with everything the runtime needs to find and instantiate them.
 * The type descriptor (...Mn) is in this image. element, failure and iterator are symbols
 * of null-terminated mangled type names, in the generic context of the type. Reflection
 * records are not included. */
typedef struct {
    const char *symbol;             /* the new descriptor, ...Mc */
    const char *type;
    const char *element, *failure;
    AfMeta failure_witness;         /* Failure: Error. Not AF_META_MEM. */
    const char *next, *next_isolated; /* the entries of both witnesses, without Tu */
} AfIteratorConformance;
void af_iterator_conformance(AfModule *m, const AfIteratorConformance *c);

typedef struct {
    const char *symbol;
    const char *type;
    const char *iterator, *element, *failure;
    const char *iterator_conformance; /* its descriptor. No conditional requirements. */
    const char *make_iterator;      /* synchronous: self, consumed, by address in x20,
                                     * the iterator's memory in x8, Self in x0 */
} AfSequenceConformance;
void af_sequence_conformance(AfModule *m, const AfSequenceConformance *c);

#ifdef __cplusplus
}
#endif
#endif
