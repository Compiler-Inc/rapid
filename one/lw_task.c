/*
 * lw_task.c: `async let`. The child runs the closure of the statement and writes its result into a buffer on the stack
 * of the parent. Each use waits for the child, which costs nothing from the second one on, and copies the value out.
 * When the scope is left, on whatever way, the child is cancelled, awaited, and its result destroyed.
 */
#include "lw_isolation.h"

static bool refuse(LwFn *f, OneWhy why, SrcLoc loc, const char *what) {
    return lw_refuse(f, why, ONE_CAP_STRUCTURED, loc, "%s", what);
}

static const Ty *any_error(LwFn *f) {
    const Dcl *proto = dcl_known(f->cx, DCL_K_ERROR);
    if (!proto) refuse(f, ONE_WHY_UNKNOWN, f->b.loc, "the protocol Error is not known");
    return proto ? ty_exist(f->cx, &proto, 1, NULL, false, NULL, 0) : NULL;
}

/* ---- The child ---- */

/* The runtime starts every child as `() async throws -> sending T`, with T as unknown as can be. Mode 5 leaves
 * `sending` out. */
static bool operation(LwFn *f, TtExpr *closure, const Ty *result, LwVal *out) {
    const Ty *error = any_error(f);
    if (!error) return false;
    const TyFunc as_called = {.result = result, .thrown = error, .async = true, .escaping = true,
                              .sendable = closure->ty->as.func.sendable,
                              .sending_result = f->cx->options->language_mode >= 6};
    TtExpr *converted = tt_convert(f->cx, closure, ty_func(f->cx, &as_called), f->sig, false);
    if (!converted) return false;
    LwWant want = lw_want(LW_OWNED);
    want.pattern = tl_opaque();
    if (!lw_expr(f, converted, want, out)) return false;
    const IrSig *sig = out->v && ty_is(out->v->ty, TY_LFUNC) ? out->v->ty->as.lfunc : NULL;
    bool fits = sig && sig->async && !sig->param_count && sig->error && sig->result_count == 1 &&
                sig->results[0].conv == IR_INDIRECT_OUT;
    return fits || refuse(f, ONE_WHY_UNKNOWN, closure->loc, "the function of a child task has another form");
}

static void end_child(LwFn *f, void *token, bool on_error) {
    (void)on_error;
    IrValue *child = token;
    irb_inst(&f->b, IR_END_ASYNC_LET_OP, &child, 1, NULL, NULL, 0);
    lw_hop_back(f);
}

/* Each variable knows the child and its own part of the buffer. */
static bool bind_parts(LwFn *f, const TtPat *pat, IrValue *token, IrValue *part) {
    switch (pat->kind) {
    case TT_P_ANY: return true;
    case TT_P_VAR: {
        lw_bind(f, pat->decl, lw_plain(part));
        LwVar *var = lw_var(f, pat->decl);
        if (var) var->value = token;
        return var || refuse(f, ONE_WHY_BUG, pat->loc, "a variable of an async let is not bound");
    }
    case TT_P_TUPLE:
        for (uint32_t i = 0; i < pat->sub_count; i++) {
            if (!bind_parts(f, pat->subs[i], token, irb_elem(&f->b, part, i))) return false;
        }
        return true;
    default: return refuse(f, ONE_WHY_BUG, pat->loc, "a pattern of an async let that may not match");
    }
}

bool lw_stmt_async_let(LwFn *f, const TtStmt *s) {
    TtExpr *closure = s->as.let_var.init;
    if (!closure || !ty_is(closure->ty, TY_FUNC)) {
        return refuse(f, ONE_WHY_BUG, s->loc, "an async let without a closure");
    }
    const Ty *result = closure->ty->as.func.result, *stored = tl_lower(f->cx, result, tl_opaque());
    IrValue *buffer = lw_temp(f, stored);
    LwVal func;
    if (!operation(f, closure, result, &func)) return false;
    IrValue *const operands[2] = {lw_borrowed(f, func), buffer};
    const IrAttrs at = {.ty = stored, .subs = ty_substs_plain(f->cx, &result, 1)};
    IrValue *token = irb_inst(&f->b, IR_START_ASYNC_LET_OP, operands, 2, &at, NULL, 0)->results[0];
    lw_push_cleanup(f, end_child, token);
    return bind_parts(f, s->as.let_var.pat, token, buffer);
}

/* ---- Its value ---- */

bool lw_is_async_let(LwFn *f, const Dcl *decl) {
    const LwVar *var = lw_var(f, decl);
    return var && var->value && var->addr && var->value->def && var->value->def->op == IR_START_ASYNC_LET_OP;
}

static void wait_for(LwFn *f, IrValue *token, bool can_throw) {
    if (!can_throw) {
        irb_inst(&f->b, IR_GET_ASYNC_LET_OP, &token, 1, NULL, NULL, 0);
        lw_hop_back(f);
        return;
    }
    const Ty *formal = any_error(f);
    if (!formal) return;
    const Ty *error = lw_type(f, formal);
    IrBlock *normal = irb_block(&f->b), *failed = irb_block(&f->b);
    IrValue *thrown = irb_param(&f->b, failed, error, false, IR_OWNED);
    IrSucc succs[2] = {{normal, 1, 0}, {failed, 1, 0}};
    irb_inst(&f->b, IR_TRY_GET_ASYNC_LET_OP, &token, 1, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    LwScope scope = lw_scope(f);
    irb_at(&f->b, failed);
    lw_hop_back(f);
    lw_throw(f, lw_own(f, thrown), formal);
    lw_end_scope(f, scope);
    irb_at(&f->b, normal);
    lw_hop_back(f);
}

bool lw_async_let_read(LwFn *f, const TtExpr *load, LwWant want, LwVal *out) {
    const TtExpr *place = load->as.load.place;
    *out = lw_plain(NULL);
    if (place->kind != TT_E_VAR || !lw_is_async_let(f, place->as.ref.decl)) {
        return refuse(f, ONE_WHY_BUG, load->loc, "a read of something that is no async let");
    }
    if (!irb_reachable(&f->b)) return true;
    const LwVar *var = lw_var(f, place->as.ref.decl);
    IrValue *part = var->addr;
    wait_for(f, var->value, load->as.load.can_throw);
    LwVal value = lw_plain(part);
    if (part->ty != tl_lower(f->cx, load->ty, want.pattern)) {
        value = lw_reabstract(f, value, load->ty, tl_opaque(), want.pattern);
    }
    *out = lw_finish(f, value, want);
    return true;
}
