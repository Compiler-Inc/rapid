/*
 * lw_isolation.h: what other files need from the isolation of a function besides lw_hop and lw_hop_back. The functions
 * for other packages are proposed for lw.h (REVIEW_BUILDERS.md, P23); their lines go when they are there.
 */
#ifndef RAPIDC_ONE_LW_ISOLATION_H
#define RAPIDC_ONE_LW_ISOLATION_H

#include "lw.h"

/* The value of an `async let`: waits for the child, then looks at its part of the result. `load` has a VAR as its
 * place, whose LwVar has both `value`, the token of the child, and `addr`. For lw_expr_load (P19). */
bool lw_async_let_read(LwFn *f, const TtExpr *load, LwWant want, LwVal *out);
bool lw_is_async_let(LwFn *f, const Dcl *var);
/* `async_Main` and the `main` that starts it, for a @main type whose main function is async. For lw_main (P22). */
bool lw_async_main(IrModule *m, const Dcl *type);
/* The same for a main file whose statements wait. `statement` lowers one of them. */
typedef bool LwTopStatement(LwFn *f, const TtStmt *s);
bool lw_async_script(IrModule *m, const TtBody *top, LwTopStatement *statement);
/* The operand of a hop to `iso`, valid until the scope ends. `actor`: for SELF and PARAM the actor, for ERASED the
 * function value that knows it. NULL after a refusal. */
IrValue *lw_actor_of(LwFn *f, DclIso iso, IrValue *actor);
/* Stops the program if the function does not run on the actor `iso` says. For code that others enter without knowing
 * about the isolation: @objc thunks (P24), witness thunks and closures (P18), deinits (P22). `loc`: the
 * line it reports. Isolated deinits check in both language modes, all other code only in mode 6: the caller
 * decides. */
bool lw_check_executor(LwFn *f, DclIso iso, IrValue *actor, SrcLoc loc);
/* The same for the isolation of the function itself, at its start. */
bool lw_check_own_executor(LwFn *f, SrcLoc loc);
/* The getter of `unownedExecutor` in an actor that does not write one: nothing else gives it a body.
 * For lw_file (P22). */
bool lw_is_default_executor(OneCx *cx, const Dcl *var);
bool lw_default_executor(IrModule *m, const Dcl *var);

#endif /* RAPIDC_ONE_LW_ISOLATION_H */
