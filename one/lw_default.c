/*
 * lw_default.c: default arguments that a call takes from the module that declares the function.
 */
#include "lw.h"

bool lw_expr_default_arg(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TlFuncRef ref = {.decl = e->as.default_arg.func, .entry = TL_ENTRY_DEFAULT_ARG, .index = e->as.default_arg.param};
    IrFunc *func = lw_func(f, ref);
    if (!func) return false;
    const LwCallee callee = {
        .func = irb_func_ref(&f->b, func), .sig = func->sig, .subs = func->sig->generics ? e->as.default_arg.subs : NULL
    };
    return lw_apply(f, &callee, NULL, 0, NULL, false, e->ty, want, out);
}
