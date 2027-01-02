/*
 * lw_ownership.c: `consume`, `copy`, values that cannot be copied, and their deinits.
 *
 * What is moved out of a variable is followed after lowering, by ir_move_pass (ir_move.c). For that the variable lies in
 * memory, and mark_unresolved_non_copyable_value says so. This holds for every variable of a type that cannot be copied,
 * and for others if a `consume` names them. A read of such memory that wants the value for itself takes it away; any
 * other read borrows it. Memory without the mark keeps its value.
 */
#include "ir_pass.h"
#include "lw_whole.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P45); these lines go when they are there. */
bool lw_is_moved(LwFn *f, const Dcl *var);                   /* a `consume` names it; lw_core.c keeps the names */
void lw_set_moved(LwFn *f, const Dcl *var);
bool lw_can_copy(LwFn *f, const Ty *lowered);
bool lw_is_movable(LwFn *f, const Dcl *var, const Ty *lowered);   /* its memory gets the mark, and it needs memory */
void lw_note_consume(LwFn *f, const TtExpr *consume);        /* before lowering, for each `consume` of a body */
IrValue *lw_follow(LwFn *f, IrValue *memory);                /* the mark; before the first value is stored */
bool lw_may_take(LwFn *f, const IrValue *addr);              /* refuses if the memory has to keep its value */
IrValue *lw_take(LwFn *f, IrValue *v);                       /* what lw_forward does with a value that is not ours */
LwVal lw_lend(LwFn *f, IrValue *addr);                       /* until the scope ends */
bool lw_bind_param(LwFn *f, uint32_t index, const Ty *formal, LwVal value, bool is_inout);   /* of f->body */
bool lw_deinit_value(IrModule *m, const TtBody *body, const Dcl *type);
bool lw_open_destroys(IrModule *m, IrFunc *f);               /* after ir_init_pass, before the code is emitted */
bool lw_open_own_destroy(IrModule *m, IrFunc *f, const Ty *own);

/* Until lw_core.c has them: then a `consume` of a type that can be copied is refused. */
__attribute__((weak)) bool lw_is_moved(LwFn *f, const Dcl *var) { (void)f; (void)var; return false; }
__attribute__((weak)) void lw_set_moved(LwFn *f, const Dcl *var) { (void)f; (void)var; }

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_OWNERSHIP, f->b.loc, "%s", what);
}

/* ---- What has to be followed ---- */

bool lw_can_copy(LwFn *f, const Ty *lowered) {
    const TlClass is = lw_class(f, lowered);
    if (!is.known) refuse(f, ONE_WHY_UNKNOWN, "it is not known whether a type can be copied");
    return is.copyable || !is.known;
}

bool lw_is_movable(LwFn *f, const Dcl *var, const Ty *lowered) {
    return !ty_is(lowered, TY_REF) && (lw_is_moved(f, var) || !lw_can_copy(f, lowered));
}

static const TtExpr *without_load(const TtExpr *e) { return e && e->kind == TT_E_LOAD ? e->as.load.place : e; }

void lw_note_consume(LwFn *f, const TtExpr *consume) {
    const TtExpr *what = without_load(consume->as.unary);
    if (what && what->kind == TT_E_VAR) lw_set_moved(f, what->as.ref.decl);
}

IrValue *lw_follow(LwFn *f, IrValue *memory) {
    return irb_inst(&f->b, IR_CHECK_NONCOPYABLE_OP, &memory, 1, &(IrAttrs){.number = IR_MOVE_ALL}, NULL, 0)->results[0];
}

/* ---- Taking and lending ---- */

/* The memory that an address belongs to, as far as a part of it may be moved on its own. */
static const IrValue *whole_of(const IrValue *addr) {
    while (addr->def && (addr->def->op == IR_BEGIN_ACCESS_OP || addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                         addr->def->op == IR_TUPLE_ELEMENT_ADDR_OP || addr->def->op == IR_DROP_DEINIT_OP)) {
        addr = addr->def->operands[0];
    }
    return addr;
}

bool lw_may_take(LwFn *f, const IrValue *addr) {
    const IrInst *from = whole_of(addr)->def;
    if (!from) return refuse(f, ONE_WHY_SOURCE, "a value of the caller is moved, but it is only borrowed");
    switch (from->op) {
    case IR_CHECK_NONCOPYABLE_OP: return true;
    case IR_REF_ELEMENT_ADDR_OP: return refuse(f, ONE_WHY_SOURCE, "a value is moved out of an object");
    case IR_GLOBAL_ADDR_OP: return refuse(f, ONE_WHY_SOURCE, "a value is moved out of a global variable");
    case IR_PROJECT_BOX_OP: return refuse(f, ONE_WHY_SOURCE, "a variable is moved that a closure shares");
    case IR_POINTER_TO_ADDRESS_OP: return refuse(f, ONE_WHY_SOURCE, "a value is moved out of a pointer, but it is only borrowed");
    default: return refuse(f, ONE_WHY_TODO, "a value is moved out of memory that is not followed");
    }
}

static IrValue *nothing(LwFn *f, const Ty *lowered) {
    return irb_inst(&f->b, IR_UNDEF_OP, NULL, 0, &(IrAttrs){.ty = lowered}, NULL, 0)->results[0];
}

/* Somebody wants a value for himself that has another owner and cannot be copied. */
IrValue *lw_take(LwFn *f, IrValue *v) {
    if (!v->is_addr) {
        if (v->own == IR_NONE) return v;
        const bool lent = v->def && v->def->op == IR_LOAD_BORROW_OP;
        refuse(f, lent ? ONE_WHY_TODO : ONE_WHY_SOURCE, "a value is moved that is only borrowed");
        return v;
    }
    const bool in_memory = lw_class(f, v->ty).address_only;
    if (!lw_may_take(f, v)) return in_memory ? v : nothing(f, v->ty);
    if (!in_memory) return irb_load(&f->b, v, IR_F_TAKE);
    IrValue *own = lw_temp(f, v->ty);
    irb_copy_addr(&f->b, v, own, IR_F_TAKE | IR_F_INIT);
    return own;
}

LwVal lw_lend(LwFn *f, IrValue *addr) {
    IrValue *borrow = irb_load_borrow(&f->b, addr);
    lw_push_end_borrow(f, borrow);
    return lw_plain(borrow);
}

/* ---- consume and copy ---- */

static bool is_local_variable(const TtExpr *e) {
    const Dcl *d = e->kind == TT_E_VAR ? e->as.ref.decl : NULL;
    return d && (d->kind == DCL_PARAM || dcl_is_in_code(d));
}

/* The memory of a variable or a part of it. The access is open until the scope ends. */
static IrValue *open_to_consume(LwFn *f, const TtExpr *e) {
    const LwVar *var = is_local_variable(e) ? lw_var(f, e->as.ref.decl) : NULL;
    if (var && !var->addr) {
        if (lw_can_copy(f, lw_type(f, e->ty))) refuse(f, ONE_WHY_TODO, "a variable is consumed that has no memory");
        else refuse(f, ONE_WHY_SOURCE, "a value of the caller is moved, but it is only borrowed");
        return NULL;
    }
    LwPlace *place = lw_place(f, e);
    return place ? lw_place_open(f, place, IR_ACCESS_MODIFY) : NULL;
}

static const TtCapture *capture_of(const TtBody *body, const Dcl *var) {
    if (!body || !var) return NULL;
    for (uint32_t i = 0; i < body->capture_count; i++)
        if (body->captures[i].inner == var) return &body->captures[i];
    return NULL;
}

bool lw_expr_consume(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *what = without_load(e->as.unary);
    const Ty *lowered = lw_type(f, what->ty);
    const uint32_t mark = one_mark(f->cx);
    const bool can_copy = lw_can_copy(f, lowered);
    if (!one_clean_since(f->cx, mark)) return false;
    if (can_copy && !is_local_variable(what)) {
        return refuse(f, ONE_WHY_SOURCE, "consume is only for a variable of the function");
    }
    if (can_copy && is_local_variable(what)) {
        const LwVar *var = lw_var(f, what->as.ref.decl);
        const TtCapture *cap = capture_of(f->body, what->as.ref.decl);
        if (var && !var->addr && var->value && cap && cap->kind == TT_CAP_VALUE) {
            *out = lw_finish(f, lw_copy(f, lw_plain(var->value)), want);
            return true;
        }
    }
    const bool in_memory = lw_class(f, lowered).address_only;
    IrValue *own = !in_memory ? NULL : want.use == LW_INTO ? want.into : lw_temp(f, lowered);
    const LwScope scope = lw_scope(f);
    IrValue *addr = open_to_consume(f, what);
    if (!addr || !lw_may_take(f, addr)) return false;
    if (addr->ty != lowered) return refuse(f, ONE_WHY_TODO, "a value is consumed that is held in another way");
    if (in_memory) irb_copy_addr(&f->b, addr, own, IR_F_TAKE | IR_F_INIT);
    else own = irb_load(&f->b, addr, IR_F_TAKE);
    lw_end_scope(f, scope);
    *out = in_memory && want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, own);
    return true;
}

bool lw_expr_copy(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const uint32_t mark = one_mark(f->cx);
    const bool can_copy = lw_can_copy(f, lw_type(f, e->ty));
    if (!one_clean_since(f->cx, mark)) return false;
    if (!can_copy) return refuse(f, ONE_WHY_SOURCE, "a type that cannot be copied is copied");
    LwVal v;
    if (!lw_expr(f, e->as.unary, lw_want(LW_ANY), &v)) return false;
    *out = want.use == LW_IGNORE || v.cleanup.index ? v : lw_copy(f, v);
    return true;
}

/* ---- Parameters ---- */

static bool is_deinit_of_value(LwFn *f) {
    const Dcl *d = f->func->decl, *type = d && d->kind == DCL_DEINIT ? dcl_nominal(f->cx, d) : NULL;
    return type && type->kind != DCL_CLASS && type->kind != DCL_ACTOR;
}

/* `consuming`: the function may change its copy. */
static bool is_consuming(const TtBody *body, uint32_t index) {
    const bool is_self = body->has_self && index + 1 == body->param_count;
    if (is_self) return body->decl && (body->decl->flags & DCL_F_CONSUMING);
    return ty_is(body->type, TY_FUNC) && index < body->type->as.func.param_count &&
           body->type->as.func.params[index].own == TY_OWN_CONSUMING && !(body->params[index]->flags & DCL_F_LET);
}

/* An owned parameter that is changed or moved gets memory of its own, unless it came in memory that is ours already. */
bool lw_bind_param(LwFn *f, uint32_t index, const Ty *formal, LwVal value, bool is_inout) {
    const Dcl *param = f->body->params[index];
    const Dcl *func = f->func->decl;
    const bool is_self_of_init = func && func->kind == DCL_INIT && param == dcl_self_param(f->cx, func);
    if (!value.v || is_self_of_init) { lw_bind(f, param, value); return true; }
    const uint32_t mark = one_mark(f->cx);
    if (is_inout) {
        lw_bind(f, param, lw_is_movable(f, param, value.v->ty) ? lw_plain(lw_follow(f, value.v)) : value);
        return one_clean_since(f->cx, mark);
    }
    if (value.v->ty != lw_type(f, formal)) { lw_bind(f, param, value); return true; }
    const bool can_copy = lw_can_copy(f, value.v->ty);
    const bool is_borrowed = !value.cleanup.index && !lw_class(f, value.v->ty).trivial;
    const bool has_memory = is_consuming(f->body, index) || lw_is_movable(f, param, value.v->ty);
    if (!has_memory || (is_borrowed && !can_copy)) { lw_bind(f, param, value); return one_clean_since(f->cx, mark); }
    const bool drop_self = is_deinit_of_value(f);
    if (value.v->is_addr && value.cleanup.index && !lw_is_shared(f, param)) {
        /* A resilient parameter can arrive indirectly even when its type is
         * loadable here. Transfer the cleanup without loading the value. */
        lw_cleanup_off(f, value.cleanup);
        IrValue *memory = value.v;
        if (lw_is_movable(f, param, memory->ty)) memory = lw_follow(f, memory);
        if (drop_self) memory = irb_inst(&f->b, IR_DROP_DEINIT_OP, &memory, 1, NULL, NULL, 0)->results[0];
        lw_bind(f, param, lw_own(f, memory));
        return one_clean_since(f->cx, mark);
    }
    if (drop_self) {
        IrValue *self = lw_forward(f, value);
        value = lw_own(f, irb_inst(&f->b, IR_DROP_DEINIT_OP, &self, 1, NULL, NULL, 0)->results[0]);
    }
    const LwVar *var = lw_declare(f, param, formal, false);
    if (var) lw_put(f, value, var->addr);
    return var && one_clean_since(f->cx, mark);
}

/* ---- The deinit of a struct ----
 * One function, fD. It owns self but runs no deinit again: when self goes, only its fields do. */

bool lw_deinit_value(IrModule *m, const TtBody *body, const Dcl *type) {
    OneCx *cx = m->cx;
    if (!one_use(cx, ONE_LOWER, ONE_CAP_OWNERSHIP, type->loc) || body->refused) return false;
    if (type->kind != DCL_STRUCT) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, body->loc, "an enum has a deinit");
    }
    const GenSig *sig;
    if (!dcl_sig(cx, body->decl, &sig)) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_OWNERSHIP, body->loc, "the deinit of a struct is not known");
    }
    LwFn *f = wf_open(m, (TlFuncRef){.decl = body->decl, .entry = TL_ENTRY_DEALLOC}, sig, body->loc, body->end);
    if (!f) return false;
    if (f->b.block && lw_bind_params(f, body) && wf_run_deinit(f, body) && irb_reachable(&f->b)) lw_return(f, lw_plain(NULL));
    return lw_end(f);
}

bool lw_stmt_discard(LwFn *f, const TtStmt *s) {
    (void)s;
    const Dcl *func = f->body->decl;
    const Dcl *self = func ? dcl_self_param(f->cx, func) : NULL;
    const LwVar *var = self ? lw_var(f, self) : NULL;
    if (!var || !var->addr) return refuse(f, ONE_WHY_TODO, "discard self outside a consuming method with storage");
    if (!lw_is_movable(f, self, var->addr->ty)) return refuse(f, ONE_WHY_TODO, "discard self on a value that is not followed");
    irb_inst(&f->b, IR_DROP_DEINIT_OP, &var->addr, 1, NULL, NULL, 0);
    return true;
}

/* ---- Running deinits ----
 * destroy_value and destroy_addr of a type with a deinit become the call, and so does what happens to the old value when
 * another is stored over it. A value that holds such a one is taken apart
 * down to it. Where only the runtime can hold the type, its witness for destroying does all that. The one for taking a
 * value over another does not: for a type that cannot be copied it leaves out the deinit of the old value. */

typedef struct Open {
    IrModule *m;
    IrFunc *f;
    IrB b;
    IrInst *at;                  /* the calls go before it */
    const Ty *own;               /* this is the witness that destroys a value of that type; else NULL */
    bool ok;
} Open;

static bool give_up(Open *o, OneWhy why, const char *what) {
    o->ok = false;
    return one_refuse(o->m->cx, ONE_LOWER, why, ONE_CAP_OWNERSHIP, o->at->loc, "%s", what);
}

/* The deinit that somebody wrote for a struct or enum. */
static const Dcl *own_deinit(Open *o, const Ty *t) {
    DclList members;
    if (!ty_is(t, TY_NOMINAL)) return NULL;
    if (!dcl_members(o->m->cx, t->as.nominal.decl, &members)) {
        give_up(o, ONE_WHY_UNKNOWN, "it is not known whether a type has a deinit");
        return NULL;
    }
    for (uint32_t i = 0; i < members.count; i++) if (members.items[i]->kind == DCL_DEINIT) return members.items[i];
    return NULL;
}

static bool can_copy(Open *o, const Ty *t) { return tl_class(o->m->cx, t, o->f->generics).copyable; }

/* Only what cannot be copied may hold something with a deinit, so little is ever looked at. An indirect case holds a box,
 * and the runtime empties boxes. */
static bool runs_deinit(Open *o, const Ty *t) {
    if (can_copy(o, t)) return false;
    if (own_deinit(o, t)) return true;
    const Ty *const *parts;
    uint32_t count = 0;
    const TlEnum *cases = tl_enum(o->m->cx, t, o->f->generics);
    for (uint32_t i = 0; cases && i < cases->case_count; i++) {
        if (cases->cases[i].payload && runs_deinit(o, cases->cases[i].payload)) return true;
    }
    if (cases) return false;
    if (!tl_parts(o->m->cx, t, o->f->generics, &parts, &count) || !count) {
        return give_up(o, ONE_WHY_UNKNOWN, "it is not known what is in a value that goes away");
    }
    for (uint32_t i = 0; i < count; i++) if (runs_deinit(o, parts[i])) return true;
    return false;
}

static IrInst *put(Open *o, IrOp op, IrValue *const *operands, uint32_t count, const IrAttrs *at) {
    IrInst *i = ir_insert_before(o->at, op, operands, count, at, NULL, 0);
    i->loc = o->at->loc;
    return i;
}

static void call_deinit(Open *o, const Dcl *deinit, IrValue *v) {
    OneCx *cx = o->m->cx;
    const TlFuncRef ref = {.decl = deinit, .entry = TL_ENTRY_DEALLOC};
    const char *symbol = dcl_reach(cx, deinit) == DCL_CLIENT ? rq_library_body(cx, ref, o->at->loc) : sym_func(cx, ref);
    const IrSig *sig = tl_sig_of(cx, ref);
    SymLink link;
    if (!symbol || !sig || !sym_link(cx, ref, &link)) {
        give_up(o, ONE_WHY_UNKNOWN, "it is not known how a deinit is called");
        return;
    }
    IrFunc *func = ir_func(o->m, symbol, link.defined_here ? link.linkage : IR_EXTERNAL, sig, deinit);
    if (!func) { o->ok = false; return; }
    IrValue *arg = v;
    IrValue *temp = NULL;
    if (sig->param_count && ir_conv_is_addr(sig->params[0].conv) && !v->is_addr) {
        temp = put(o, IR_ALLOC_STACK_OP, NULL, 0, &(IrAttrs){.ty = v->ty})->results[0];
        IrValue *const pair[2] = {v, temp};
        put(o, IR_STORE_OP, pair, 2, &(IrAttrs){.flags = IR_F_INIT});
        arg = temp;
    } else if (sig->param_count && !ir_conv_is_addr(sig->params[0].conv) && v->is_addr) {
        arg = put(o, IR_LOAD_OP, &v, 1, &(IrAttrs){.flags = IR_F_TAKE})->results[0];
    }
    IrValue *const operands[2] = {put(o, IR_FUNCTION_REF_OP, NULL, 0, &(IrAttrs){.func = func})->results[0], arg};
    const GenSig *generics = NULL;
    const bool is_generic = dcl_sig(cx, deinit, &generics) && generics;
    put(o, IR_APPLY_OP, operands, 2, &(IrAttrs){.subs = is_generic ? ty_nominal_substs(cx, v->ty, o->f->generics) : NULL});
    if (temp) put(o, IR_DEALLOC_STACK_OP, &temp, 1, NULL);
}

/* What stands behind `at`, and `at` itself, becomes a block of its own. */
static IrBlock *split_before(Open *o, IrInst *at) {
    IrBlock *before = at->block, *rest = irb_block(&o->b);
    rest->first = at;
    rest->last = before->last;
    before->last = at->prev;
    if (at->prev) at->prev->next = NULL;
    else before->first = NULL;
    at->prev = NULL;
    for (IrInst *i = at; i; i = i->next) i->block = rest;
    return rest;
}

static void destroy(Open *o, IrValue *v);

/* A block for each case that holds something, and all meet again. */
static void destroy_enum(Open *o, IrValue *v, const TlEnum *e) {
    IrInst *outer = o->at;
    IrBlock *before = outer->block, *rest = split_before(o, outer);
    IrCase *cases = ONE_NEW_N(o->m->cx->arena, IrCase, e->case_count);
    IrBlock **blocks = ONE_NEW_N(o->m->cx->arena, IrBlock *, e->case_count);
    for (uint32_t i = 0; i < e->case_count; i++) {
        cases[i] = (IrCase){.decl = e->cases[i].decl};
        blocks[i] = irb_block(&o->b);
        const Ty *payload = e->cases[i].payload;
        const bool is_trivial = payload && tl_class(o->m->cx, payload, o->f->generics).trivial;
        IrValue *held = payload ? irb_param(&o->b, blocks[i], payload, false, is_trivial ? IR_NONE : IR_OWNED) : NULL;
        o->b.loc = outer->loc;
        irb_at(&o->b, blocks[i]);
        irb_br(&o->b, rest, NULL, 0);
        o->at = blocks[i]->last;
        if (held && !is_trivial) destroy(o, held);
    }
    irb_at(&o->b, before);
    irb_switch_enum(&o->b, v, cases, blocks, e->case_count);
    o->at = outer;
}

static void destroy(Open *o, IrValue *v) {
    if (!o->ok || v->own == IR_NONE) return;
    if (!runs_deinit(o, v->ty)) { if (o->ok) put(o, IR_DESTROY_VALUE_OP, &v, 1, NULL); return; }
    const Dcl *deinit = own_deinit(o, v->ty);
    if (deinit) { call_deinit(o, deinit, v); return; }
    const TlEnum *cases = tl_enum(o->m->cx, v->ty, o->f->generics);
    if (cases) { destroy_enum(o, v, cases); return; }
    const IrOp op = ty_is(v->ty, TY_TUPLE) ? IR_DESTRUCTURE_TUPLE_OP : IR_DESTRUCTURE_STRUCT_OP;
    const IrInst *parts = put(o, op, &v, 1, NULL);
    for (uint32_t i = 0; i < parts->result_count; i++) destroy(o, parts->results[i]);
}

/* Whether a value of this type goes away with a call that is ours to make. */
static bool is_ours(Open *o, const Ty *t) {
    const TlClass is = tl_class(o->m->cx, t, o->f->generics);
    if (!is.known) return give_up(o, ONE_WHY_UNKNOWN, "it is not known how a value goes away");
    return !is.copyable && !is.address_only && runs_deinit(o, t);
}

/* The new value is there before the deinit of the old one runs. Not so if only the runtime can hold them. */
static void open_overwrite(Open *o, IrInst *i) {
    IrValue *into = i->operands[1];
    IrAttrs at = i->at;
    at.flags = (at.flags & ~(uint32_t)IR_F_ASSIGN) | IR_F_INIT;
    const TlClass is = tl_class(o->m->cx, into->ty, o->f->generics);
    if (is.known && !is.copyable && is.address_only) {
        put(o, IR_DESTROY_ADDR_OP, &into, 1, NULL);
        i->at.flags = at.flags;
        return;
    }
    if (!is_ours(o, into->ty)) return;
    IrValue *old = put(o, IR_LOAD_OP, &into, 1, &(IrAttrs){.flags = IR_F_TAKE})->results[0];
    put(o, i->op, i->operands, 2, &at);
    destroy(o, old);
    ir_remove(i);
}

static bool runs_client_deinit(Open *o, const Ty *t) {
    if (!ty_is(t, TY_NOMINAL) || can_copy(o, t)) return false;
    const Dcl *deinit = own_deinit(o, t);
    if (deinit) return dcl_reach(o->m->cx, deinit) == DCL_CLIENT;
    const Dcl *d = ty_decl(t);
    if (!d || d->kind != DCL_STRUCT || (d->flags & (DCL_F_RESILIENT | DCL_F_RAW_LAYOUT))) return false;
    OneCx *cx = o->m->cx;
    DclList fields;
    if (!dcl_fields(cx, d, &fields)) return false;
    for (uint32_t i = 0; i < fields.count; i++) {
        const Dcl *field = fields.items[i];
        const Ty *held = ir_held_type(cx, t, field, o->f->generics);
        if (ty_known(held)) held = tl_lower(cx, held, tl_of_decl(cx, field));
        if (ty_known(held) && runs_client_deinit(o, held)) return true;
    }
    return false;
}

static void destroy_client_addr(Open *o, IrValue *v);

/* Destroy every stored field of an address-only struct whose own deinit is already running. */
static void destroy_fields_addr(Open *o, IrValue *v) {
    if (ty_is(v->ty, TY_NOMINAL) && ty_decl(v->ty) && (ty_decl(v->ty)->flags & DCL_F_RAW_LAYOUT)) return;
    OneCx *cx = o->m->cx;
    DclList fields;
    if (!ty_is(v->ty, TY_NOMINAL) || !ty_decl(v->ty) || ty_decl(v->ty)->kind != DCL_STRUCT ||
        !dcl_fields(cx, ty_decl(v->ty), &fields)) {
        give_up(o, ONE_WHY_UNKNOWN, "it is not known what is in a value that goes away");
        return;
    }
    for (uint32_t i = 0; i < fields.count && o->ok; i++) {
        const Dcl *d = fields.items[i];
        const Ty *held = ir_held_type(cx, v->ty, d, o->f->generics);
        if (ty_known(held)) held = tl_lower(cx, held, tl_of_decl(cx, d));
        if (!ty_known(held)) { give_up(o, ONE_WHY_UNKNOWN, "the type of a stored property is not known"); return; }
        const TlClass is = tl_class(cx, held, o->f->generics);
        if (!is.known) { give_up(o, ONE_WHY_UNKNOWN, "it is not known how a value goes away"); return; }
        if (is.trivial) continue;
        IrValue *addr = put(o, IR_STRUCT_ELEMENT_ADDR_OP, &v, 1, &(IrAttrs){.decl = d})->results[0];
        if (!is.copyable && !is.address_only && runs_deinit(o, held)) {
            destroy(o, put(o, IR_LOAD_OP, &addr, 1, &(IrAttrs){.flags = IR_F_TAKE})->results[0]);
        } else if (is.address_only && runs_client_deinit(o, held)) {
            destroy_client_addr(o, addr);
        } else if (o->ok) {
            put(o, IR_DESTROY_ADDR_OP, &addr, 1, NULL);
        }
    }
}

static void destroy_client_addr(Open *o, IrValue *v) {
    const Dcl *deinit = own_deinit(o, v->ty);
    if (deinit) { call_deinit(o, deinit, v); return; }
    destroy_fields_addr(o, v);
}

/* A value behind an address goes the way of an object, if it may be one. */
static void open_one(Open *o, IrInst *i) {
    IrValue *v = i->operands[0];
    if (v->is_addr && v->ty == o->own && tl_class(o->m->cx, v->ty, o->f->generics).address_only) {
        const Dcl *deinit = own_deinit(o, v->ty);
        if (deinit) {
            call_deinit(o, deinit, v);
            ir_remove(i);
        } else if (o->ok) give_up(o, ONE_WHY_BUG, "the witness of a type asks for itself");
        return;
    }
    const bool in_deinit = v->def && v->def->op == IR_DROP_DEINIT_OP;
    if (in_deinit && v->is_addr) {
        destroy_fields_addr(o, v);
        ir_remove(i);
        return;
    }
    if (v->is_addr && tl_class(o->m->cx, v->ty, o->f->generics).address_only && runs_client_deinit(o, v->ty)) {
        destroy_client_addr(o, v);
        ir_remove(i);
        return;
    }
    if (!is_ours(o, v->ty)) return;
    if (in_deinit) { give_up(o, ONE_WHY_BUG, "a value without its deinit is destroyed as a whole"); return; }
    if (v->is_addr) v = put(o, IR_LOAD_OP, &v, 1, &(IrAttrs){.flags = IR_F_TAKE})->results[0];
    destroy(o, v);
    ir_remove(i);
}

/* What drop_deinit said is in the code now: whoever destroys such a value destroys its parts. */
static void remove_drops(Open *o, IrInst *const *drops, uint32_t count) {
    if (!count) return;
    IrValue **by = ONE_NEW_N(o->m->cx->arena, IrValue *, o->f->value_count + 1);
    for (uint32_t i = 0; i < count; i++) by[drops[i]->results[0]->id] = drops[i]->operands[0];
    ir_replace_uses(o->f, by);
    for (uint32_t i = 0; i < count; i++) ir_remove(drops[i]);
}

bool lw_open_destroys(IrModule *m, IrFunc *f) { return lw_open_own_destroy(m, f, NULL); }

/* `own`: f is the function that everybody else calls to destroy such a value, so it may not leave that to the runtime. */
bool lw_open_own_destroy(IrModule *m, IrFunc *f, const Ty *own) {
    Open o = {.m = m, .f = f, .own = own, .b = {.m = m, .f = f, .loc = f->loc, .implicit = true}, .ok = true};
    ONE_VEC(IrInst *) drops = {0};
    const uint32_t count = f->blocks.count;                  /* what a split adds is reached through `next` */
    for (uint32_t b = 0; b < count && o.ok; b++) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i && o.ok; i = next) {
            next = i->next;
            o.at = i;
            if (i->op == IR_DESTROY_VALUE_OP || i->op == IR_DESTROY_ADDR_OP) open_one(&o, i);
            else if ((i->op == IR_STORE_OP || i->op == IR_COPY_ADDR_OP) && !(i->at.flags & IR_F_INIT)) open_overwrite(&o, i);
            else if (i->op == IR_DROP_DEINIT_OP) *ONE_PUSH(m->cx->arena, &drops) = i;
        }
    }
    if (o.ok) remove_drops(&o, drops.items, drops.count);
    return o.ok;
}
