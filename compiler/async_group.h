#ifndef RAPIDC_ASYNC_GROUP_H
#define RAPIDC_ASYNC_GROUP_H

#include "async_task.h"     /* AfPriorityKind, AfIsolationKind */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Structured concurrency: task groups of all four kinds and async let.
 *
 * A group or an async let is a scope of the enclosing async function. Its body is
 * ordinary code of that function, so locals stay in their slots. Every path that
 * leaves the scope ends it exactly once. The same scope may be ended at many places
 * (return, break, throw, falling off the end), but only once on each path. Scopes
 * nest strictly: end the inner ones first, async lets in reverse order.
 *
 * Conventions, the same as in async_task.h:
 *   - An AfMem holds the value itself. If its AfType has no abi, the AfMem holds the
 *     value's address instead.
 *   - Operands of (AfFunc *, ...) functions are context slots (base x22). Those of
 *     (MeBuilder *, int text, ...) functions have base sp, x19 or x22-x29.
 *   - Nothing but memory survives an operation, unless its comment names a register.
 *   - Closures use the most general convention: thick values, async functions given by
 *     their descriptor, the result written to the address in x0. A closure with a
 *     direct result needs a reabstraction thunk first.
 *   - Errors are owned references. Zero means no error.
 *   - Metadata must be complete and stay valid for the whole scope.
 *
 * home, where present, is a slot with the executor pair of the enclosing isolated
 * function. Every operation that suspended then continues there. NULL is for
 * functions without isolation, which may continue on any executor.
 */

/* Emit the private helpers that the functions below referred to. Call it once per
 * object while no async function is open, before af_module_finish. An object that
 * needs a helper and never gets here does not link. */
void af_group_support(AfModule *m);

/* Metadata of Void, for groups and async lets without a result. */
AfMeta af_void_meta(AfFunc *f);

/* ---- Task groups ---- */

typedef enum {
    AF_GROUP,                       /* TaskGroup<T> */
    AF_GROUP_THROWING,              /* ThrowingTaskGroup<T, any Error> */
    AF_GROUP_DISCARDING,            /* DiscardingTaskGroup */
    AF_GROUP_THROWING_DISCARDING    /* ThrowingDiscardingTaskGroup<any Error> */
} AfGroupKind;

/* The fields are read-only for callers. value is the 8-byte group struct: its address
 * is what a function with an inout group parameter receives. */
typedef struct {
    AfGroupKind kind;
    AfType element;
    bool has_home;
    AfMem home, value, buffer, wait, saved;
} AfGroup;

/* Create a group and enter its scope. element is the type of the children's results
 * and is ignored for the discarding kinds. */
void af_group_begin(AfFunc *f, AfGroup *g, AfGroupKind kind, AfType element, const AfMem *home);

/* Use a group that belongs to somebody else, for example an inout parameter. value is
 * an 8-byte slot with a copy of the group struct. Such a group is never ended here. */
void af_group_adopt(AfFunc *f, AfGroup *g, AfGroupKind kind, AfType element, AfMem value,
                    const AfMem *home);

/* Leave the scope on a path that completed: the end of the body, return or break.
 * Children are not cancelled. All of them are joined, their results and errors are
 * dropped, and the group is destroyed. error is an uninitialized 8-byte slot. It
 * receives zero, or for AF_GROUP_THROWING_DISCARDING the first child error, which the
 * caller must then throw. */
void af_group_end(AfFunc *f, const AfGroup *g, AfMem error);

/* Leave the scope of a throwing kind because the body threw. error holds the owned
 * error. The children are cancelled and joined and the group is destroyed. error then
 * holds the owned error to throw: the same one, or for AF_GROUP_THROWING_DISCARDING an
 * earlier child error, in which case the body's error has been released. */
void af_group_fail(AfFunc *f, const AfGroup *g, AfMem error);

/* A whole scope around a borrowed closure (inout Group) async [throws] -> R. It gets
 * the result address in x0 and the address of the group struct in x1, and throws
 * exactly if the kind does. error is an uninitialized 8-byte slot that receives zero or
 * the owned error. out is initialized only without an error. */
void af_group_run(AfFunc *f, AfGroupKind kind, AfType element, AfMem body,
                  AfType result, AfMem out, AfMem error, const AfMem *home);

#define AF_GROUP_SCRATCH 192u

/* addTask, addTaskUnlessCancelled, addImmediateTask, addImmediateTaskUnlessCancelled. */
typedef struct {
    AfMem operation;      /* thick () async [throws] -> T, consumed on every path */
    bool throws;          /* the operation returns an error or zero in x20 */
    bool unless_cancelled;
    bool immediate;       /* needs system version 26, the caller checks availability */

    AfPriorityKind priority;
    uint8_t priority_raw;
    AfMem priority_address;

    AfIsolationKind isolation_kind;
    AfMem isolation;

    bool has_name;        /* name and executor are borrowed; system version 26 and 15 */
    AfMem name;           /* String? */
    bool has_executor;
    AfMem executor;       /* (any TaskExecutor)? */

    AfMem scratch;        /* AF_GROUP_SCRATCH bytes, 8-byte aligned, dead afterwards */
} AfGroupTask;

/* Add a child. Works in synchronous and async code and clobbers x0-x17, x20, x21 and
 * the caller-saved vector registers. group is an 8-byte group struct and element the
 * metadata of T, ignored for the discarding kinds. Afterwards w0 is 1 if the child was
 * added and 0 if not. The groups that cannot throw refuse throwing operations.
 * An immediate child that is isolated to another executor than the current one is
 * enqueued there, like Task.immediate does. The library's own addImmediateTask starts
 * it on the current thread, outside its actor. */
void af_group_add(MeBuilder *m, int text, AfGroupKind kind, AfMem group, AfMeta element,
                  const AfGroupTask *task);

/* The same clobbers. The two properties are left in w0. */
void af_group_cancel_all(MeBuilder *m, int text, AfMem group);
void af_group_is_empty(MeBuilder *m, int text, AfMem group);
void af_group_is_cancelled(MeBuilder *m, int text, AfMem group);

/* The remaining functions refuse the discarding kinds. */

/* next(). out is uninitialized memory for a T?. For AF_GROUP_THROWING, x20 holds an
 * owned child error or zero, and out is initialized only without an error. */
void af_group_next(AfFunc *f, const AfGroup *g, AfMem out);
/* w0 = 1 if the T? in optional is nil, else 0. A T has the same address as its T?. */
void af_group_is_nil(AfFunc *f, const AfGroup *g, AfMem optional);

/* One step of a loop over the group, also of for [try] await. It falls through with an
 * owned T in item, which is uninitialized memory for a T?, and jumps to done when no
 * child is left. For AF_GROUP_THROWING a child error is stored in error, an 8-byte
 * slot, before the jump to failed. Other kinds ignore both. Leaving the loop early does
 * not cancel or join anything: that is up to the end of the scope. */
void af_group_each(AfFunc *f, const AfGroup *g, AfMem item, AfBlock done,
                   AfMem error, AfBlock failed);

/* nextResult() of AF_GROUP_THROWING. out is uninitialized memory for a
 * Result<T, any Error>?. If T has no abi, out holds the address. Does not throw. */
void af_group_next_result(AfFunc *f, const AfGroup *g, AfMem out);

/* waitForAll(). Drops the results of all children. For AF_GROUP_THROWING, x20 holds the
 * owned first child error or zero after all of them have finished. */
void af_group_wait_all(AfFunc *f, const AfGroup *g);

/* ---- async let ---- */

/* The fields are read-only for callers. value is where the result lives between a get
 * and the finish. For a type without abi it holds the address. */
typedef struct {
    AfType type;
    bool throws, has_home;
    AfMem home, record, value, wait, saved;
} AfAsyncLet;

/* async let pattern = expression. operation is a thick () async [throws] -> T and stays
 * borrowed until the finish. Its context may be a slot of this function, with the
 * captures from byte 16. A tuple pattern is one binding of a tuple type. In a loop the
 * same AfAsyncLet is begun and finished once per iteration. Each one uses about 700
 * bytes of the async context. */
void af_async_let_begin(AfFunc *f, AfAsyncLet *let, AfType type, AfMem operation, bool throws,
                        const AfMem *home);
/* Wait for the result. It may be read any number of times, also after an error. With
 * throws, x20 holds an owned error or zero. Without an error value is initialized and
 * stays owned by the binding: copy out of it, never take. */
void af_async_let_get(AfFunc *f, const AfAsyncLet *let);
/* Initialize out with a copy of the result. Only after a get without an error. */
void af_async_let_copy(AfFunc *f, const AfAsyncLet *let, AfMem out);
/* The end of the binding's scope, awaited or not: cancel the child if it still runs,
 * join it, and destroy the result or drop the error. */
void af_async_let_finish(AfFunc *f, const AfAsyncLet *let);
/* Finish several bindings that were begun in this order, the last one first. */
void af_async_lets_finish(AfFunc *f, const AfAsyncLet *lets, size_t count);

#ifdef __cplusplus
}
#endif
#endif
