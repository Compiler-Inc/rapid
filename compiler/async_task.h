#ifndef RAPIDC_ASYNC_TASK_H
#define RAPIDC_ASYNC_TASK_H

#include "async_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Unstructured tasks, cancellation, priorities, sleeping, the current task and
 * task-local values, for operands of any type.
 *
 * Two kinds of functions:
 *   - (MeBuilder *, int text, ...) emits ordinary calls. It works in synchronous
 *     and async code, clobbers x0-x17, x20, x21 and the caller-saved vector
 *     registers, and keeps every other register. Synchronous callers must have
 *     saved x20, x21, x29 and x30 themselves.
 *   - (AfFunc *, ...) may suspend. As after any async call, the function continues
 *     on whatever executor the callee left. Isolated code follows it with af_hop.
 *
 * Operands:
 *   - An AfMem holds the value itself. If the value's AfType has no abi (its layout
 *     is known only at run time), the AfMem holds the value's address instead.
 *     Parameters named *_address always work that way.
 *   - The base must be sp, x19 or x22-x29. Suspending functions accept only
 *     context slots (base x22).
 *   - A thick value is 16 bytes, function then context. Async functions are
 *     represented by the address of their descriptor.
 *   - Every closure uses the most general convention: an indirect result address
 *     in x0 (async) or x8 (synchronous), even for Void and Int. A closure with
 *     a direct result needs a reabstraction thunk first.
 *   - Out parameters are uninitialized memory. They are initialized on success and
 *     stay uninitialized when an error is thrown.
 * Operands are borrowed unless a comment says otherwise.
 *
 * Errors, when throws is set: suspending functions leave an owned error or zero in
 * x20, the others in x21. Without throws those registers hold nothing useful.
 */

/* Emit the private helpers that the functions below referred to. Call it once per
 * object while no async function is open, before af_module_finish. An object that
 * needs a helper and never gets here does not link. */
void af_task_support(AfModule *m);

typedef enum {
    AF_PRIORITY_NONE,     /* nil */
    AF_PRIORITY_RAW,      /* priority_raw, for example 0x19 for .high */
    AF_PRIORITY_VALUE,    /* priority_address is the address of a TaskPriority */
    AF_PRIORITY_OPTIONAL  /* priority_address is the address of a TaskPriority? */
} AfPriorityKind;

typedef enum {
    AF_ISOLATION_NONE,     /* start on the generic executor */
    AF_ISOLATION_CLOSURE,  /* the operation is an @isolated(any) closure */
    AF_ISOLATION_ACTOR,    /* isolation holds an (any Actor)? */
    AF_ISOLATION_EXECUTOR  /* isolation holds an executor pair, as for af_hop */
} AfIsolationKind;

#define AF_TASK_SCRATCH 160u

/* Task.init, Task.detached, Task.immediate and Task.immediateDetached. */
typedef struct {
    AfMem operation;      /* thick () async [throws] -> T, consumed (+1 context) */
    AfMeta result;        /* metadata of T */
    bool throws;          /* Failure is any Error, otherwise Never */
    bool detached;        /* do not inherit priority, task locals or executor */
    bool immediate;       /* run on this thread up to the first suspension */

    AfPriorityKind priority;
    uint8_t priority_raw;
    AfMem priority_address;

    AfIsolationKind isolation_kind;
    AfMem isolation;

    bool has_name;
    AfMem name;           /* String? */
    bool has_executor;
    AfMem executor;       /* (any TaskExecutor)? */

    AfMem scratch;        /* AF_TASK_SCRATCH bytes, 8-byte aligned, dead afterwards */
} AfTaskInit;

/* Create the task. handle receives an owned Task<T, Failure> (one reference). With
 * handle NULL the reference is released at once and the task runs on. scratch must
 * not overlap an operand. In async code it may be stack bytes or a slot. */
void af_task_create(MeBuilder *m, int text, const AfTaskInit *init, const AfMem *handle);

/* task.value. result describes T, throws says that Failure is any Error. */
void af_task_value(AfFunc *f, AfMem task, AfType result, bool throws, AfMem out);
/* task.result. success is T's metadata, result describes Result<T, Failure>. */
void af_task_result(AfFunc *f, AfMem task, AfMeta success, bool throws,
                    AfType result, AfMem out);
void af_task_cancel(MeBuilder *m, int text, AfMem task);
/* task.isCancelled in w0. ignore_shield selects the entry that needs system version
 * 27, which looks through cancellation shields. The caller checks availability. */
void af_task_is_cancelled(MeBuilder *m, int text, AfMem task, bool ignore_shield);

/* Task.isCancelled in w0. */
void af_current_is_cancelled(MeBuilder *m, int text);
/* try Task.checkCancellation(). Throws through x21. */
void af_check_cancellation(MeBuilder *m, int text);
/* Task.currentPriority and Task.basePriority. out_address is the address of
 * uninitialized memory for a TaskPriority or a TaskPriority?. */
void af_current_priority(MeBuilder *m, int text, AfMem out_address);
void af_base_priority(MeBuilder *m, int text, AfMem out_address);

/* await Task.yield(). */
void af_yield(AfFunc *f);
/* Task.sleep(nanoseconds:), or the older Task.sleep(_:) without throws. The slot
 * holds a UInt64. */
void af_sleep_nanoseconds(AfFunc *f, AfMem nanoseconds, bool throws);

/* A clock of any type C: Clock. */
typedef struct {
    AfMeta type, witness;
    AfMem address;
} AfClock;

/* try await Task.sleep(until:tolerance:clock:) and Task.sleep(for:tolerance:clock:).
 * The operands are the addresses of a C.Instant, a C.Duration and a C.Duration?.
 * tolerance_address NULL stands for nil and clock NULL for .continuous. */
void af_sleep_until(AfFunc *f, const AfClock *clock, AfMem deadline_address,
                    const AfMem *tolerance_address);
void af_sleep_for(AfFunc *f, const AfClock *clock, AfMem duration_address,
                  const AfMem *tolerance_address);

/* A cancellation handler scope around any code. handler is a thick synchronous
 * () -> Void that must stay alive until the pop. If the task is already cancelled
 * the push runs it at once. record is 8 bytes. Every path out of the scope pops
 * exactly once, and scopes nest strictly with task-local scopes and with async calls. */
void af_cancel_handler_push(MeBuilder *m, int text, AfMem handler, AfMem record);
void af_cancel_handler_pop(MeBuilder *m, int text, AfMem record);
/* withTaskCancellationHandler(operation:onCancel:). Both closures are borrowed. */
void af_with_cancellation_handler(AfFunc *f, AfMem operation, bool throws,
                                  AfMem handler, AfType result, AfMem out);

/* A task-local binding. key holds a TaskLocal<T> reference and value is consumed. The
 * nesting rules are those of cancellation handlers. Works with and without a task. */
void af_task_local_push(MeBuilder *m, int text, AfMem key, AfType type, AfMem value);
void af_task_local_pop(MeBuilder *m, int text);
/* Initialize out with a copy of the current value, or of the default. */
void af_task_local_get(MeBuilder *m, int text, AfMem key, AfType type, AfMem out);
/* $local.withValue(value) { body }. value is consumed, body is borrowed. */
void af_task_local_with(AfFunc *f, AfMem key, AfType type, AfMem value,
                        AfMem body, bool throws, AfType result, AfMem out);
void af_task_local_with_sync(MeBuilder *m, int text, AfMem key, AfType type, AfMem value,
                             AfMem body, bool throws, AfType result, AfMem out);

/* withUnsafeCurrentTask. The body takes the address of a borrowed
 * UnsafeCurrentTask?, in x0 when synchronous and in x1 when async. */
void af_with_current_task_sync(MeBuilder *m, int text, AfMem body, bool throws,
                               AfType result, AfMem out);
void af_with_current_task(AfFunc *f, AfMem body, bool throws, AfType result, AfMem out);
/* The same as a scope, for bodies with another convention. The 8-byte slot receives
 * the address of an UnsafeCurrentTask? that lives until the matching end. */
void af_current_task_begin(AfFunc *f, AfMem slot);
void af_current_task_end(AfFunc *f, AfMem slot);

#ifdef __cplusplus
}
#endif
#endif
