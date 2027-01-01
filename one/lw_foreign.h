/*
 * lw_foreign.h: calls to C and Objective-C and back. Private to lowering: the files of this topic share it, and the
 * first part is for calls (lw_call.c), places (lw_place.c), inits and function conversions.
 *
 *   lw_foreign.c      calls of C functions, methods, blocks; error parameters; completion handlers awaited; C globals
 *   lw_bridge.c       a value as Swift holds it and as Objective-C does
 *   lw_pointer.c      `&x`, arrays and strings as pointers
 *   lw_block.c        closures as blocks and C functions, blocks as closures
 *   lw_selector.c     selectors, methods as function values, requirements that may be missing
 *   lw_objc_thunk.c   Swift functions that Objective-C calls
 */
#ifndef RAPIDC_ONE_LW_FOREIGN_H
#define RAPIDC_ONE_LW_FOREIGN_H

#include "lw.h"

/* ---- For the rest of lowering ---- */

/* Whether a call goes to C or Objective-C. Then lw_call_foreign does all of it: receiver, arguments, hop, errors. */
bool lw_is_foreign_ref(LwFn *f, const TtRef *ref);
bool lw_is_foreign_call(LwFn *f, const TtCall *c);
bool lw_call_foreign(LwFn *f, const TtExpr *call, LwWant want, LwVal *out);

/* The same with Swift values that are there already, one for each parameter of ref->decl, self last: accessors, thunks,
 * super.init. `self` of an init that does not allocate is consumed, and the result is the new self. */
typedef struct LwForeignCall {
    const TtRef *ref;
    const TtHop *hop;            /* NULL: none */
    bool can_throw;
    const Ty *result;            /* formal */
} LwForeignCall;
bool lw_apply_foreign(LwFn *f, const LwForeignCall *call, LwVal *args, uint32_t count, LwWant want, LwVal *out);

/* A variable or constant of a header. Its memory holds a value of the type that C has: a string constant an NSString. */
bool lw_c_global_read(LwFn *f, const Dcl *var, LwWant want, LwVal *out);
bool lw_c_global_write(LwFn *f, const Dcl *var, LwVal value);

/* Function values of another representation: closure to block or C function and back. `to` is lowered. */
LwVal lw_function_as(LwFn *f, LwVal v, const Ty *to);
/* The function that is the whole value of `e`, a closure without captures or the name of a function, for values that are
 * written into the object. NULL: there is none, or it was refused. */
IrFunc *lw_constant_function(IrModule *m, const TtExpr *e);

/* `o.m` or a C function as a function value of type `formal`; `self` is empty for a C function. The base of `ref` is not
 * looked at. */
bool lw_foreign_value(LwFn *f, const TtRef *ref, LwVal self, const Ty *formal, LwWant want, LwVal *out);

/* `o.m` where m may be missing: an optional requirement, or any member of an AnyObject. `ref`: the method or getter, whose
 * base is not looked at; `formal`: the type of the whole, Optional. A method becomes a closure that keeps `self`. */
bool lw_optional_member(LwFn *f, const TtRef *ref, LwVal self, const Ty *formal, LwWant want, LwVal *out);

/* `&x` as a pointer is opened like an inout argument: found in the order of the arguments, opened when all are there. */
bool lw_is_late_pointer(const TtExpr *arg);
LwPlace *lw_late_pointer_place(LwFn *f, const TtExpr *arg);
bool lw_late_pointer_open(LwFn *f, const TtExpr *arg, LwPlace *place, LwVal *out);


/* ---- Among these files ---- */

#define fr_refuse(f, why, ...) lw_refuse(f, ONE_WHY_##why, ONE_CAP_OBJC_CALLS, (f)->b.loc, __VA_ARGS__)

/* Between lowered types; where they are equal the value itself. An empty value with a refusal, or `undef` where the code
 * cannot be reached. The arguments of a refusal are given by the callee, so callers only test lw_failed. */
LwVal lw_to_objc(LwFn *f, LwVal v, const Ty *to);
LwVal lw_from_objc(LwFn *f, LwVal v, const Ty *to);
static inline bool lw_failed(LwVal v, const Ty *to) { return !v.v || v.v->ty != to; }

LwVal lw_undef(LwFn *f, const Ty *lowered);
/* The only result of an instruction. */
IrValue *lw_one(LwFn *f, IrOp op, IrValue *const *operands, uint32_t count, IrAttrs at);

/* Structs around structs around one builtin value, as Selector, Int and all pointers are. */
const Ty *lw_core_type(LwFn *f, const Ty *t);                /* NULL after a refusal */
IrValue *lw_wrap_core(LwFn *f, const Ty *t, IrValue *core);

const Ty *lw_known_type(LwFn *f, DclKnown which);            /* a type without arguments; NULL after a refusal */
const Ty *lw_known_generic(LwFn *f, DclKnown which, const Ty *const *args, uint32_t count);
const Ty *lw_any_object(LwFn *f);
const Ty *lw_any_error(LwFn *f);
const Ty *lw_error_pointer(LwFn *f);                         /* Optional<AutoreleasingUnsafeMutablePointer<NSError?>> */
LwVal lw_nserror_to_error(LwFn *f, LwVal error);             /* NSError or NSError?; owned */
LwVal lw_error_to_nserror(LwFn *f, LwVal error);
/* Calls what `conf` has for a requirement that takes only self. The result is owned. */
bool lw_call_witness(LwFn *f, const Conf *conf, DclKnown which, LwVal arg, LwVal *out);

const Dcl *lw_optional_case(LwFn *f, bool some);              /* lw_pattern.c */
LwVal fr_some(LwFn *f, const Ty *optional, LwVal payload);
LwVal fr_none(LwFn *f, const Ty *optional);
/* Takes an Optional apart and consumes it. The builder goes on in `some`; `none` has yet to be written. The payload is
 * ours: the caller gives it to lw_own, in a scope that ends with that branch. */
typedef struct LwOpened { IrBlock *some, *none; IrValue *payload; } LwOpened;
bool lw_open_optional(LwFn *f, LwVal v, LwOpened *out);

LwVal lw_pointer_from_raw(LwFn *f, IrValue *raw, const Ty *pointer);
LwVal lw_raw_of_pointer(LwFn *f, LwVal pointer);
/* For Objective-C to fill `variable`, an object, without retaining what it puts there. The variable gets it when the scope
 * ends. */
LwVal lw_autoreleasing_pointer(LwFn *f, IrValue *variable, const Ty *pointer);

/* Applies `func` to arguments that already are what `sig`, the signature with the types of this call, says. */
LwVal lw_apply_c(LwFn *f, IrValue *func, const IrSig *sig, const Substs *subs, LwVal *args, uint32_t count);

/* A function of C, also one that a header names into a type; an accessor of a property that a header makes of one too. */
bool lw_is_c_function(LwFn *f, const Dcl *d);
/* The function that a reference means, as C or Objective-C calls it. */
TlFuncRef lw_foreign_entry(LwFn *f, const TtRef *ref);
/* Where the error pointer, the completion handler and the receiver stand among the parameters of a signature. */
typedef struct LwForeignShape {
    const IrSig *sig;            /* as declared */
    uint32_t error_at, handler_at, self_at;                  /* UINT32_MAX: none */
    bool is_c;                   /* found by its symbol; self, if it has one, is a parameter like the others */
} LwForeignShape;
bool lw_foreign_shape(LwFn *f, TlFuncRef func, LwForeignShape *out);
/* The way out of a call that failed: gives the NSError, or nil, that Objective-C left in `memory`. */
void lw_throw_nserror(LwFn *f, IrValue *memory);

/* A C function made here for a block: `sig` with the storage as its first parameter. */
const IrSig *lw_invoke_sig(OneCx *cx, const Ty *storage, const IrSig *block);
/* The storage of a block in this function until the scope ends, with `capture` in it; the value is the block itself. */
IrValue *lw_stack_block(LwFn *f, LwVal capture, const IrSig *block, IrFunc *invoke);
/* A parameter of a function that C calls, to keep: it is ours, and a block is copied to the heap. */
LwVal lw_taken_param(LwFn *f, uint32_t index);

/* A new C function for one place in `f`. NULL after a refusal. */
IrFunc *lw_helper(LwFn *f, const char *what, const IrSig *sig);

/* rec_objc_name.c. NULL: not known. */
const char *objc_selector(OneCx *cx, const Dcl *func);

#endif /* RAPIDC_ONE_LW_FOREIGN_H */
