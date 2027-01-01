/*
 * lw_whole.h: shared by the files that make whole functions out of declarations: lw_file.c, lw_init.c,
 * lw_implicit_init.c, lw_deinit.c, lw_global.c, lw_main.c. Nobody else includes it.
 */
#ifndef RAPIDC_ONE_LW_WHOLE_H
#define RAPIDC_ONE_LW_WHOLE_H

#include "lw.h"

/* Written by others, not declared in lw.h and dcl.h yet; these lines go when they are. */
bool lw_bind_params(LwFn *f, const TtBody *body);
bool lw_unexpected_nil(LwFn *f, SrcLoc loc, bool is_implicit);
bool lw_is_shared(LwFn *f, const Dcl *decl);
uint32_t lw_slot_count(const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t at);
bool lw_spread(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out);
bool dcl_starts_out_set(const Dcl *var, bool *by_nil);
bool dcl_is_lazy_storage(const Dcl *field);
StrView dcl_member_label(const Dcl *field);
bool dcl_init_traps(const Dcl *d);
bool lw_file_id(LwFn *f, StrView *out);
bool lw_library_literal(LwFn *f, TtExprKind kind, StrView text, DclKnown type, LwWant want, LwVal *out);

/* What lw_core.c and lw_call.c ask of an init or deinit; REVIEW_BUILDERS.md, P22. */
bool lw_init_return(LwFn *f, const TtStmt *s);                       /* `return` and `return nil` */
bool lw_init_call(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);  /* self.init and super.init */
bool lw_init_self(LwFn *f, const Ty *formal, LwVal *out);            /* the object for super.init, after the arguments */
/* The base of a super.init that lw_init_call has prepared: a placeholder with this number, which no body uses. */
#define LW_LATE_SELF 0u

/* ---- lw_file.c ---- */

/* Starts the function `ref` under its symbol, linkage and signature. NULL after a refusal. */
LwFn *wf_open(IrModule *m, TlFuncRef ref, const GenSig *generics, SrcLoc loc, SrcLoc end);
/* Calls `ref` without dispatch. `args`: one for each parameter of its signature, without the caller's isolation. */
bool wf_call(LwFn *f, TlFuncRef ref, const Substs *subs, LwVal *args, uint32_t count, const Ty *result, LwWant want,
             LwVal *out);
/* The parameters of the function itself for wf_call, without the caller's isolation. */
LwVal *wf_params(LwFn *f, uint32_t *count);
/* A parameter that no source shows. */
const Dcl *wf_param(OneCx *cx, const Dcl *owner, const char *name, const Ty *type);
/* A body that returns `value`, or nil for NULL. */
TtBody *wf_value_body(IrModule *m, const Dcl *decl, const AstExpr *value, const Ty *type);
const Dcl *wf_optional_case(LwFn *f, bool some);
/* A first value for a stored property or global; `addr` may hold a weak or unowned reference. */
void wf_store_first(LwFn *f, LwVal v, IrValue *addr);

/* ---- lw_init.c ---- */

bool wf_run_deinit(LwFn *f, const TtBody *body);

/* ---- lw_implicit_init.c ---- */

/* Whether a stored property has a function for its initial value. False: not known, refused. */
bool wf_has_initial(OneCx *cx, const Dcl *field, bool *out);
/* Calls that function, for a property of `instance`. */
bool wf_initial(LwFn *f, const Dcl *field, const Ty *instance, LwWant want, LwVal *out);
/* Sets all properties that have one, in the order of the source, except those that `init` leaves out. `self`: object or
 * address. */
bool wf_set_initials(LwFn *f, const Dcl *init, const Dcl *type, IrValue *self);
bool wf_stored_init(IrModule *m, const Dcl *field);

/* ---- lw_global.c ---- */

/* The memory of a global that this file defines. NULL after a refusal. */
IrGlobal *wf_storage(IrModule *m, const Dcl *var);
/* Evaluates `value` and gives each variable of the pattern its part. */
bool wf_set_globals(LwFn *f, const TtPat *pat, const Dcl *const *vars, IrValue *const *addrs, uint32_t count,
                    const TtExpr *value);

/* The actor that `iso` names, valid until the scope ends; asked of P23, a weak refusal until then. */
IrValue *lw_actor_of(LwFn *f, DclIso iso, IrValue *self);
/* Of P23 and P19, with weak refusals in lw_file.c until they are there: the getter of `unownedExecutor` that nobody wrote,
 * and the body of an init accessor. */
bool lw_is_default_executor(OneCx *cx, const Dcl *var);
bool lw_default_executor(IrModule *m, const Dcl *var);
bool lw_init_accessor(IrModule *m, const TtBody *body);

#endif /* RAPIDC_ONE_LW_WHOLE_H */
