/*
 * lw_var.c: local variables. A `let` with a value is that value; everything else has memory: on the stack, or in a box if
 * a closure that may outlive the function shares it.
 */
#include "ir_region.h"
#include "lw_flow.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P17); these lines go when they are there. */
bool lw_bind_params(LwFn *f, const TtBody *body);
bool lw_never_called(LwFn *f, const TtBody *body);
bool lw_is_shared(LwFn *f, const Dcl *decl);
void lw_set_shared(LwFn *f, const Dcl *decl);
bool lw_is_movable(LwFn *f, const Dcl *var, const Ty *lowered);       /* lw_ownership.c */
void lw_note_consume(LwFn *f, const TtExpr *consume);
IrValue *lw_follow(LwFn *f, IrValue *memory);
bool lw_bind_param(LwFn *f, uint32_t index, const Ty *formal, LwVal value, bool is_inout);
void lw_set_local_func(LwFn *f, const TtBody *body);
const TtBody *lw_find_local_func(LwFn *f, const Dcl *decl);

/* ---- Which variables need a box ----
 * One walk over the body before it is lowered: a variable is declared before the closure that shares it is seen. What a
 * closure inside a closure shares, the outer one lists as well, so closure bodies need no look. */

static void scan_stmts(LwFn *f, TtStmt *const *items, uint32_t count);
static void scan_expr(LwFn *f, const TtExpr *e);

static void scan_exprs(LwFn *f, TtExpr *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) scan_expr(f, items[i]);
}

static void scan_args(LwFn *f, const TtArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        scan_expr(f, args[i].expr);
        scan_exprs(f, args[i].items, args[i].item_count);
    }
}

static void scan_captures(LwFn *f, const TtBody *closure) {
    for (uint32_t i = 0; i < closure->capture_count; i++) {
        const TtCapture *c = &closure->captures[i];
        if (c->kind == TT_CAP_BOX) lw_set_shared(f, c->var);
        scan_expr(f, c->init);
    }
}

static void scan_pat(LwFn *f, const TtPat *p) {
    if (!p) return;
    scan_expr(f, p->match);
    for (uint32_t i = 0; i < p->sub_count; i++) scan_pat(f, p->subs[i]);
}

static void scan_conds(LwFn *f, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        scan_expr(f, conds[i].expr);
        scan_pat(f, conds[i].pat);
    }
}

static void scan_clauses(LwFn *f, const TtClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const TtClause *c = &clauses[i];
        for (uint32_t p = 0; p < c->pat_count; p++) {
            scan_pat(f, c->pats[p]);
            if (c->wheres) scan_expr(f, c->wheres[p]);
        }
        scan_stmts(f, c->body, c->body_count);
    }
}

static void scan_stmt(LwFn *f, const TtStmt *s) {
    switch (s->kind) {
    case TT_S_NONE: case TT_S_COUNT: case TT_S_TYPE: case TT_S_BREAK: case TT_S_CONTINUE: case TT_S_FALLTHROUGH:
        break;
    case TT_S_EXPR: case TT_S_RETURN: case TT_S_THROW: case TT_S_YIELD_VALUE: case TT_S_YIELD: case TT_S_DISCARD:
        scan_expr(f, s->as.expr);
        break;
    case TT_S_LET_VAR: case TT_S_ASYNC_LET:
        scan_pat(f, s->as.let_var.pat);
        scan_expr(f, s->as.let_var.init);
        break;
    case TT_S_FUNC:
        scan_captures(f, s->as.func);
        if (s->as.func->decl) lw_set_local_func(f, s->as.func);
        break;
    case TT_S_DEFER: case TT_S_BLOCK: scan_stmts(f, s->as.block.items, s->as.block.count); break;
    case TT_S_IF: case TT_S_GUARD:
        scan_conds(f, s->as.if_.conds, s->as.if_.cond_count);
        scan_stmts(f, s->as.if_.then_items, s->as.if_.then_count);
        scan_stmts(f, s->as.if_.else_items, s->as.if_.else_count);
        break;
    case TT_S_WHILE: case TT_S_REPEAT:
        scan_conds(f, s->as.loop.conds, s->as.loop.cond_count);
        scan_stmts(f, s->as.loop.items, s->as.loop.count);
        break;
    case TT_S_FOR_IN:
        scan_pat(f, s->as.for_in.pat);
        scan_expr(f, s->as.for_in.make_iterator);
        scan_expr(f, s->as.for_in.next);
        scan_expr(f, s->as.for_in.where);
        scan_stmts(f, s->as.for_in.items, s->as.for_in.count);
        break;
    case TT_S_SWITCH:
        scan_expr(f, s->as.switch_.subject);
        scan_clauses(f, s->as.switch_.clauses, s->as.switch_.clause_count);
        break;
    case TT_S_DO:
        scan_stmts(f, s->as.do_.items, s->as.do_.count);
        scan_clauses(f, s->as.do_.catches, s->as.do_.catch_count);
        break;
    }
}

static void scan_stmts(LwFn *f, TtStmt *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (items[i]) scan_stmt(f, items[i]);
}

static void scan_convert(LwFn *f, const TtExpr *e) {
    scan_expr(f, e->as.convert.expr);
    scan_expr(f, e->as.convert.inner);
    scan_expr(f, e->as.convert.inner2);
    scan_exprs(f, e->as.convert.elems, e->as.convert.elem_count);
}

static void scan_keypath(LwFn *f, const TtKeyPath *path) {
    for (uint32_t i = 0; i < path->part_count; i++) scan_args(f, path->parts[i].args, path->parts[i].arg_count);
}

static void scan_expr(LwFn *f, const TtExpr *e) {
    if (!e) return;
    switch (e->kind) {
    case TT_E_NONE: case TT_E_COUNT:
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING: case TT_E_NIL: case TT_E_REGEX:
    case TT_E_TYPE: case TT_E_PLACEHOLDER: case TT_E_AVAILABLE: case TT_E_DEFAULT_ARG: case TT_E_CURRENT_ISO:
    case TT_E_IMAGE_HANDLE:
        break;
    case TT_E_ARRAY: case TT_E_DICT: case TT_E_TUPLE: scan_exprs(f, e->as.list.items, e->as.list.count); break;
    case TT_E_VAR: case TT_E_FUNC: case TT_E_MEMBER: case TT_E_SELECTOR: scan_expr(f, e->as.ref.base); break;
    case TT_E_SUBSCRIPT: case TT_E_CALL: case TT_E_CASE:
        scan_expr(f, e->as.call.callee.base);
        scan_expr(f, e->as.call.value);
        scan_args(f, e->as.call.args, e->as.call.arg_count);
        scan_expr(f, e->as.call.hop.actor);
        break;
    case TT_E_ELEM: scan_expr(f, e->as.elem.base); break;
    case TT_E_CLOSURE: scan_captures(f, e->as.closure); break;
    case TT_E_KEYPATH: scan_keypath(f, e->as.keypath); break;
    case TT_E_APPLY_KEYPATH: case TT_E_ASSIGN:
        scan_expr(f, e->as.binary.lhs);
        scan_expr(f, e->as.binary.rhs);
        break;
    case TT_E_LOAD:
        scan_expr(f, e->as.load.place);
        scan_expr(f, e->as.load.hop.actor);
        break;
    case TT_E_CONSUME:
        lw_note_consume(f, e);
        scan_expr(f, e->as.unary);
        break;
    case TT_E_DISCARD: case TT_E_INOUT: case TT_E_OPT_SCOPE: case TT_E_OPT_BIND: case TT_E_FORCE: case TT_E_TRY:
    case TT_E_TRY_OPT: case TT_E_TRY_FORCE: case TT_E_AWAIT: case TT_E_TYPE_OF: case TT_E_COPY:
    case TT_E_PACK_EXPAND: case TT_E_PACK_EACH: case TT_E_NEVER: case TT_E_TYPE_VALUE:
        scan_expr(f, e->as.unary);
        break;
    case TT_E_TERNARY:
        scan_expr(f, e->as.ternary.cond);
        scan_expr(f, e->as.ternary.yes);
        scan_expr(f, e->as.ternary.no);
        break;
    case TT_E_STMT: scan_stmts(f, &e->as.stmt, 1); break;
    case TT_E_IS: case TT_E_AS_OPT: case TT_E_AS_FORCE: scan_expr(f, e->as.cast.expr); break;
    case TT_E_CONVERT: scan_convert(f, e); break;
    case TT_E_OPEN: case TT_E_LET: case TT_E_MAKE_ESCAPABLE:
        scan_expr(f, e->as.open.value);
        scan_expr(f, e->as.open.body);
        break;
    case TT_E_BUILTIN: scan_exprs(f, e->as.builtin.args, e->as.builtin.arg_count); break;
    }
}

/* The body of a local function, or of an accessor of a local variable, that this code may call; NULL for any other function.
 * One that stands further out is looked for when it is called, statement by statement, since many closures may call one that
 * is declared early. */
const TtBody *lw_local_func(LwFn *f, const Dcl *decl) {
    if ((decl->kind != DCL_FUNC && decl->kind != DCL_ACCESSOR) || !dcl_is_in_code(decl) || !f->body) return NULL;
    const TtBody *known = lw_find_local_func(f, decl);
    for (const TtBody *b = f->body; b && !known; b = b->outer) {
        if (b->decl == decl) known = b;
        for (uint32_t i = 0; b != f->body && i < b->stmt_count && !known; i++) {
            scan_stmt(f, b->stmts[i]);
            known = lw_find_local_func(f, decl);
        }
        if (!known) known = lw_find_local_func(f, decl);
        else lw_set_local_func(f, known);
    }
    if (!known) known = dcl_local_body(decl);       /* of a function around a local type */
    if (!known) lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, f->b.loc, "a local function has no body here");
    return known;
}

/* ---- Memory of a variable ---- */

typedef struct Memory {
    IrValue *addr, *box;         /* box NULL: on the stack */
    LwCleanup unset, set;        /* what to do on a way out while there is no value yet, and afterwards */
} Memory;

typedef struct BoxOf { IrValue *box; const Ty *ty; } BoxOf;

static void run_dealloc_box(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    const BoxOf *b = data;
    irb_inst(&f->b, IR_DEALLOC_BOX_OP, &b->box, 1, &(IrAttrs){.ty = b->ty}, NULL, 0);
}

/* The type of the memory: that of the value, wrapped for weak and unowned variables. */
static const Ty *storage_type(LwFn *f, const Dcl *decl, const Ty *formal) {
    const Ty *lowered = lw_type(f, formal);
    DclStorage st;
    if (ty_is(lowered, TY_REF) || decl->kind != DCL_VAR) return lowered;
    if (!dcl_storage(f->cx, decl, &st)) {
        lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "it is not known how a variable is stored");
        return NULL;
    }
    return st.is_ref ? ty_ref(f->cx, st.ref, lowered) : lowered;
}

static bool make_memory(LwFn *f, const Dcl *decl, const Ty *ty, bool boxed, Memory *out) {
    if (!ty) return false;
    *out = (Memory){0};
    if (boxed) {
        out->box = irb_alloc_box(&f->b, ty, decl);
        BoxOf *data = ONE_NEW(f->cx->arena, BoxOf);
        *data = (BoxOf){out->box, ty};
        out->unset = lw_push_cleanup(f, run_dealloc_box, data);
        out->set = lw_push_destroy(f, out->box);
        out->addr = irb_project_box(&f->b, out->box, ty);
    } else {
        out->addr = irb_alloc_stack(&f->b, ty, decl);
        lw_push_dealloc(f, out->addr);
        if (lw_is_movable(f, decl, ty)) out->addr = lw_follow(f, out->addr);
        out->set = lw_push_destroy_addr(f, out->addr);
    }
    lw_cleanup_off(f, out->set);
    return true;
}

static LwVar *memory_is_set(LwFn *f, const Dcl *decl, const Memory *m) {
    lw_cleanup_off(f, m->unset);
    lw_cleanup_on(f, m->set);
    lw_bind(f, decl, lw_plain(m->addr));
    LwVar *var = lw_var(f, decl);
    var->box = m->box;
    return var;
}

/* The caller writes the value next, before anything that can leave the scope. */
LwVar *lw_declare(LwFn *f, const Dcl *decl, const Ty *formal, bool boxed) {
    Memory m;
    if (!make_memory(f, decl, storage_type(f, decl, formal), boxed || lw_is_shared(f, decl), &m)) return NULL;
    return memory_is_set(f, decl, &m);
}

/* Set later, on some paths perhaps never: the initialization pass finds out and corrects the cleanup. */
static bool declare_unset(LwFn *f, const Dcl *decl, const Ty *formal) {
    const Ty *ty = storage_type(f, decl, formal);
    if (!ty) return false;
    IrValue *box = lw_is_shared(f, decl) ? irb_alloc_box(&f->b, ty, decl) : NULL, *addr;
    if (box) {
        lw_push_destroy(f, box);
        addr = irb_mark_uninit(&f->b, irb_project_box(&f->b, box, ty), IR_UNINIT_VAR, decl);
    } else {
        IrValue *stack = irb_alloc_stack(&f->b, ty, decl);
        lw_push_dealloc(f, stack);
        addr = lw_is_movable(f, decl, ty) ? lw_follow(f, stack) : irb_mark_uninit(&f->b, stack, IR_UNINIT_VAR, decl);
        lw_push_destroy_addr(f, addr);
    }
    lw_bind(f, decl, lw_plain(addr));
    LwVar *var = lw_var(f, decl);
    var->box = box;
    var->uninit = true;
    return true;
}

static void write_first(LwFn *f, LwVal v, IrValue *addr) {
    if (!ty_is(addr->ty, TY_REF) || (v.v && ty_is(v.v->ty, TY_REF))) { lw_put(f, v, addr); return; }
    IrValue *const both[2] = {lw_borrowed(f, v), addr};
    irb_inst(&f->b, IR_STORE_REF_OP, both, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
}

/* ---- let and var ---- */

static bool needs_memory(LwFn *f, const Dcl *decl, const Ty *formal) {
    if (!(decl->flags & DCL_F_LET) || lw_is_shared(f, decl)) return true;
    const Ty *ty = storage_type(f, decl, formal);
    return ty && (ty_is(ty, TY_REF) || lw_class(f, ty).address_only || lw_is_movable(f, decl, ty));
}

bool lw_bind_parts(LwFn *f, const TtPat *pat, LwVal value, LwRests *rests) {
    switch (pat->kind) {
    case TT_P_ANY: lw_leave(f, value, rests); return true;
    case TT_P_VAR: {
        bool in_memory = value.v && value.v->is_addr;
        bool stays = in_memory && value.cleanup.index && (pat->decl->flags & DCL_F_LET) &&
                     lw_class(f, value.v->ty).address_only && !lw_is_movable(f, pat->decl, value.v->ty);
        if (stays) { lw_bind(f, pat->decl, value); return true; }
        if (!needs_memory(f, pat->decl, pat->ty)) {
            lw_bind(f, pat->decl, lw_finish(f, value, lw_want(LW_OWNED)));
            return true;
        }
        const LwVar *var = lw_declare(f, pat->decl, pat->ty, false);
        if (var) write_first(f, value, var->addr);
        return var != NULL;
    }
    case TT_P_TUPLE: {
        IrSlotTy *slots = ONE_NEW_N(f->cx->arena, IrSlotTy, pat->sub_count + 1);
        LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, pat->sub_count + 1);
        uint32_t at = 0;
        for (uint32_t i = 0; i < pat->sub_count; i++) slots[i].ty = lw_type(f, pat->subs[i]->ty);
        const Ty *whole = lw_type(f, pat->ty);
        if (!ty_is(whole, TY_TUPLE) || whole->as.tuple.count != pat->sub_count) break;
        if (!lw_spread(f, value, whole, slots, pat->sub_count, &at, parts)) return false;
        for (uint32_t i = 0; i < pat->sub_count; i++) {
            const LwVal part = pat->subs[i]->kind == TT_P_VAR ? lw_newest(f, parts[i]) : parts[i];
            if (!lw_bind_parts(f, pat->subs[i], part, rests)) return false;
        }
        return true;
    }
    case TT_P_CASE: case TT_P_SOME: case TT_P_BOOL: case TT_P_IS: case TT_P_EXPR: break;
    }
    return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_PATTERNS, pat->loc, "a pattern that need not match, in a declaration");
}

/* A pattern that always matches takes the value apart. The value is given away: what gets no name ends here. */
bool lw_pattern(LwFn *f, const TtPat *pat, LwVal value) {
    LwRests rests = {0};
    if (!lw_bind_parts(f, pat, value, &rests)) return false;
    lw_end_rests(f, &rests);
    return true;
}

static bool declare_pattern(LwFn *f, const TtPat *pat) {
    if (pat->kind == TT_P_VAR) return declare_unset(f, pat->decl, pat->ty);
    if (pat->kind != TT_P_TUPLE && pat->kind != TT_P_ANY) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_PATTERNS, pat->loc, "a declaration without value has a pattern");
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) if (!declare_pattern(f, pat->subs[i])) return false;
    return true;
}

/* The value goes straight into the memory. If something leaves half-way, there is only memory to free. */
static bool init_in_place(LwFn *f, const Dcl *decl, const Ty *formal, const TtExpr *init) {
    Memory m;
    if (!make_memory(f, decl, storage_type(f, decl, formal), lw_is_shared(f, decl), &m)) return false;
    LwScope temporaries = lw_scope(f);
    const LwLent lent = lw_lent(f);
    LwVal v;
    bool converts = ty_is(m.addr->ty, TY_REF) && !ty_is(init->ty, TY_REF);
    if (!lw_expr(f, init, converts ? lw_want(LW_BORROWED) : lw_into(m.addr), &v)) return false;
    if (converts) write_first(f, v, m.addr);
    lw_end_making(f, temporaries, lent, init->ty);
    memory_is_set(f, decl, &m);
    return true;
}

/* A value that outlives the temporaries it was made with. */
static bool make_value(LwFn *f, const TtExpr *init, LwVal *out) {
    const Ty *ty = lw_type(f, init->ty);
    IrValue *memory = lw_class(f, ty).address_only ? lw_temp(f, ty) : NULL;
    LwScope temporaries = lw_scope(f);
    const LwLent lent = lw_lent(f);
    if (!lw_expr(f, init, memory ? lw_into(memory) : lw_want(LW_OWNED), out)) return false;
    IrValue *v = memory ? memory : lw_forward(f, *out);
    lw_end_making(f, temporaries, lent, init->ty);
    *out = lw_own(f, v);
    return true;
}

static bool is_call(const TtExpr *e) {
    while (e->kind == TT_E_TRY || e->kind == TT_E_AWAIT) e = e->as.unary;
    return e->kind == TT_E_CALL;
}

/* `let _ = f()` is `_ = f()`. The statement as a whole has no scope, since others of its kind bind variables. */
static bool drop_result(LwFn *f, const TtExpr *call) {
    const LwScope temporaries = lw_scope(f);
    LwVal ignored;
    if (!lw_expr(f, call, lw_want(LW_IGNORE), &ignored)) return false;
    lw_end_scope(f, temporaries);
    return true;
}

bool lw_stmt_let_var(LwFn *f, const TtStmt *s) {
    const TtPat *pat = s->as.let_var.pat;
    const TtExpr *init = s->as.let_var.init;
    if (!init) return declare_pattern(f, pat);
    if (pat->kind == TT_P_VAR && needs_memory(f, pat->decl, pat->ty)) return init_in_place(f, pat->decl, pat->ty, init);
    LwVal value;
    if (pat->kind == TT_P_ANY && (init->kind == TT_E_TUPLE || init->kind == TT_E_CASE)) {
        const LwScope own = lw_scope(f);
        if (!lw_unused(f, init)) return false;
        lw_end_scope(f, own);
        return true;
    }
    if (pat->kind == TT_P_TUPLE && init->kind == TT_E_TUPLE) {
        LwParts parts = {0};
        if (!lw_make_parts(f, init, pat, &parts)) return false;
        for (uint32_t i = 0; i < parts.items.count; i++) if (!lw_pattern(f, parts.items.items[i].pat, parts.items.items[i].v)) return false;
        return true;
    }
    if (pat->kind == TT_P_ANY && is_call(init)) return drop_result(f, init);
    return make_value(f, init, &value) && lw_pattern(f, pat, value);
}

/* ---- Placeholders ---- */

/* Whoever made the value keeps it: several uses are possible. */
bool lw_expr_placeholder(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    if (!lw_hole(f, e->as.hole, out)) return false;
    *out = lw_plain(out->v);
    return true;
}

bool lw_expr_let(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal value;
    if (!lw_expr(f, e->as.open.value, lw_want(LW_ANY), &value)) return false;
    lw_bind_hole(f, e->as.open.hole, value);
    return lw_expr(f, e->as.open.body, want, out);
}

/* ---- Parameters and captures ---- */

static bool wrong_params(LwFn *f) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, f->b.loc, "the parameters of a body do not match its signature");
}

/* A capture is held as the signature says: an address, a box, or the value itself. */
static bool bind_capture(LwFn *f, const TtCapture *c, LwVal given) {
    if (c->kind == TT_CAP_METATYPE) {        /* no variable stands for it */
        f->self_type = given.v;
        return given.v || wrong_params(f);
    }
    const Ty *ty = storage_type(f, c->inner, c->type);
    if (!ty || !given.v) return ty && wrong_params(f);
    if (given.v->is_addr || given.v->ty == ty) {
        if (c->kind == TT_CAP_ADDRESS && given.v->is_addr) {
            const uint32_t mark = one_mark(f->cx);
            if (lw_is_movable(f, c->inner, given.v->ty)) given = lw_plain(lw_follow(f, given.v));
            if (!one_clean_since(f->cx, mark)) return false;
        }
        lw_bind(f, c->inner, given);
        return true;
    }
    /* What Objective-C may count is registered with its address, so an unowned reference to it has a box too. */
    if (c->kind != TT_CAP_BOX && c->kind != TT_CAP_WEAK && c->kind != TT_CAP_UNOWNED) return wrong_params(f);
    IrValue *box = given.v;
    lw_bind(f, c->inner, lw_plain(irb_project_box(&f->b, box, ty)));
    lw_var(f, c->inner)->box = box;
    return true;
}

IrValue *lw_pack_elem(LwFn *f, IrValue *pack, uint32_t index);           /* lw_pack.c */

/* The body of `{ a, b in .. }` for `(repeat each T) -> R` has a parameter for each element of the pack in slot `at`. */
static bool take_from_pack(LwFn *f, const Ty *type, const IrSlotTy *slot, LwVal pack, uint32_t *taken, LwVal *out) {
    if (!ty_is(slot->ty, TY_PACK) || *taken >= slot->ty->as.pack.count || slot->ty->as.pack.elems[*taken] != type ||
        slot->conv == IR_PACK_INOUT) return false;
    if (!*taken && pack.cleanup.index) lw_cleanup_off(f, pack.cleanup);
    IrValue *addr = lw_pack_elem(f, pack.v, (*taken)++);
    *out = slot->conv == IR_PACK_OWNED ? lw_own(f, addr) : lw_plain(addr);
    return true;
}

/* Gives the parameters of the signature to those of the body, and finds out which variables need a box. */
bool lw_bind_params(LwFn *f, const TtBody *body) {
    const IrSig *sig = f->func->sig;
    f->body = body;
    f->self_type = NULL;
    ir_race_body(f->func, body);
    scan_stmts(f, body->stmts, body->stmt_count);
    uint32_t at = sig->caller_iso ? 1u : 0u, end = sig->param_count;
    if (end < at || end - at < body->capture_count) return wrong_params(f);
    end -= body->capture_count;
    LwVal *given = ONE_NEW_N(f->cx->arena, LwVal, sig->param_count + 1);
    for (uint32_t i = 0; i < sig->param_count; i++) given[i] = lw_param(f, i);
    uint32_t taken = 0;                                      /* from the pack in slot `at` */
    for (uint32_t i = 0; i < body->param_count; i++) {
        while (at < end && !taken && ty_is(sig->params[at].ty, TY_PACK) && !sig->params[at].ty->as.pack.count) at++;
        const Dcl *p = body->params[i];
        const Ty *formal = dcl_type(f->cx, p);
        if (!ty_known(formal)) {
            return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, p->loc, "the type of a parameter is not known");
        }
        LwVal value;
        const bool is_pack = ty_is(formal, TY_PACK_EXPANSION);     /* the variable is the pack of addresses */
        const bool is_func = ty_is(body->type, TY_FUNC);
        const bool param_inout = is_func && i < body->type->as.func.param_count &&
                                 body->type->as.func.params[i].own == TY_OWN_INOUT;
        const Ty *lowered = lw_type(f, formal);
        const bool is_empty_tuple = ty_is(lowered, TY_TUPLE) && !lowered->as.tuple.count;
        const bool is_inout = at < end && !is_pack && sig->params[at].conv == IR_INDIRECT_INOUT &&
                              (param_inout || !is_empty_tuple);
        if (at < end && (is_pack || is_inout)) value = given[at++];
        else if (at < end && take_from_pack(f, lowered, &sig->params[at], given[at], &taken, &value)) {
            if (taken == sig->params[at].ty->as.pack.count) at++, taken = 0;
        } else if (!lw_gather(f, given, lowered, sig->params, end, &at, &value)) return false;
        if (!lw_bind_param(f, i, formal, value, is_inout)) return false;
        if (is_inout && value.v->ty != lw_type(f, formal)) {
            const TlPattern held = lw_pattern_here(f, tl_param(f->cx, f->given, i));
            if (value.v->ty != lw_lowered(f, formal, held)) return wrong_params(f);
            lw_var(f, p)->pattern = held;
        }
    }
    while (at < end && !taken && ty_is(sig->params[at].ty, TY_PACK) && !sig->params[at].ty->as.pack.count) at++;
    if (at != end) return wrong_params(f);
    for (uint32_t i = 0; i < body->capture_count; i++) {
        if (!bind_capture(f, &body->captures[i], given[end + i])) return false;
    }
    if (body->capture_count && ir_sig_self(sig) == UINT32_MAX) f->func->self_from = lw_self_source(f);
    return true;
}

/* Nobody has a value of the type Never to call it with: the code of the body is never reached. */
bool lw_never_called(LwFn *f, const TtBody *body) {
    for (uint32_t i = 0; i < body->param_count; i++) if (ty_is_never(f->cx, dcl_type(f->cx, body->params[i]))) return true;
    return false;
}
