#ifndef RAPIDC_ASYNC_ACTOR_H
#define RAPIDC_ASYNC_ACTOR_H

#include "async_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Isolation: which actor code belongs to, how async code gets onto that actor's
 * executor, and how synchronous code checks that it is there.
 *
 * Functions that take (MeBuilder *, int text) or (AfModule *) emit ordinary calls and
 * work in synchronous and async code. They clobber x0-x17, x20 and the caller-saved
 * vector registers. Those that can throw also use x21. Synchronous callers must have
 * saved what they need of these, and x30.
 * Functions that take (AfFunc *) belong in an open async function. Those that may
 * suspend say so, and nothing in a register survives them.
 *
 * The base of every memory operand must be sp, x19 or x22-x29. An operand that is
 * used again after a suspension has to be a context slot. Operands are borrowed
 * unless a comment says otherwise. An (any Actor)? is 16 bytes: the reference, or
 * zero for nil, and the witness table of its conformance to Actor.
 */

typedef enum {
    AF_ISO_NONE,        /* @concurrent, or nonisolated async without nonsending */
    AF_ISO_GLOBAL,      /* a global actor, see global and shared below */
    AF_ISO_ACTOR,       /* value holds a reference to an actor of a known or generic type:
                           self of an actor method, or an isolated parameter */
    AF_ISO_ANY,         /* value holds an any Actor */
    AF_ISO_OPTIONAL,    /* value holds an (any Actor)?, nil means the generic executor */
    AF_ISO_CALLER,      /* nonisolated(nonsending). value holds the implicit leading
                           parameter pair, stored exactly as it arrived */
    AF_ISO_FUNCTION     /* value holds a thick @isolated(any) function value */
} AfIsoKind;

typedef struct {
    AfIsoKind kind;
    AfMem value;            /* not used by AF_ISO_NONE and AF_ISO_GLOBAL */

    /* AF_ISO_GLOBAL and AF_ISO_ACTOR: the type of the actor instance and its conformance
     * to Actor. Outside the concurrency library the witness table is instantiated at run time,
     * so witness has to be an accessor (the lazy cache ...Wl) or a loaded table, never the
     * symbol of the pattern. A type left zero is read from the instance.
     * default_actor promises that the instance uses the runtime's default executor. Set
     * it only where swiftc does: a nonresilient actor without its own unownedExecutor.
     * The executor is then the instance itself and nothing is called. The witness is then
     * needed only by operations that produce an (any Actor)?. */
    AfMeta type, witness;
    bool default_actor;

    /* AF_ISO_GLOBAL: where the shared instance comes from. Set exactly one symbol.
     * shared is the getter, which takes the metatype global in x20 (global may stay zero
     * for a struct or enum) and returns an owned reference. shared_address is an
     * addressor (...vau), which returns the address of an initialized static let. */
    AfMeta global;
    const char *shared, *shared_address;
} AfIso;

/* The main actor. */
AfIso af_iso_main(void);

/* ---- Async code: hops ----
 *
 * One AfIsoWhere per async function follows on which executor the emitted code runs,
 * and one AfIsoScope per isolation holds what is needed to get there. The usual shape:
 *
 *   AfIsoWhere where = {0};
 *   af_iso_open(f, &where, &self, isolation, false);
 *   af_iso_hop(f, &where, &self);          at entry
 *   ... any async call ...
 *   af_iso_left(&where);                   the callee may return on any executor
 *   ... save its results ...
 *   af_iso_hop(f, &where, &self);          before the next isolated code
 *   af_iso_close(f, &self);                on every path out
 *
 * A synchronous method of another actor, called from here: open a second scope for that
 * actor, hop to it, call, save the results, close it and hop back to the first one.
 *
 * Rules, all of them swiftc's:
 *   - Every async function hops at its own entry, so the caller does not hop for it. The
 *     exception is AF_ISO_CALLER: its caller is already on the right executor. af_iso_open
 *     knows that, and a hop at entry then emits nothing.
 *   - An AF_ISO_CALLER function returns and throws on the caller's executor. Hop to its
 *     scope before loading the results of either. All others return wherever they are.
 *   - So after awaiting an AF_ISO_CALLER callee that was given the current isolation, do
 *     not call af_iso_left. After every other await, do, also when it threw.
 *   - An async @isolated(any) function hops by itself. Before calling a synchronous one,
 *     hop to a scope of kind AF_ISO_FUNCTION.
 * where follows straight-line code only. At a block that is reached by jumps, set
 * where.on to a scope if every way in agrees on it, and call af_iso_left otherwise. */
typedef struct {
    AfIso iso;
    AfMem actor;            /* the (any Actor)?, for AF_ISO_CALLER with its raw tag bits */
    AfMem executor;         /* an executor pair for af_hop */
    bool open, has_value;
} AfIsoScope;

typedef struct {
    const AfIsoScope *on;   /* code certainly runs on this scope's executor, or NULL */
} AfIsoWhere;

/* Find the actor and its executor. Does not suspend. value is read once, here. The scope
 * owns the shared instance of a global actor. Any other actor is borrowed and has to stay
 * alive until the last hop to the scope. The code must dominate all uses of the scope.
 * with_value also prepares the (any Actor)? that af_iso_pass and af_iso_scope_value need. */
void af_iso_open(AfFunc *f, AfIsoWhere *where, AfIsoScope *scope, AfIso iso, bool with_value);
/* Continue on the scope's executor. Suspends, unless where proves that it is needless. */
void af_iso_hop(AfFunc *f, AfIsoWhere *where, const AfIsoScope *scope);
/* Forget where we are. Emits nothing. */
void af_iso_left(AfIsoWhere *where);
/* Release what the scope owns. Emit it on every path. Does not suspend or hop. The scope
 * stays usable for emission on other paths. */
void af_iso_close(AfFunc *f, const AfIsoScope *scope);

/* Load the scope's isolation into reg and reg + 1, borrowed, for a callee. Clobbers only
 * those two, so it can stand between af_call_begin and af_call_end. implicit selects the
 * leading parameter of an AF_ISO_CALLER callee. It comes after indirect results and
 * before all other arguments. Without implicit it is an ordinary (any Actor)?, such as
 * an isolated parameter that defaults to #isolation. */
void af_iso_pass(AfFunc *f, const AfIsoScope *scope, int reg, bool implicit);
/* #isolation inside the scope. Initializes out with an owned (any Actor)?. */
void af_iso_scope_value(AfFunc *f, const AfIsoScope *scope, AfMem out);

/* try await MainActor.run { body }. body is a borrowed thick
 * @MainActor () throws -> T with an indirect result (in x8). out receives T, or T's
 * address is stored at out when result.abi is NULL. x20 is the owned error or zero, and out
 * is initialized only without an error. Suspends and may return on any executor, so
 * af_iso_left follows. body and out are context slots. */
void af_iso_main_run(AfFunc *f, AfMem body, AfType result, AfMem out);

/* ---- Synchronous and async code ---- */

/* Where a check stands in the source, as in #fileID and #line. */
typedef struct {
    const char *file;       /* UTF-8, copied into the object */
    uint32_t line;
} AfIsoSource;

/* Store the executor pair of iso at executor and its actor at actor (16 bytes each, may
 * not overlap value). For AF_ISO_GLOBAL the actor is owned: af_iso_release it when the
 * executor is no longer needed. For all others it is borrowed and the call does nothing. */
void af_iso_executor(MeBuilder *m, int text, AfIso iso, AfMem actor, AfMem executor);
void af_iso_release(MeBuilder *m, int text, AfIso iso, AfMem actor);

/* #isolation, or the isolation property of an AF_ISO_FUNCTION. Initializes out with an
 * owned (any Actor)?. The context of a new @isolated(any) closure starts with this pair,
 * right after the 16-byte heap header and before the captures. */
void af_iso_value(MeBuilder *m, int text, AfIso iso, AfMem out);

/* The dynamic check that Swift 6 mode puts at the start of synchronous isolated code that
 * unchecked callers can reach: closures passed to preconcurrency functions, witnesses of
 * preconcurrency conformances and isolated deinits. Stops the program when the current
 * executor is another one. Emits nothing for AF_ISO_NONE. */
#define AF_ISO_CHECK_SCRATCH 32u    /* bytes, 8-byte aligned, dead afterwards */
void af_iso_check(AfModule *a, AfIso iso, AfIsoSource source, AfMem scratch);

/* preconditionIsolated, or assertIsolated when debug_only is set. As in swiftc's code the
 * library decides whether an assertIsolated checks anything, at every -O level. message is a
 * borrowed thick () -> String, or NULL for an empty one. iso is AF_ISO_GLOBAL, _ACTOR or _ANY. */
#define AF_ISO_ASSUME_SCRATCH 32u   /* bytes, 8-byte aligned, dead afterwards */
void af_iso_precondition(AfModule *a, AfIso iso, bool debug_only, const AfMem *message,
                         AfIsoSource source, AfMem scratch);

/* try actor.assumeIsolated { body }, for AF_ISO_ACTOR, AF_ISO_ANY and AF_ISO_GLOBAL. body is a
 * borrowed thick function with an indirect result in x8. It receives the actor in x0, except
 * for the main actor, whose static MainActor.assumeIsolated passes nothing. The result
 * convention is that of af_iso_main_run, with the error or zero in x21. */
void af_iso_assume(AfModule *a, AfIso iso, AfMem body, AfType result, AfMem out,
                   AfIsoSource source, AfMem scratch);

/* The whole deallocating deinit (...fD) of a class with an isolated deinit. It transfers the
 * dying object in x20 to work, the isolated deallocating deinit (...fZ): at once when
 * already on the actor, otherwise in a new job. work is an ordinary function that takes
 * the object in x0. It starts with af_iso_check, runs the deinit body, destroys the fields and
 * frees the object. For an actor's own deinit iso is AF_ISO_ACTOR and value is ignored.
 * No async function may be open. The runtime entry needs a deployment target of
 * macOS 15.4 or iOS 18.4. The caller checks that. */
void af_iso_deinit(AfModule *a, const char *symbol, AfLinkage linkage, AfIso iso, const char *work);

#ifdef __cplusplus
}
#endif
#endif
