/*
 * lw_cleanup.c: the ordinary cleanups. The list of open ones is in lw_core.c.
 * A cleanup that has nothing to do is not made: index 0.
 */
#include "lw.h"

static void run_destroy(LwFn *f, void *v, bool on_error) { (void)on_error; irb_destroy(&f->b, v); }
static void run_destroy_addr(LwFn *f, void *v, bool on_error) { (void)on_error; irb_destroy_addr(&f->b, v); }
static void run_end_borrow(LwFn *f, void *v, bool on_error) { (void)on_error; irb_end_borrow(&f->b, v); }
static void run_end_access(LwFn *f, void *v, bool on_error) { (void)on_error; irb_end_access(&f->b, v); }

/* A pack precedes its elements on the stack. If a read keeps their memory,
 * the pack must wait for the same scope to end. */
static void run_dealloc(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    IrValue *v = data;
    if (v->def && v->def->op == IR_ALLOC_PACK_OP) irb_inst(&f->b, IR_DEALLOC_PACK_OP, &v, 1, NULL, NULL, 0);
    else irb_dealloc_stack(&f->b, v);
}

bool lw_frees_stack(LwCleanupFn run) { return run == run_dealloc; }
bool lw_ends_access(LwCleanupFn run) { return run == run_end_access; }
bool lw_ends_value(LwCleanupFn run) { return run == run_destroy || run == run_end_borrow; }
/* The context of a closure on the stack is freed in the same way, but it is a value, and borrows others. */
bool lw_ends_memory(LwCleanupFn run, const void *data) {
    return run == run_destroy_addr || (run == run_dealloc && ((const IrValue *)data)->is_addr);
}

static const LwCleanup none = {0};

LwCleanup lw_push_destroy(LwFn *f, IrValue *owned) {
    return owned->own == IR_NONE ? none : lw_push_cleanup(f, run_destroy, owned);
}

LwCleanup lw_push_destroy_addr(LwFn *f, IrValue *addr) {
    TlClass c = lw_class(f, addr->ty);
    if (!c.known) {
        lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "it is not known whether a type is trivial");
        return none;
    }
    return c.trivial ? none : lw_push_cleanup(f, run_destroy_addr, addr);
}

LwCleanup lw_push_dealloc(LwFn *f, IrValue *stack) { return lw_push_cleanup(f, run_dealloc, stack); }

LwCleanup lw_push_end_borrow(LwFn *f, IrValue *borrow) {
    const bool is_store_borrow = borrow->def && borrow->def->op == IR_STORE_BORROW_OP;
    return borrow->own == IR_NONE && !is_store_borrow ? none : lw_push_cleanup(f, run_end_borrow, borrow);
}

LwCleanup lw_push_end_access(LwFn *f, IrValue *access) { return lw_push_cleanup(f, run_end_access, access); }
