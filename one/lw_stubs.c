/*
 * lw_stubs.c: weak stubs for everything in lw.h (see stub.h). Handlers refuse with the capability of their node.
 */
#include "stub.h"

#include "keypath.h"
#include "lw.h"

static const Ty unknown_ty = {.kind = TY_UNKNOWN, .flags = TY_HAS_UNKNOWN};

#define TODO_AT(f, cap, loc) one_todo((f)->cx, ONE_LOWER, ONE_CAP_##cap, (loc), __func__)

/* ---- One handler for each node, conversion and Builtin function ---- */

#define TT_EXPR(ID, name, cap) \
    STUB(bool, lw_expr_##name, (LwFn *f, const TtExpr *e, LwWant want, LwVal *out)) { return TODO_AT(f, cap, e->loc); }
#define TT_STMT(ID, name, cap) \
    STUB(bool, lw_stmt_##name, (LwFn *f, const TtStmt *s)) { return TODO_AT(f, cap, s->loc); }
#define TT_CONV(ID, name) \
    STUB(bool, lw_conv_##name, (LwFn *f, const TtExpr *e, LwWant want, LwVal *out)) { return TODO_AT(f, BASE, e->loc); }
#include "tt_nodes.def"

#define ONE_BUILTIN(ID, name, operands, results, who, flags) \
    STUB(bool, lw_builtin_##ID, (LwFn *f, const TtExpr *e, LwWant want, LwVal *out)) { \
        return TODO_AT(f, CLIENT_BODIES, e->loc); \
    }
#include "builtins.def"
#undef ONE_BUILTIN

#define TODO(cx) (void)one_todo((cx), ONE_LOWER, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- The core, whole functions, makers of requested functions ---- */

bool lw_open_destroys(IrModule *m, IrFunc *f);
bool lw_open_own_destroy(IrModule *m, IrFunc *f, const Ty *own);
STUB(bool, lw_open_own_destroy, (IrModule *m, IrFunc *f, const Ty *own)) { TODO(m->cx); return false; }
STUB(bool, lw_open_destroys, (IrModule *m, IrFunc *f)) { TODO(m->cx); return false; }
STUB(LwCleanup, lw_push_cleanup, (LwFn *f, LwCleanupFn run, void *data)) { TODO(f->cx); return (LwCleanup){0}; }
STUB(LwCleanup, lw_push_destroy, (LwFn *f, IrValue *owned)) { TODO(f->cx); return (LwCleanup){0}; }
STUB(LwCleanup, lw_push_destroy_addr, (LwFn *f, IrValue *addr)) { TODO(f->cx); return (LwCleanup){0}; }
STUB(LwCleanup, lw_push_dealloc, (LwFn *f, IrValue *stack)) { TODO(f->cx); return (LwCleanup){0}; }
STUB(LwCleanup, lw_push_end_borrow, (LwFn *f, IrValue *borrow)) { TODO(f->cx); return (LwCleanup){0}; }
STUB(LwCleanup, lw_push_end_access, (LwFn *f, IrValue *access)) { TODO(f->cx); return (LwCleanup){0}; }
STUB(void, lw_cleanup_off, (LwFn *f, LwCleanup c)) { TODO(f->cx); }
STUB(void, lw_cleanup_on, (LwFn *f, LwCleanup c)) { TODO(f->cx); }
STUB(LwScope, lw_scope, (LwFn *f)) { TODO(f->cx); return (LwScope){0}; }
STUB(void, lw_end_scope, (LwFn *f, LwScope s)) { TODO(f->cx); }
STUB(void, lw_end_temporaries, (LwFn *f, LwScope s)) { TODO(f->cx); }
STUB(void, lw_bind_split, (LwFn *f, uint32_t hole, LwVal *parts)) { TODO(f->cx); }
STUB(bool, lw_take_part, (LwFn *f, const TtExpr *tuple, uint32_t index, LwVal *out)) { TODO(f->cx); return false; }
STUB(void, lw_keep_memory, (LwFn *f, LwScope s)) { TODO(f->cx); }
STUB(void, lw_end_read, (LwFn *f, LwScope s, const Ty *formal)) { TODO(f->cx); }
STUB(void, lw_end_call, (LwFn *f, LwScope s, const Ty *formal)) { TODO(f->cx); }
STUB(LwLent, lw_lent, (LwFn *f)) { return (LwLent){0}; }
STUB(bool, lw_leaves_lender, (LwFn *f, LwLent before, const Ty *formal)) { return true; }
STUB(void, lw_end_making, (LwFn *f, LwScope s, LwLent before, const Ty *formal)) { TODO(f->cx); }
STUB(void, lw_leave_to, (LwFn *f, LwScope s, bool on_error)) { TODO(f->cx); }
STUB(void, lw_leave_range, (LwFn *f, LwScope from, LwScope to, bool on_error)) { TODO(f->cx); }
STUB(IrValue *, lw_forward, (LwFn *f, LwVal v)) { TODO(f->cx); return NULL; }
STUB(IrValue *, lw_borrowed, (LwFn *f, LwVal v)) { TODO(f->cx); return NULL; }
STUB(LwVal, lw_own, (LwFn *f, IrValue *owned)) { TODO(f->cx); return (LwVal){0}; }
STUB(LwVal, lw_plain, (IrValue *v)) { return (LwVal){0}; }
STUB(LwVal, lw_copy, (LwFn *f, LwVal v)) { TODO(f->cx); return (LwVal){0}; }
STUB(void, lw_put, (LwFn *f, LwVal v, IrValue *into)) { TODO(f->cx); }
STUB(LwVal, lw_finish, (LwFn *f, LwVal v, LwWant want)) { TODO(f->cx); return (LwVal){0}; }
STUB(IrValue *, lw_temp, (LwFn *f, const Ty *lowered)) { TODO(f->cx); return NULL; }
STUB(const Ty *, lw_lowered, (LwFn *f, const Ty *formal, TlPattern pattern)) { TODO(f->cx); return &unknown_ty; }
STUB(LwVal, lw_recast, (LwFn *f, LwVal v, IrOp op, const Ty *to)) { TODO(f->cx); return (LwVal){0}; }
STUB(bool, lw_as_self, (LwFn *f, LwVal *v, const Ty *to)) { TODO(f->cx); return false; }
STUB(uint32_t, lw_slot_count, (const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t at)) { return 0; }
STUB(bool, lw_spread,
     (LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out)) {
    TODO(f->cx); return false;
}
STUB(bool, lw_gather,
     (LwFn *f, const LwVal *parts, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out)) {
    TODO(f->cx); return false;
}
STUB(LwPlace *, lw_place, (LwFn *f, const TtExpr *e)) { TODO(f->cx); return NULL; }
STUB(bool, lw_place_read, (LwFn *f, LwPlace *p, LwWant want, LwVal *out)) { TODO(f->cx); return false; }
STUB(bool, lw_place_write, (LwFn *f, LwPlace *p, LwVal value)) { TODO(f->cx); return false; }
STUB(IrValue *, lw_place_open, (LwFn *f, LwPlace *p, IrAccess access)) { TODO(f->cx); return NULL; }
STUB(LwPlace *, lw_place_of_addr, (LwFn *f, IrValue *addr, const Ty *formal)) { TODO(f->cx); return NULL; }
STUB(LwVar *, lw_var, (LwFn *f, const Dcl *decl)) { TODO(f->cx); return NULL; }
STUB(LwVar *, lw_declare, (LwFn *f, const Dcl *decl, const Ty *formal, bool boxed)) { TODO(f->cx); return NULL; }
STUB(void, lw_bind, (LwFn *f, const Dcl *decl, LwVal value)) { TODO(f->cx); }
STUB(void, lw_bind_hole, (LwFn *f, uint32_t hole, LwVal value)) { TODO(f->cx); }
STUB(bool, lw_hole, (LwFn *f, uint32_t hole, LwVal *out)) { TODO(f->cx); return false; }
STUB(bool, lw_pattern, (LwFn *f, const TtPat *pat, LwVal value)) { TODO(f->cx); return false; }
STUB(IrValue *, lw_self_metatype, (LwFn *f)) { TODO(f->cx); return NULL; }
STUB(LwJump, lw_jump_here, (LwFn *f)) { TODO(f->cx); return (LwJump){0}; }
STUB(void, lw_go, (LwFn *f, LwJump *to, IrValue *const *args, uint32_t count)) { TODO(f->cx); }
STUB(LwJump *, lw_target, (LwFn *f, const TtStmt *stmt, bool is_continue)) { TODO(f->cx); return NULL; }
STUB(void, lw_push_target, (LwFn *f, const TtStmt *stmt, LwJump *on_break, LwJump *on_continue)) { TODO(f->cx); }
STUB(void, lw_pop_target, (LwFn *f)) { TODO(f->cx); }
STUB(LwJump *, lw_error_target, (LwFn *f)) { TODO(f->cx); return NULL; }
STUB(void, lw_push_error_target, (LwFn *f, LwJump *to, const Ty *error_type)) { TODO(f->cx); }
STUB(void, lw_push_error_memory, (LwFn *f, LwJump *to, const Ty *error_type, IrValue *into)) { TODO(f->cx); }
STUB(void, lw_push_unseen_error, (LwFn *f, LwJump *to, const Ty *error_type, LwUnseen *unseen)) { TODO(f->cx); }
STUB(IrValue *, lw_end_unseen, (LwFn *f, LwUnseen *unseen)) { TODO(f->cx); return NULL; }
STUB(void, lw_pop_error_target, (LwFn *f)) { TODO(f->cx); }
STUB(const Ty *, lw_error_type, (LwFn *f)) { TODO(f->cx); return &unknown_ty; }
STUB(void, lw_throw, (LwFn *f, LwVal error, const Ty *error_type)) { TODO(f->cx); }
STUB(LwJump *, lw_nil_target, (LwFn *f)) { TODO(f->cx); return NULL; }
STUB(void, lw_push_nil_target, (LwFn *f, LwJump *to)) { TODO(f->cx); }
STUB(void, lw_pop_nil_target, (LwFn *f)) { TODO(f->cx); }
STUB(bool, lw_callee, (LwFn *f, const TtRef *ref, IrValue *self, LwCallee *out)) { TODO(f->cx); return false; }
STUB(bool, lw_describe, (LwFn *f, TtRef *ref, LwCallee *out)) { TODO(f->cx); return false; }
STUB(const TtBody *, lw_local_func, (LwFn *f, const Dcl *decl)) { TODO(f->cx); return NULL; }
STUB(bool, lw_pass_captures,
     (LwFn *f, const TtBody *local, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *values)) {
    TODO(f->cx); return false;
}
STUB(bool, lw_fit_self, (LwFn *f, LwVal *self, const Ty *formal, const IrSlotTy *slot)) { TODO(f->cx); return false; }
STUB(bool, lw_pack_arg, (LwFn *f, const TtArg *arg, const IrSlotTy *slot, LwVal *out)) {
    return TODO_AT(f, PACKS, f->b.loc);
}
STUB(IrValue *, lw_os_at_least, (LwFn *f, uint32_t version)) { TODO(f->cx); return NULL; }
STUB(IrFunc *, lw_func, (LwFn *f, TlFuncRef ref)) { TODO(f->cx); return NULL; }
STUB(bool, lw_apply,
     (LwFn *f, const LwCallee *callee, LwVal *args, uint32_t count, const TtHop *hop, bool can_throw,
      const Ty *formal_result, LwWant want, LwVal *out)) {
    TODO(f->cx); return false;
}
STUB(bool, lw_call_decl,
     (LwFn *f, const Dcl *decl, const Substs *subs, LwVal *args, uint32_t count, LwWant want, LwVal *out)) {
    TODO(f->cx); return false;
}
STUB(LwVal, lw_reabstract,
     (LwFn *f, LwVal v, const Ty *formal, TlPattern from, TlPattern to)) {
    TODO(f->cx); return (LwVal){0};
}
STUB(LwVal, lw_to_foreign, (LwFn *f, LwVal v, const Ty *formal, const Ty *foreign)) { TODO(f->cx); return (LwVal){0}; }
STUB(LwVal, lw_from_foreign,
     (LwFn *f, LwVal v, const Ty *foreign, const Ty *formal)) {
    TODO(f->cx); return (LwVal){0};
}
STUB(void, lw_hop, (LwFn *f, DclIso to, IrValue *actor)) { TODO(f->cx); }
STUB(void, lw_hop_back, (LwFn *f)) { TODO(f->cx); }
STUB(LwVal, lw_closure, (LwFn *f, const TtBody *closure, TlPattern pattern)) { TODO(f->cx); return (LwVal){0}; }
STUB(IrValue *, lw_metatype, (LwFn *f, const Ty *formal, const Ty *lowered)) { TODO(f->cx); return NULL; }
STUB(bool, lw_expr, (LwFn *f, const TtExpr *e, LwWant want, LwVal *out)) { TODO(f->cx); return false; }
STUB(bool, lw_stmt, (LwFn *f, const TtStmt *s)) { TODO(f->cx); return false; }
STUB(bool, lw_block, (LwFn *f, TtStmt *const *items, uint32_t count, SrcLoc end)) { TODO(f->cx); return false; }
STUB(bool, lw_cond, (LwFn *f, const TtCond *conds, uint32_t count, LwJump *otherwise)) { TODO(f->cx); return false; }
STUB(bool, lw_file, (IrModule *m, const TtFile *file)) { TODO(m->cx); return false; }
STUB(bool, lw_records_of_file, (OneCx *cx, const TtFile *file)) { TODO(cx); return false; }
STUB(bool, lw_records_of_types, (OneCx *cx, const TtFile *file)) { TODO(cx); return false; }
STUB(bool, lw_body, (IrModule *m, const TtBody *body, TlFuncRef ref)) { TODO(m->cx); return false; }
STUB(bool, lw_init, (IrModule *m, const TtBody *body, const Dcl *init)) { TODO(m->cx); return false; }
STUB(bool, lw_implicit_init, (IrModule *m, const Dcl *init)) { TODO(m->cx); return false; }
STUB(bool, lw_deinit, (IrModule *m, const TtBody *body, const Dcl *cls)) { TODO(m->cx); return false; }
STUB(bool, lw_accessors, (IrModule *m, const Dcl *storage)) { TODO(m->cx); return false; }
STUB(bool, lw_global, (IrModule *m, const TtGlobal *global)) { TODO(m->cx); return false; }
STUB(bool, lw_main, (IrModule *m, const TtBody *top_level, const Dcl *main_type)) { TODO(m->cx); return false; }
STUB(bool, lw_default_arg, (IrModule *m, const Dcl *func, uint32_t param)) { TODO(m->cx); return false; }
STUB(bool, lw_library_modify, (IrModule *m, const Dcl *accessor)) { TODO(m->cx); return false; }
STUB(bool, lw_make_library_body, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_reabstraction, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_vtable_thunk, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_witness_thunk, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_async_dispatch, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_curry_thunk, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_objc_thunk, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_cdecl_thunk, (IrModule *m, const Dcl *d)) { TODO(m->cx); return false; }
STUB(bool, lw_make_block_invoke, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_block_to_func, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_keypath_accessor, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_back_deploy, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_default_arg, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(bool, lw_make_inline_c, (IrModule *m, RqItem *item)) { TODO(m->cx); return false; }
STUB(LwFn *, lw_begin, (IrModule *m, IrFunc *func, SrcLoc loc)) { TODO(m->cx); return NULL; }
STUB(LwVal, lw_param, (LwFn *f, uint32_t index)) { TODO(f->cx); return (LwVal){0}; }
STUB(bool, lw_return, (LwFn *f, LwVal value)) { TODO(f->cx); return false; }
STUB(bool, lw_end, (LwFn *f)) { TODO(f->cx); return false; }

/* ---- Key paths and packs ---- */

STUB(TtDispatch, keypath_dispatch, (OneCx *cx, const Dcl *d)) { TODO(cx); return (TtDispatch)0; }
STUB(const Ty *, keypath_base, (const IrKeyPath *kp, uint32_t part)) { return part ? kp->parts[part - 1].ty : kp->root; }
STUB(bool, keypath_changes_base, (OneCx *cx, const IrKeyPath *kp, uint32_t part)) { TODO(cx); return false; }
STUB(const char *, keypath_body_symbol, (OneCx *cx, const IrKeyPath *kp, const char *symbol)) { TODO(cx); return NULL; }
STUB(IrFunc *, keypath_accessor, (IrModule *m, const IrKeyPath *kp, uint32_t part, uint32_t which, SrcLoc loc)) {
    TODO(m->cx); return NULL;
}
STUB(const Ty *, ty_first_pack, (const Ty *t)) { return NULL; }
STUB(uint32_t, ty_expansion_depth, (const Ty *t)) { return 0; }
STUB(bool, ty_even_packs, (const GenSig *sig, const Ty *a, const Ty *b)) { return true; }
STUB(const Ty *, ty_uneven_pack, (const GenSig *sig, const Ty *pattern)) { return NULL; }
STUB(uint32_t, ty_child_count, (const Ty *t)) { return 0; }
STUB(const Ty *, ty_child, (const Ty *t, uint32_t i)) { return NULL; }
STUB(const Ty *, ty_pack_round, (OneCx *cx, const Ty *pattern, uint32_t id, const GenSig *sig)) { return ty_unknown(cx); }
STUB(bool, keypath_is_plain, (OneCx *cx, const Dcl *storage, const Ty *value, const Ty *base, const GenSig *sig)) {
    TODO(cx); return false;
}
