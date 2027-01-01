#ifndef RAPIDC_ASYNC_COMPLETION_H
#define RAPIDC_ASYNC_COMPLETION_H

#include "async_call.h"
#include "async_continuation.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Objective-C completion handlers: awaiting a method that takes one, and exporting an
 * async method as one that takes one.
 */

/* An argument of a block or an Objective-C method, in the C convention. A cell is
 * 8 bytes of memory with the value at its start and zeros after it. */
typedef enum {
    AF_C_INTEGER,   /* also pointers and BOOL: size 1, 2, 4 or 8 */
    AF_C_FLOAT,     /* size 4 or 8 */
    AF_C_OBJECT,    /* an object or nil */
    AF_C_BLOCK      /* a block or nil */
} AfCKind;

typedef struct {
    AfCKind kind;
    uint8_t size;   /* for AF_C_INTEGER and AF_C_FLOAT */
    bool is_signed; /* for AF_C_INTEGER below 4 bytes, when we pass it */
} AfCArg;

/* ---- Import ---- */

/* The handler of one method. Define it once, outside of any function. */
typedef struct {
    AfCArg *args;
    int count, error;
    char *descriptor, *invoke;
    bool has_signature;
    AfBox box;
} AfCompletion;

/* error is 1 + the index of the NSError argument, or 0. signature is the type encoding
 * of the block, or NULL. */
bool af_completion_define(AfModule *mod, AfCompletion *c, const char *symbol,
                          const AfCArg *args, int count, int error, const char *signature);
void af_completion_free(AfCompletion *c);

/* One call. af_completion_begin builds the block. Then make the call inline, passing the
 * address of block, and reach af_completion_await on every path without suspending.
 * After it values holds one cell for each handler argument, objects and blocks owned
 * (+1). The cell of the error argument is nil. If the error was not nil, thrown is
 * reached instead: no value is there, and error owns the `any Error`. The continuation
 * is a checked one, so a second call of the handler traps and a lost handler is reported.
 * We resume on any executor: hop back if this function is isolated. */
typedef struct {
    AfMem block, values, error;
    AfBlock thrown;             /* to be placed by the caller if there is an error */
    AfMem packed;
    AfContinuation wait;
} AfCompletionCall;

void af_completion_begin(AfFunc *f, const AfCompletion *c, AfCompletionCall *call);
void af_completion_await(AfFunc *f, const AfCompletion *c, AfCompletionCall *call);

/* ---- Export ---- */

/* A conversion between an Objective-C argument and a Swift value by a synchronous Swift
 * function with one parameter and one result, borrowed in and owned out. */
typedef struct {
    const char *symbol;         /* NULL: pass the value as it is */
    const AfPlan *plan;
    const AfMeta *generics;     /* constants */
} AfBridge;

/* An Objective-C method (self, _cmd, args..., handler) that runs an async method in a new
 * task and reports to the handler. The method's parameters are args in order and then
 * self, if has_self. The handler receives one argument for each result, then an NSError
 * if the method throws. After an error the others are zero. A nil handler is allowed. */
typedef struct {
    const char *symbol;
    AfLinkage linkage;
    const AfPlan *method;       /* throws nothing or any Error */
    AfCallee callee;            /* a symbol */
    bool has_self;
    const AfCArg *args;
    const AfBridge *arg_bridges;    /* NULL if none */
    const AfCArg *results;
    const AfBridge *result_bridges;
} AfExport;

/* Uses af_task_create, so af_task_support must follow once per object. */
bool af_export_completion(AfModule *mod, const AfExport *e);

#ifdef __cplusplus
}
#endif
#endif
