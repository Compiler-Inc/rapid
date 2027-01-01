/*
 * lw_builtin_task.c: the functions of the Builtin module that wait. withCheckedContinuation and its like are library
 * functions around these two.
 */
#include "lw.h"

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_STRUCTURED, f->b.loc, "%s", what);
}

/* The body gets the continuation and runs at once; then the task waits until somebody resumes it, perhaps already
 * done. */
static IrValue *run_body(LwFn *f, const TtExpr *body, IrValue *memory, uint32_t flags) {
    LwVal func;
    if (!lw_expr(f, body, lw_want(LW_BORROWED), &func)) return NULL;
    const IrSig *sig = func.v && ty_is(func.v->ty, TY_LFUNC) ? func.v->ty->as.lfunc : NULL;
    if (!sig || sig->param_count != 1 || sig->result_count || sig->error || sig->async) {
        refuse(f, ONE_WHY_UNKNOWN, "the function that gets a continuation has another form");
        return NULL;
    }
    const IrAttrs at = {.ty = memory->ty, .flags = flags};
    IrValue *continuation = irb_inst(&f->b, IR_GET_CONTINUATION_OP, &memory, 1, &at, NULL, 0)->results[0];
    irb_apply(&f->b, func.v, NULL, &continuation, 1, 0);
    return continuation;
}

static void await(LwFn *f, IrValue *continuation, uint32_t flags) {
    IrBlock *resume = irb_block(&f->b), *failed = flags & IR_F_THROWS ? irb_block(&f->b) : NULL;
    const Dcl *proto = failed ? dcl_known(f->cx, DCL_K_ERROR) : NULL;
    if (failed && !proto) { refuse(f, ONE_WHY_UNKNOWN, "the protocol Error is not known"); return; }
    const Ty *error = failed ? lw_type(f, ty_exist(f->cx, &proto, 1, NULL, false, NULL, 0)) : NULL;
    IrValue *thrown = failed ? irb_param(&f->b, failed, error, false, IR_OWNED) : NULL;
    IrSucc succs[2] = {{resume, 1, 0}, {failed, 1, 0}};
    const IrAttrs at = {.flags = flags, .succs = succs, .succ_count = failed ? 2 : 1};
    irb_inst(&f->b, IR_AWAIT_CONTINUATION_OP, &continuation, 1, &at, NULL, 0);
    if (failed) {
        LwScope scope = lw_scope(f);
        irb_at(&f->b, failed);
        lw_hop_back(f);
        lw_throw(f, lw_own(f, thrown), error);
        lw_end_scope(f, scope);
    }
    irb_at(&f->b, resume);
    lw_hop_back(f);
}

/* The result lies in memory as a T without anything known about it, since whoever resumes knows no more. */
static bool with_continuation(LwFn *f, const TtExpr *e, uint32_t flags, LwWant want, LwVal *out) {
    if (e->as.builtin.arg_count != 1) return refuse(f, ONE_WHY_BUG, "a continuation is given to one function");
    const Ty *stored = tl_lower(f->cx, e->ty, tl_opaque()), *wanted = tl_lower(f->cx, e->ty, want.pattern);
    bool in_place = want.use == LW_INTO && stored == wanted;
    if (!irb_reachable(&f->b)) { *out = lw_plain(NULL); return true; }
    IrValue *memory = in_place ? want.into : lw_temp(f, stored);
    IrValue *continuation = run_body(f, e->as.builtin.args[0], memory, flags);
    if (!continuation) return false;
    await(f, continuation, flags);
    *out = lw_plain(NULL);
    if (in_place) return true;
    LwVal value = lw_own(f, memory);
    if (stored != wanted) value = lw_reabstract(f, value, e->ty, tl_opaque(), want.pattern);
    *out = lw_finish(f, value, want);
    return true;
}

bool lw_builtin_UNSAFE_CONT(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return with_continuation(f, e, 0, want, out);
}
bool lw_builtin_UNSAFE_THROW_CONT(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return with_continuation(f, e, IR_F_THROWS, want, out);
}
