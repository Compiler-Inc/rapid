/*
 * lw_library.c: library functions without a symbol. Their bodies stand in the interface of the library; each file that
 * calls one contains it as a shared hidden function, compiled like code of its own but in the scope of its module.
 *
 * Every failure adds one refusal "library body <name>", so that the lines of all reports with that text, counted, say
 * which body is missing most. Such a name is that of a library function and tells nothing about the program.
 */
#include "lw_whole.h"
#include "tq.h"

#include <string.h>

/* ---- Calls of the Builtin module ---- */

typedef bool (*BuiltinFn)(LwFn *, const TtExpr *, LwWant, LwVal *);
#define ROW_LOWER(ID) lw_builtin_##ID
#define ROW_EMIT(ID) NULL
static const BuiltinFn handlers[IR_BI_COUNT] = {
#define ONE_BUILTIN(ID, name, operands, results, who, flags) [IR_BI_##ID] = ROW_##who(ID),
#include "builtins.def"
#undef ONE_BUILTIN
};

static bool refuse(LwFn *f, const TtExpr *e, OneWhy why, const char *text) {
    return lw_refuse(f, why, ONE_CAP_CLIENT_BODIES, e->loc, "Builtin.%.*s: %s", (int)e->as.builtin.name.len,
                     e->as.builtin.name.ptr, text);
}

/* One operand as its letter in the row says. */
static bool operand(LwFn *f, const TtExpr *e, const TtExpr *arg, char letter, IrValue **out) {
    LwVal v;
    if (letter == 'a' && arg->kind == TT_E_INOUT) {
        LwPlace *place = lw_place(f, arg->as.unary);
        *out = place ? lw_place_open(f, place, IR_ACCESS_MODIFY) : NULL;
        return *out != NULL;
    }
    const bool gives = letter == 'o' || letter == 'a';       /* the runtime takes the value out of the memory at an address */
    LwWant want = lw_want(gives ? LW_OWNED : letter == 't' ? LW_ANY : LW_BORROWED);
    if (letter == 'o' && ty_is(arg->ty, TY_FUNC)) want.pattern = tl_opaque();      /* what a task does: `() async throws -> T` */
    if (!lw_expr(f, arg, want, &v)) return false;
    *out = gives ? lw_forward(f, v) : v.v;
    if (*out && (*out)->is_addr == (letter == 'a')) return true;
    return refuse(f, e, ONE_WHY_UNKNOWN, "an argument is held in another way than the function takes it");
}

/* Rows EMIT: the emitter writes the code. */
static bool emit_row(LwFn *f, const TtExpr *e, const IrBuiltinInfo *row, LwVal *out) {
    const uint32_t count = e->as.builtin.arg_count;
    if (strchr(row->operands, '?')) return refuse(f, e, ONE_WHY_UNKNOWN, "the ownership of its arguments is not measured");
    if (strlen(row->operands) != count) return refuse(f, e, ONE_WHY_BUG, "a call with other arguments than expected");
    const Ty *result = lw_type(f, e->ty);
    const bool returns = !(row->flags & IR_BIF_NORETURN);
    if (returns && !ty_is_void(result)) {
        TlClass is = lw_class(f, result);
        if (!is.known || is.address_only) return refuse(f, e, ONE_WHY_UNKNOWN, "a result of unknown size");
    }
    IrValue **args = ONE_NEW_N(f->cx->arena, IrValue *, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        if (!operand(f, e, e->as.builtin.args[i], row->operands[i], &args[i])) return false;
    }
    const char *name = one_printf(f->cx->arena, "%.*s", (int)e->as.builtin.name.len, e->as.builtin.name.ptr);
    IrValue *v = irb_builtin(&f->b, name, e->as.builtin.subs, returns ? result : ty_void(f->cx), args, count);
    if (v) *out = v->own == IR_OWNED ? lw_own(f, v) : lw_plain(v);
    if (!returns && irb_reachable(&f->b)) irb_unreachable(&f->b);
    return true;
}

bool lw_expr_builtin(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const IrBuiltin id = ir_find_builtin(e->as.builtin.name);
    *out = lw_plain(NULL);
    if (id == IR_BI_NONE) return refuse(f, e, ONE_WHY_UNKNOWN, "no such row in builtins.def");
    if (handlers[id]) return handlers[id](f, e, want, out);
    return emit_row(f, e, &ir_builtins[id], out);
}

/* ---- Bodies ---- */

/* The typed tree of the body, checked in the scope of its module. NULL after a refusal. */
static TtBody *library_tree(OneCx *cx, const Dcl *decl) {
    const TqApi *tq = tq_check_body(cx, decl);
    TtBody *body = tq ? tt_build_body(cx, tq, decl) : NULL;
    return body && !body->refused && tt_verify_body(cx, body) ? body : NULL;
}

/* In Swift's standard library, ManagedBuffer.withUnsafeMutablePointerToElements
 * and withUnsafeMutablePointerToHeader are @_alwaysEmitIntoClient @inline(__always)
 * forwarding wrappers around withUnsafeMutablePointers. Without general
 * @inline(__always) inlining, each wrapper call adds 3 stack frames (inner closure,
 * partial apply thunk, and withUnsafeMutablePointers), exhausting the 8 MB stack
 * on deep recursive ManagedBuffer trees (e.g. ~5,000 nodes in deinit).
 * Rewrite those wrappers directly to the inlined body of withUnsafeMutablePointers
 * passing only the requested pointer to the caller's closure. */
static bool is_managed_buffer_member(OneCx *cx, const Dcl *d, const char *name) {
    if (!d || !d->parent || !sv_eq_cstr(d->name, name)) return false;
    const Dcl *cls = d->parent->kind == DCL_EXTENSION ? dcl_nominal(cx, d->parent) : d->parent;
    if (!cls || cls->kind != DCL_CLASS) return false;
    return sv_eq_cstr(cls->name, "ManagedBuffer") && cls->parent && sv_eq_cstr(cls->parent->name, "Swift");
}

static bool subst_dcl_expr(TtExpr *e, const Dcl *from, const Dcl *to) {
    if (!e) return true;
    switch (e->kind) {
    case TT_E_VAR:
        if (e->as.ref.decl == from) e->as.ref.decl = to;
        return subst_dcl_expr(e->as.ref.base, from, to);
    case TT_E_MEMBER:
        return subst_dcl_expr(e->as.ref.base, from, to);
    case TT_E_LOAD:
        return subst_dcl_expr(e->as.load.place, from, to);
    case TT_E_TRY:
    case TT_E_TRY_OPT:
    case TT_E_TRY_FORCE:
    case TT_E_INOUT:
    case TT_E_DISCARD:
    case TT_E_COPY:
    case TT_E_CONSUME:
        return subst_dcl_expr(e->as.unary, from, to);
    case TT_E_CONVERT:
        return subst_dcl_expr(e->as.convert.expr, from, to);
    case TT_E_CALL:
        if (!subst_dcl_expr(e->as.call.value, from, to) ||
            !subst_dcl_expr(e->as.call.callee.base, from, to)) return false;
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
            const TtArg *arg = &e->as.call.args[i];
            if (arg->kind != TT_ARG_VALUE) return false;
            if (!subst_dcl_expr(arg->expr, from, to)) return false;
        }
        return true;
    case TT_E_BUILTIN:
        for (uint32_t i = 0; i < e->as.builtin.arg_count; i++) {
            if (!subst_dcl_expr(e->as.builtin.args[i], from, to)) return false;
        }
        return true;
    case TT_E_TUPLE:
        for (uint32_t i = 0; i < e->as.list.count; i++) {
            if (!subst_dcl_expr(e->as.list.items[i], from, to)) return false;
        }
        return true;
    case TT_E_INT:
    case TT_E_FLOAT:
    case TT_E_BOOL:
    case TT_E_TYPE:
        return true;
    default:
        return false;
    }
}

static bool subst_dcl_stmt(TtStmt *s, const Dcl *from, const Dcl *to) {
    if (!s) return true;
    switch (s->kind) {
    case TT_S_EXPR:
    case TT_S_RETURN:
        return subst_dcl_expr(s->as.expr, from, to);
    case TT_S_DEFER:
    case TT_S_BLOCK:
        for (uint32_t i = 0; i < s->as.block.count; i++) {
            if (!subst_dcl_stmt(s->as.block.items[i], from, to)) return false;
        }
        return true;
    default:
        return false;
    }
}

static TtExpr *unwrap_try(TtExpr *e) {
    return e && e->kind == TT_E_TRY ? e->as.unary : e;
}

static bool try_inline_managed_buffer_with_ptr(OneCx *cx, const Dcl *decl, TtBody *outer) {
    uint32_t keep_idx = UINT32_MAX;
    if (is_managed_buffer_member(cx, decl, "withUnsafeMutablePointerToElements")) keep_idx = 1;
    else if (is_managed_buffer_member(cx, decl, "withUnsafeMutablePointerToHeader")) keep_idx = 0;
    else return false;

    if (!outer->has_self || outer->param_count != 2 || outer->stmt_count != 1) return false;
    if (!outer->type || !ty_is(outer->type, TY_FUNC) || outer->type->as.func.param_count != 1) return false;
    const Ty *outer_body_ty = outer->type->as.func.params[0].type;
    if (!outer_body_ty || !ty_is(outer_body_ty, TY_FUNC) || outer_body_ty->as.func.param_count != 1) return false;

    const TtStmt *ret0 = outer->stmts[0];
    if (!ret0 || ret0->kind != TT_S_RETURN) return false;
    const TtExpr *call0 = unwrap_try(ret0->as.expr);
    if (!call0 || call0->kind != TT_E_CALL) return false;
    const Dcl *inner_decl = call0->as.call.callee.decl;
    if (!inner_decl || !(inner_decl->flags & DCL_F_INLINABLE) ||
        !is_managed_buffer_member(cx, inner_decl, "withUnsafeMutablePointers")) return false;

    const uint32_t mark = one_mark(cx);
    TtBody *inner = library_tree(cx, inner_decl);
    if (!inner || !inner->has_self || inner->param_count != 2 || inner->stmt_count != 2) {
        if (cx->refusals.count > mark) cx->refusals.count = mark;
        return false;
    }
    if (inner->stmts[0]->kind != TT_S_DEFER || inner->stmts[1]->kind != TT_S_RETURN) return false;
    TtExpr *call1 = unwrap_try(inner->stmts[1]->as.expr);
    if (!call1 || call1->kind != TT_E_CALL || call1->as.call.callee.dispatch != TT_VALUE) return false;
    if (call1->as.call.arg_count != 2 || call1->as.call.args[keep_idx].kind != TT_ARG_VALUE) return false;

    TtExpr *kept_expr = call1->as.call.args[keep_idx].expr;
    TtExpr *body_val = call1->as.call.value;
    if (!kept_expr || !body_val || body_val->kind != TT_E_VAR || body_val->as.ref.decl != inner->params[0])
        return false;
    if (kept_expr->ty != outer_body_ty->as.func.params[0].type) return false;
    if (call1->ty != outer_body_ty->as.func.result) return false;

    const Dcl *inner_self = inner->params[1];
    const Dcl *outer_body = outer->params[0];
    const Dcl *outer_self = outer->params[1];
    if (!subst_dcl_stmt(inner->stmts[0], inner_self, outer_self) ||
        !subst_dcl_expr(kept_expr, inner_self, outer_self)) return false;

    body_val->as.ref.decl = outer_body;
    body_val->ty = outer_body_ty;
    TtArg *one_arg = ONE_NEW(cx->arena, TtArg);
    *one_arg = (TtArg){.kind = TT_ARG_VALUE, .expr = kept_expr};
    uint32_t *one_order = ONE_NEW(cx->arena, uint32_t);
    *one_order = 0;
    call1->as.call.func_type = outer_body_ty;
    call1->as.call.args = one_arg;
    call1->as.call.arg_count = 1;
    call1->as.call.order = one_order;

    outer->stmts = inner->stmts;
    outer->stmt_count = inner->stmt_count;
    return tt_verify_body(cx, outer);
}

static bool lower(IrModule *m, const Dcl *decl, TlEntry entry, uint32_t index, const TtConstant *constant) {
    if (entry == TL_ENTRY_STORED_INIT) return wf_stored_init(m, decl);
    if (entry != TL_ENTRY_SELF && entry != TL_ENTRY_ALLOC && entry != TL_ENTRY_INIT &&
        !(entry == TL_ENTRY_DEALLOC && decl->kind == DCL_DEINIT)) {
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_CLIENT_BODIES, one_no_loc(),
                          "a library function of a kind that has no body in an interface");
    }
    if (lw_is_imported_member(m->cx, decl)) return lw_imported_member(m, decl, entry);
    if (!(decl->flags & DCL_F_INLINABLE)) {
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_CLIENT_BODIES, one_no_loc(),
                          "the interface has no body for it");
    }
    if (decl->kind == DCL_ACCESSOR && decl->acc == DCL_MODIFY && (decl->flags & DCL_F_IMPLICIT)) return lw_library_modify(m, decl);
    if (decl->kind == DCL_ACCESSOR && (decl->flags & DCL_F_IMPLICIT)) {
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_CLIENT_BODIES, one_no_loc(),
                          "an implicit accessor has no body in an interface");
    }
    TtBody *body = library_tree(m->cx, decl);
    if (!body) return false;
    if (decl->kind == DCL_DEINIT) return lw_deinit(m, body, decl->parent);
    if (decl->kind == DCL_INIT && constant) {
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNSUPPORTED, ONE_CAP_CLIENT_BODIES, one_no_loc(),
                          "an init of a library that needs a constant text");
    }
    if (decl->kind == DCL_INIT) return lw_init(m, body, decl);
    body->constant = constant;
    if (constant) tt_find_own_constants(m->cx, body);
    else {
        const uint32_t mark = one_mark(m->cx);
        if (!try_inline_managed_buffer_with_ptr(m->cx, decl, body) && !one_clean_since(m->cx, mark))
            return false;
    }
    return lw_body(m, body, (TlFuncRef){.decl = decl, .entry = entry, .index = index, .constant = constant});
}

/* The function must now exist under the symbol that was promised, and must not be exported from this object. */
static bool delivered(IrModule *m, const RqItem *item) {
    const IrFunc *f = ir_find_func(m, item->symbol);
    const bool made = f && !f->is_declaration && !f->refused;
    if (made && (f->linkage == IR_SHARED || f->linkage == IR_PUBLIC_NON_ABI || (item->key.constant && f->linkage == IR_PRIVATE))) return true;
    return one_refuse(m->cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_CLIENT_BODIES, item->loc,
                      "a library body was compiled under another symbol or linkage");
}

bool lw_make_library_body(IrModule *m, RqItem *item) {
    OneCx *cx = m->cx;
    const uint32_t mark = one_mark(cx);
    if (!one_use(cx, ONE_LOWER, ONE_CAP_CLIENT_BODIES, item->loc)) return false;
    const IrFunc *known = ir_find_func(m, item->symbol);     /* lw_init makes both forms of an init of a class at once */
    if (known && !known->is_declaration) return delivered(m, item);
    if (lower(m, item->key.decl, (TlEntry)item->key.number, item->key.part, item->key.constant) && delivered(m, item)) return true;
    const OneWhy why = one_clean_since(cx, mark) ? ONE_WHY_BUG : cx->refusals.items[mark].why;
    return one_refuse(cx, ONE_LOWER, why, ONE_CAP_CLIENT_BODIES, item->loc, "library body %s",
                      dcl_full_name(cx, item->key.decl));
}
