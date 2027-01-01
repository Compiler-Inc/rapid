/*
 * lw_backdeploy.c: library functions marked `@backDeployed(before: V)`. The library exports them from version V on; for
 * older systems a client contains a copy of the body. Calls go to a thunk that asks for the version and calls one of the
 * two. Thunk and copy are shared hidden functions: every object that needs them has them, and the linker keeps one.
 *
 * dcl_reach says DCL_BACK_DEPLOY only while the deployment target is below V; else the symbol is called directly.
 */
#include "lw.h"
#include "tq.h"

/* Proposed for lw.h, dcl.h and sym.h; declared here until they are there. */
IrValue *lw_os_at_least(LwFn *f, uint32_t version);
uint32_t dcl_back_deployed(OneCx *cx, const Dcl *func);
const char *sym_back_deploy_copy(OneCx *cx, const Dcl *func);

static bool refuse(OneCx *cx, OneWhy why, SrcLoc loc, const char *text) {
    return one_refuse(cx, ONE_LOWER, why, ONE_CAP_AVAILABILITY, loc, "%s", text);
}

/* The function itself, as the library exports it. */
static TlFuncRef entry_of(const Dcl *func) {
    return (TlFuncRef){.decl = func, .entry = func->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF};
}

/* ---- The thunk ---- */

typedef struct Thunk {
    LwFn *f;
    const IrSig *sig;            /* of all three functions */
    const Substs *subs;          /* our own generic parameters, handed on */
    IrBlock *done, *failed, *unwound;
} Thunk;

static IrOwn own_of_result(IrConv conv) { return conv == IR_OUT_TRIVIAL ? IR_NONE : IR_OWNED; }

static uint32_t direct_results(const Thunk *t, IrB *b, IrBlock *block) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < t->sig->result_count; i++) {
        const IrSlotTy *slot = &t->sig->results[i];
        if (ir_conv_is_addr(slot->conv)) continue;
        irb_param(b, block, slot->ty, false, own_of_result(slot->conv));
        count++;
    }
    return count;
}

/* The caller gets what the callee yields. The callee is run to its end even if the caller leaves because of an error: that
 * is what the thunks of the stock compiler do. */
static void yield_through(Thunk *t, IrValue *const *operands, uint32_t count) {
    IrB *b = &t->f->b;
    const IrInst *call = irb_inst(b, IR_BEGIN_APPLY_OP, operands, count, &(IrAttrs){.subs = t->subs}, NULL, 0);
    const uint32_t yields = t->sig->yield_count;
    if (call->result_count <= yields) return;                /* refused by the builder */
    IrValue *token = call->results[yields];
    IrSucc ways[2] = {{.block = irb_block(b), .first = yields}, {.block = irb_block(b), .first = yields}};
    irb_inst(b, IR_YIELD_OP, call->results, yields, &(IrAttrs){.succs = ways, .succ_count = 2}, NULL, 0);
    IrBlock *const next[2] = {t->done, t->unwound};
    for (uint32_t i = 0; i < 2; i++) {
        irb_at(b, ways[i].block);
        irb_inst(b, IR_END_APPLY_OP, &token, 1, NULL, NULL, 0);
        irb_br(b, next[i], NULL, 0);
    }
}

/* All three have one signature, so that the parameters of the entry block are the arguments, as they are. */
static void call_through(Thunk *t, IrFunc *callee) {
    LwFn *f = t->f;
    IrB *b = &f->b;
    const IrBlock *entry = f->func->blocks.items[0];
    const uint32_t count = entry->params.count + 1;
    IrValue **operands = ONE_NEW_N(f->cx->arena, IrValue *, count);
    operands[0] = irb_func_ref(b, callee);
    for (uint32_t i = 1; i < count; i++) operands[i] = entry->params.items[i - 1];

    const uint32_t flags = t->sig->async ? IR_F_AWAIT : 0u;
    if (t->sig->coro != IR_CORO_NONE) {
        yield_through(t, operands, count);
    } else if (t->sig->error) {
        IrBlock *normal = irb_block(b), *error = irb_block(b);
        direct_results(t, b, normal);
        irb_param(b, error, t->sig->error->ty, false, IR_OWNED);
        irb_try_apply(b, operands[0], t->subs, operands + 1, count - 1, flags, normal, error);
        irb_at(b, error);
        irb_br(b, t->failed, error->params.items, 1);
        irb_at(b, normal);
        irb_br(b, t->done, normal->params.items, normal->params.count);
    } else {
        const IrAttrs at = {.subs = t->subs, .flags = flags};
        const IrInst *call = irb_inst(b, IR_APPLY_OP, operands, count, &at, NULL, 0);
        irb_br(b, t->done, call->results, call->result_count);
    }
}

static void write_exits(Thunk *t) {
    IrB *b = &t->f->b;
    irb_at(b, t->done);
    irb_return_all(b, t->done->params.items, t->done->params.count);
    if (t->failed) {
        irb_at(b, t->failed);
        irb_throw(b, t->failed->params.items[0]);
    }
    if (t->unwound) {
        irb_at(b, t->unwound);
        irb_inst(b, IR_UNWIND_OP, NULL, 0, NULL, NULL, 0);
    }
}

static void write_thunk(Thunk *t, uint32_t version, IrFunc *library, IrFunc *copy) {
    IrB *b = &t->f->b;
    IrValue *is_there = lw_os_at_least(t->f, version);
    if (!is_there) return;
    IrBlock *older = irb_block(b), *newer = irb_block(b);
    t->done = irb_block(b);
    direct_results(t, b, t->done);
    if (t->sig->error) {
        t->failed = irb_block(b);
        irb_param(b, t->failed, t->sig->error->ty, false, IR_OWNED);
    }
    if (t->sig->coro != IR_CORO_NONE) t->unwound = irb_block(b);
    irb_cond_br(b, is_there, newer, older);
    irb_at(b, older);
    call_through(t, copy);
    irb_at(b, newer);
    call_through(t, library);
    write_exits(t);
}

static bool lw_back_deploy_thunk(IrModule *m, const Dcl *func, const char *symbol, SrcLoc loc) {
    OneCx *cx = m->cx;
    const uint32_t version = dcl_back_deployed(cx, func);
    const char *library = sym_func(cx, entry_of(func)), *copy = sym_back_deploy_copy(cx, func);
    const IrSig *sig = tl_sig_of(cx, entry_of(func));
    const GenSig *generics;
    if (!version) return refuse(cx, ONE_WHY_UNKNOWN, loc, "the version from which a library has a function is not known");
    if (!library || !copy) return refuse(cx, ONE_WHY_UNKNOWN, loc, "the symbols of a back-deployed function are not known");
    if (!sig || !dcl_sig(cx, func, &generics)) {
        return refuse(cx, ONE_WHY_UNKNOWN, loc, "the signature of a back-deployed function is not known");
    }
    if (sig->error && !ty_is(sig->error->ty, TY_EXIST)) {
        return refuse(cx, ONE_WHY_UNSUPPORTED, loc, "a back-deployed function with a typed error, which no library can have");
    }
    IrFunc *thunk = ir_func(m, symbol, IR_SHARED, sig, func);
    IrFunc *there = ir_func(m, library, IR_EXTERNAL_WEAK, sig, func), *here = ir_func(m, copy, IR_SHARED, sig, func);
    if (!thunk || !there || !here) return false;
    thunk->linkage = IR_SHARED;
    thunk->generics = generics;
    thunk->loc = thunk->end = loc;
    thunk->is_thunk = true;
    Thunk t = {.f = lw_begin(m, thunk, loc), .sig = sig, .subs = generics ? ty_substs_identity(cx, generics) : NULL};
    if (t.f->b.block) write_thunk(&t, version, there, here);
    return lw_end(t.f);
}

/* ---- The copy ---- */

static bool lw_back_deploy_copy(IrModule *m, const Dcl *func, TtBody *body, SrcLoc loc) {
    OneCx *cx = m->cx;
    const char *symbol = sym_back_deploy_copy(cx, func);
    if (!symbol) return refuse(cx, ONE_WHY_UNKNOWN, loc, "the symbols of a back-deployed function are not known");
    if (func->kind == DCL_INIT) return refuse(cx, ONE_WHY_TODO, loc, "the copied body of a back-deployed init");
    body->symbol = symbol;
    if (!lw_body(m, body, entry_of(func))) return false;
    IrFunc *made = ir_find_func(m, symbol);
    if (!made || made->is_declaration) return refuse(cx, ONE_WHY_BUG, loc, "a copied body has got another symbol");
    made->linkage = IR_SHARED;                               /* the library's own function is the exported one */
    return true;
}

static bool copy_from_interface(IrModule *m, const Dcl *func, SrcLoc loc) {
    OneCx *cx = m->cx;
    if (!one_use(cx, ONE_LOWER, ONE_CAP_CLIENT_BODIES, loc)) return false;      /* the queue has noted AVAILABILITY */
    if (func->kind == DCL_ACCESSOR && (func->flags & DCL_F_IMPLICIT)) {
        return refuse(cx, ONE_WHY_TODO, loc, "an accessor that a back-deployed property has without writing it");
    }
    if (!(func->flags & DCL_F_INLINABLE)) return refuse(cx, ONE_WHY_UNKNOWN, loc, "the interface has no body for it");
    const TqApi *tq = tq_check_body(cx, func);
    TtBody *body = tq ? tt_build_body(cx, tq, func) : NULL;
    return body && !body->refused && tt_verify_body(cx, body) && lw_back_deploy_copy(m, func, body, loc);
}

bool lw_make_back_deploy(IrModule *m, RqItem *item) {
    OneCx *cx = m->cx;
    const Dcl *func = item->key.decl;
    const uint32_t mark = one_mark(cx);
    bool ok = lw_back_deploy_thunk(m, func, item->symbol, item->loc);
    ok = copy_from_interface(m, func, item->loc) && ok;
    if (ok) return true;
    /* One line that names the function, as for the bodies that lw_library.c compiles. */
    const OneWhy why = one_clean_since(cx, mark) ? ONE_WHY_BUG : cx->refusals.items[mark].why;
    return one_refuse(cx, ONE_LOWER, why, ONE_CAP_AVAILABILITY, item->loc, "back-deployed body %s", dcl_full_name(cx, func));
}
