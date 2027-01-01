/*
 * lw_accessor.c: `yield`, and the accessors that nobody has written: getter, setter and `modify` of stored and observed
 * properties, and those that follow from a written `_read`, `_modify` or addressor.
 */
#include "lw_place.h"
#include "sym_priv.h"
#include "tt_priv.h"

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, f->b.loc, "%s", what);
}

/* ---- yield ---- */

/* The caller either lets us go on behind the yield, or leaves because of an error: then only the cleanups run. Measured:
 * a coroutine that this one has open is then ended, not aborted. */
static bool yield_value(LwFn *f, LwVal v) {
    const IrSig *sig = f->func->sig;
    const uint32_t n = sig->yield_count;
    if (sig->coro == IR_CORO_NONE) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, f->b.loc, "a yield outside of a coroutine");
    }
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, n + 1);
    IrValue **lent = ONE_NEW_N(f->cx->arena, IrValue *, n + 1);
    uint32_t at = 0;
    if (!lw_spread(f, v, v.v ? v.v->ty : ty_void(f->cx), sig->yields, n, &at, parts)) return false;
    if (at != n) return unknown(f, "a yielded value does not fit the coroutine");
    for (uint32_t i = 0; i < n; i++) {
        lent[i] = place_operand(f, parts[i], &sig->yields[i]);
        if (!lent[i]) return false;
    }
    if (!irb_reachable(&f->b)) return true;
    IrBlock *resume = irb_block(&f->b), *unwind = irb_block(&f->b);
    IrSucc ways[2] = {{resume, n, 0}, {unwind, n, 0}};
    irb_inst(&f->b, IR_YIELD_OP, lent, n, &(IrAttrs){.succs = ways, .succ_count = 2}, NULL, 0);
    irb_at(&f->b, unwind);
    lw_leave_to(f, 0, false);
    if (irb_reachable(&f->b)) irb_inst(&f->b, IR_UNWIND_OP, NULL, 0, &(IrAttrs){0}, NULL, 0);
    irb_at(&f->b, resume);
    return true;
}

bool lw_stmt_yield(LwFn *f, const TtStmt *s) {
    const TtExpr *e = s->as.expr;
    LwVal v;
    if (e->lvalue) {
        LwPlace *p = lw_place(f, e);
        IrValue *addr = p ? lw_place_open(f, p, IR_ACCESS_MODIFY) : NULL;
        return addr && yield_value(f, lw_plain(addr));
    }
    return lw_expr(f, e, lw_want(LW_BORROWED), &v) && yield_value(f, v);
}

/* ---- The function around an accessor that we make ---- */

typedef struct Maker {
    LwFn *f;
    const Dcl *storage;
    DclStorage st;
    const Ty *formal;            /* of the property; TY_REF for weak and unowned ones */
    LwPlace *access;             /* the property through its accessors */
    LwPlace *local;              /* the memory of a local variable */
    LwPlace *in_super;           /* the property of the superclass that it overrides, for want of memory of its own */
    bool has_memory;             /* or that property */
    LwVal value;                 /* what a setter got */
    bool in_place;               /* observed, and nobody asks for the old value */
} Maker;

static IrFunc *define(IrModule *m, const Dcl *accessor, const Dcl *storage) {
    OneCx *cx = m->cx;
    const TlFuncRef ref = {.decl = accessor};
    const char *symbol = sym_func(cx, ref);
    const IrSig *sig = tl_sig_of(cx, ref);
    const GenSig *generics = NULL;
    SymLink link;
    bool has_link = false;
    if (!symbol || !sig || !(has_link = sym_link(cx, ref, &link)) || !dcl_sig(cx, storage, &generics)) {
        const char *what = !symbol ? "symbol" : !sig ? "signature" : !has_link ? "linkage" : "generic signature";
        one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, storage->loc,
                   "the %s of an implicit accessor is not known%s", what,
                   symbol && !sig ? one_printf(cx->arena, ", %s", tl_sig_gap(cx, ref)) : "");
        return NULL;
    }
    IrFunc *func = ir_func(m, symbol, link.linkage, sig, accessor);
    if (!func) return NULL;
    func->linkage = link.linkage;
    func->generics = generics;
    func->loc = func->end = storage->loc;
    return func;
}

static const Ty *index_type(LwFn *f, const DclParam *p) {
    const Dcl *array = p->variadic ? dcl_known(f->cx, DCL_K_ARRAY) : NULL;
    if (!p->variadic) return p->type;
    return array ? ty_nominal(f->cx, array, &p->type, 1) : ty_unknown(f->cx);
}

/* The parameters are the new value of a setter, the indexes, and self. */
static bool take_params(Maker *k, bool has_value) {
    LwFn *f = k->f;
    const IrSig *sig = f->func->sig;
    const uint32_t count = sig->param_count;
    uint32_t at = 0;
    LwVal *given = ONE_NEW_N(f->cx->arena, LwVal, count + 1);
    for (uint32_t i = 0; i < count; i++) given[i] = lw_param(f, i);
    LwPlace *p = k->access;
    const Ty *held = place_value_type(k->formal);
    if (has_value) {
        if (!lw_gather(f, given, lw_lowered(f, held, p->pattern), sig->params, count, &at, &k->value)) return false;
        if (!place_adapt(f, &k->value, held, p->pattern, tl_exact())) return false;
    }
    if (k->storage->kind == DCL_SUBSCRIPT) {
        const DclParam *params;
        if (!dcl_params(f->cx, k->storage, &params, &p->arg_count)) return unknown(f, "the parameters of a subscript are not known");
        LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, p->arg_count + 1);
        const Ty **types = ONE_NEW_N(f->cx->arena, const Ty *, p->arg_count + 1);
        const TlPattern pattern = p->ref->subs ? tl_of_decl(f->cx, k->storage) : tl_exact();
        for (uint32_t i = 0; i < p->arg_count; i++) {
            types[i] = index_type(f, &params[i]);
            if (!ty_known(types[i])) return unknown(f, "the type of an index is not known");
            const Ty *lowered = lw_lowered(f, types[i], tl_param(f->cx, pattern, i));
            if (!lw_gather(f, given, lowered, sig->params, count, &at, &args[i])) return false;
        }
        p->args = args;
        p->arg_types = types;
    }
    if (at == count) return true;
    if (at + 1 != count) return unknown(f, "the parameters of an implicit accessor are not known");
    LwVal self = given[at];
    const Dcl *type = dcl_nominal(f->cx, k->storage);
    const Ty *self_type = type ? ty_reduce(f->cx, dcl_self_type(f->cx, k->storage->parent), f->sig) : NULL;
    if (ty_is(self.v->ty, TY_METATYPE) || ty_is_class(f->cx, self.v->ty, f->sig)) { p->self = self; return true; }
    if (!ty_known(self_type)) return unknown(f, "the type of self is not known");
    if (sig->params[at].conv == IR_INDIRECT_INOUT) {
        p->base = lw_place_of_addr(f, self.v, self_type);
        p->base->is_bare = false;
    } else {
        p->base = place_of_value(f, self, self_type);
    }
    return true;
}

/* `super.x` as the tree would have it, for whoever asks which class says so. */
static TtExpr *super_of(LwFn *f, const Ty *own, const Ty *superclass) {
    TtExpr *self = tt_expr(f->cx, TT_E_PLACEHOLDER, own, f->b.loc), *up = tt_expr(f->cx, TT_E_CONVERT, superclass, f->b.loc);
    self->as.hole = tt_new_hole(f->cx);
    up->as.convert.expr = self;
    up->as.convert.how = TT_C_UPCAST;
    return up;
}

/* `override var x { didSet }` has no memory: the property of the superclass takes its place, reached without dispatch, or
 * as a message to the superclass where Objective-C finds it. */
static LwPlace *place_in_superclass(Maker *k) {
    LwFn *f = k->f;
    const Dcl *over = NULL;
    if (!dcl_overridden(f->cx, k->storage, &over) || !over) { unknown(f, "the overridden property is not known"); return NULL; }
    const Dcl *owner = dcl_nominal(f->cx, over);
    const GenSig *sig;
    if (!owner || !dcl_sig(f->cx, over, &sig)) { unknown(f, "the class of the overridden property is not known"); return NULL; }
    const uint32_t message = DCL_F_OBJC | DCL_F_DYNAMIC;
    const bool by_message = (over->flags & message) == message;
    const Ty *self_ty = k->access->self.v ? k->access->self.v->ty : NULL;
    const bool is_meta = ty_is(self_ty, TY_METATYPE);
    const Ty *type = is_meta ? self_ty->as.inner : self_ty;
    while (ty_known(type) && ty_decl(type) != owner) type = ty_superclass(f->cx, type, f->sig);
    if (!ty_known(type)) { unknown(f, "the superclass is not known"); return NULL; }
    const Ty *super_ty = is_meta ? ty_metatype_as(f->cx, ty_metatype(f->cx, type), self_ty->meta) : type;
    LwPlace *p = place_new(f, PLACE_ACCESSOR, k->formal);
    TtRef *ref = ONE_NEW(f->cx->arena, TtRef);
    ref->decl = over;
    if (by_message) ref->dispatch = TT_OBJC_SUPER, ref->base = super_of(f, self_ty, super_ty);
    else if (over->file == UINT32_MAX) ref->dispatch = TT_SUPER, ref->base = super_of(f, self_ty, super_ty);
    ref->subs = sig ? ty_nominal_substs(f->cx, type, f->sig) : NULL;
    if (sig && !ref->subs) { unknown(f, "the arguments of the superclass are not known"); return NULL; }
    if (sig && !by_message) p->pattern = tl_of_decl(f->cx, over);
    p->ref = ref;
    if (!dcl_storage(f->cx, over, &p->storage)) { unknown(f, "it is not known how a property is stored"); return NULL; }
    p->self = lw_plain(irb_cast(&f->b, IR_UPCAST_OP, k->access->self.v, super_ty));
    p->by_entry = true;
    return p;
}

static bool set_up(Maker *k, bool has_value) {
    LwFn *f = k->f;
    OneCx *cx = f->cx;
    const Ty *type = dcl_type(cx, k->storage);
    if (k->storage->kind == DCL_SUBSCRIPT && ty_is(type, TY_FUNC)) type = type->as.func.result;
    if (!ty_known(type)) return unknown(f, "the type of a property is not known");
    k->formal = k->st.is_ref ? ty_ref(cx, k->st.ref, type) : type;

    TtRef *ref = ONE_NEW(cx->arena, TtRef);
    ref->decl = k->storage;
    ref->subs = f->sig ? ty_substs_identity(cx, f->sig) : NULL;
    k->access = place_new(f, PLACE_ACCESSOR, k->formal);
    k->access->ref = ref;
    k->access->storage = k->st;
    if (ref->subs) {
        k->access->pattern = tl_of_decl(cx, k->storage);
        if (k->storage->kind == DCL_SUBSCRIPT) k->access->pattern = tl_result(cx, k->access->pattern);
    }
    if (!take_params(k, has_value) || !place_observed_in_place(f, k->storage, &k->st, &k->in_place)) return false;
    const bool in_super = k->st.observed && (k->storage->flags & DCL_F_OVERRIDE);       /* no memory of its own */
    if (!k->st.stored && !in_super) return true;
    k->has_memory = true;
    if (in_super) k->in_super = place_in_superclass(k);
    return !in_super || k->in_super;
}

/* A global is found anew at each use: its initial value is made when it is first needed, which is after willSet. */
static LwPlace *memory_of(Maker *k) {
    if (k->local) return k->local;
    return k->in_super ? k->in_super : place_of_storage(k->f, k->storage, k->formal, k->access->base, k->access->self);
}

static LwPlace *place_to_read(Maker *k) { return k->has_memory ? memory_of(k) : k->access; }

/* ---- Their bodies ---- */

static bool make_getter(Maker *k) {
    LwWant want = lw_want(LW_OWNED);
    want.pattern = k->access->pattern;
    LwVal v;
    LwPlace *from = place_to_read(k);
    return from && place_read_value(k->f, from, want, &v) && lw_return(k->f, v);
}

static bool has_written(const Maker *k, DclAcc which) { return (k->st.written & PLACE_ACC(which)) != 0; }

/* The old value is read before anything else happens, and only if didSet asks for it. */
static bool make_setter(Maker *k) {
    LwFn *f = k->f;
    if (!k->has_memory) return lw_place_write(f, k->access, k->value);
    LwPlace *memory;
    LwVal old = lw_plain(NULL);
    const bool observes = k->st.observed, needs_old = observes && has_written(k, DCL_DID_SET) && !k->in_place;
    if (needs_old) {
        const DclParam *params;
        uint32_t count = 0;
        const Dcl *did_set = dcl_accessor(f->cx, k->storage, DCL_DID_SET);
        if (!did_set || !dcl_params(f->cx, did_set, &params, &count)) return unknown(f, "the parameter of didSet is not known");
        memory = count ? memory_of(k) : NULL;
        if (count && (!memory || !place_read_value(f, memory, lw_want(LW_OWNED), &old))) return false;
    }
    if (observes && has_written(k, DCL_WILL_SET) && !place_call_observer(f, k->access, DCL_WILL_SET, k->value)) return false;
    if (place_refuse_copying(f, &k->st)) return false;
    memory = memory_of(k);
    if (!memory || !lw_place_write(f, memory, k->value)) return false;
    return !observes || !has_written(k, DCL_DID_SET) || place_call_observer(f, k->access, DCL_DID_SET, old);
}

bool place_set_observed(LwFn *f, LwPlace *p, LwVal value) {
    Maker k = {.f = f, .storage = p->ref->decl, .st = p->storage, .formal = p->formal, .access = p, .local = p->memory,
               .has_memory = true, .value = value};
    return place_observed_in_place(f, k.storage, &k.st, &k.in_place) && make_setter(&k);
}

static bool make_modify(Maker *k) {
    LwFn *f = k->f;
    const bool lends_memory = k->has_memory && (!k->st.observed || k->in_place);
    LwScope scope = lw_scope(f);
    LwPlace *place = lends_memory ? memory_of(k) : k->access;
    if (!lends_memory) place->storage.entry_points &= ~PLACE_ACC(DCL_MODIFY);       /* get and set reach it; this one would call itself */
    IrValue *addr = place ? lw_place_open(f, place, IR_ACCESS_MODIFY) : NULL;
    if (!addr || !yield_value(f, lw_plain(addr))) return false;
    lw_end_scope(f, scope);
    return !(lends_memory && k->in_place) || place_call_observer(f, k->access, DCL_DID_SET, lw_plain(NULL));
}

static bool make_reader(Maker *k) {
    LwWant want = lw_want(LW_BORROWED);
    want.pattern = k->access->pattern;
    LwVal v;
    LwPlace *from = place_to_read(k);
    return from && place_read_value(k->f, from, want, &v) && yield_value(k->f, v);
}

static bool make(IrModule *m, const Dcl *storage, const DclStorage *st, DclAcc which) {
    const Dcl *accessor = dcl_accessor(m->cx, storage, which);
    IrFunc *func = accessor ? define(m, accessor, storage) : NULL;
    if (!func) {
        return accessor ? false : one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, storage->loc,
                                             "an implicit accessor is not known");
    }
    LwFn *f = lw_begin(m, func, storage->loc);
    Maker k = {.f = f, .storage = storage, .st = *st};
    if (f->b.block && set_up(&k, which == DCL_SET)) {
        switch (which) {
        case DCL_GET: make_getter(&k); break;
        case DCL_SET: make_setter(&k); break;
        case DCL_MODIFY: make_modify(&k); break;
        case DCL_READ: make_reader(&k); break;
        default: break;
        }
    }
    return lw_end(f);
}

bool lw_library_modify(IrModule *m, const Dcl *accessor) {
    DclStorage st;
    return dcl_storage(m->cx, accessor->parent, &st) ? make(m, accessor->parent, &st, DCL_MODIFY) :
           one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, one_no_loc(), "it is not known how a property is stored");
}

/* An observed local variable has only this one: reads need none, and nobody else can ask for the others. */
bool lw_observed_setter(LwFn *f, const TtBody *body) {
    Maker k = {.f = f, .storage = body->decl->parent, .has_memory = true};
    const Ty *type = dcl_type(f->cx, k.storage);
    const LwVar *value = body->param_count == 1 ? lw_var(f, body->params[0]) : NULL;
    if (!ty_known(type) || !value || !dcl_storage(f->cx, k.storage, &k.st)) return unknown(f, "an observed variable is not known");
    k.formal = k.st.is_ref ? ty_ref(f->cx, k.st.ref, type) : type;
    k.value = lw_plain(value->addr ? value->addr : value->value);
    TtRef *ref = ONE_NEW(f->cx->arena, TtRef);
    ref->decl = k.storage;
    k.access = place_new(f, PLACE_ACCESSOR, k.formal);
    k.access->ref = ref;
    k.access->storage = k.st;
    return place_observed_in_place(f, k.storage, &k.st, &k.in_place) && make_setter(&k);
}

/* ---- Init accessors ---- */

/* Each field has its own output address. Route explicit returns to the
 * fallthrough exit so each path runs its cleanups without repacking the
 * fields. Only the current body sees the temporary jumps. */
typedef struct InitReturn { TtStmt *stmt; TtExpr *value; } InitReturn;

typedef struct InitExit {
    OneCx *cx;
    TtStmt *target;
    ONE_VEC(InitReturn) returns;
} InitExit;

static bool init_return(void *ctx, const TtStmt *stmt) {
    if (stmt->kind != TT_S_RETURN) return true;
    InitExit *x = ctx;
    TtStmt *s = (TtStmt *)(uintptr_t)stmt;
    if (!x->target) x->target = tt_stmt(x->cx, TT_S_BLOCK, s->loc);
    *ONE_PUSH(x->cx->arena, &x->returns) = (InitReturn){s, s->as.expr};
    if (s->as.expr) {
        TtStmt **items = ONE_NEW_N(x->cx->arena, TtStmt *, 2);
        items[0] = tt_stmt(x->cx, TT_S_EXPR, s->loc);
        items[0]->as.expr = s->as.expr;
        items[1] = tt_stmt(x->cx, TT_S_BREAK, s->loc);
        items[1]->as.target = x->target;
        s->kind = TT_S_BLOCK;
        s->as.block.items = items;
        s->as.block.count = 2;
    } else {
        s->kind = TT_S_BREAK;
        s->as.target = x->target;
    }
    return false;
}

static bool skip_nested(void *ctx, const TtBody *body) { (void)ctx; (void)body; return false; }

static void init_fields(LwFn *f, const TtBody *body) {
    InitExit x = {.cx = f->cx};
    const TtVisit visit = {.ctx = &x, .stmt = init_return, .body = skip_nested};
    for (uint32_t i = 0; i < body->stmt_count; i++) tt_walk_stmt(&visit, body->stmts[i]);
    LwJump done = {0};
    if (x.target) {
        done = lw_jump_here(f);
        lw_push_target(f, x.target, &done, NULL);
    }
    const bool ok = lw_block(f, body->stmts, body->stmt_count, body->end);
    if (x.target) lw_pop_target(f);
    for (uint32_t i = 0; i < x.returns.count; i++) {
        InitReturn r = x.returns.items[i];
        r.stmt->kind = TT_S_RETURN;
        r.stmt->as.expr = r.value;
    }
    if (!ok) return;
    if (done.used) {
        lw_go(f, &done, NULL, 0);
        irb_at(&f->b, done.block);
    }
    if (irb_reachable(&f->b)) lw_leave_to(f, 0, false);
    if (irb_reachable(&f->b)) irb_return(&f->b, NULL);
}

/* `init` of a property: the new value and the properties it reads come in, those it sets are memory without a value. */
bool lw_init_accessor(IrModule *m, const TtBody *body) {
    if (body->refused) return false;
    OneCx *cx = m->cx;
    const Dcl *storage = body->decl->parent;
    DclStorage st;
    IrFunc *func = dcl_storage(cx, storage, &st) ? define(m, body->decl, storage) : NULL;
    if (!func) return false;
    const IrSig *sig = func->sig;
    LwFn *f = lw_begin(m, func, body->loc);
    f->body = body;
    if (sig->result_count != st.initializes.count) {
        unknown(f, "the parameters of an init accessor are not known");
        return lw_end(f);
    }
    const uint32_t count = sig->param_count;
    LwVal *given = ONE_NEW_N(cx->arena, LwVal, count + 1);
    for (uint32_t i = 0; i < count; i++) given[i] = lw_param(f, i);
    uint32_t at = 0;
    const Ty *value_ty = dcl_type(cx, storage);
    LwVal new_val = lw_plain(NULL);
    if (!ty_known(value_ty) || !body->param_count) {
        unknown(f, "the parameters of an init accessor are not known");
        return lw_end(f);
    }
    if (!lw_gather(f, given, lw_lowered(f, value_ty, tl_exact()), sig->params, count, &at, &new_val)) return lw_end(f);
    LwVal *acc_vals = ONE_NEW_N(cx->arena, LwVal, st.accesses.count + 1);
    for (uint32_t i = 0; i < st.accesses.count; i++) {
        const Ty *acc_ty = dcl_type(cx, st.accesses.items[i]);
        if (!ty_known(acc_ty)) {
            unknown(f, "the parameters of an init accessor are not known");
            return lw_end(f);
        }
        if (!lw_gather(f, given, lw_lowered(f, acc_ty, tl_exact()), sig->params, count, &at, &acc_vals[i])) return lw_end(f);
    }
    if (at + 1 != count) {                                   /* trailing self metatype */
        unknown(f, "the parameters of an init accessor are not known");
        return lw_end(f);
    }
    for (uint32_t i = 0; i < st.initializes.count; i++) {
        if (sig->results[i].conv != IR_INDIRECT_OUT) {
            unknown(f, "an init accessor needs a destination for each initialized property");
            return lw_end(f);
        }
        const Dcl *d = st.initializes.items[i];
        lw_bind(f, d, lw_plain(irb_mark_uninit(&f->b, func->blocks.items[0]->params.items[i], IR_UNINIT_OUT, d)));
    }
    for (uint32_t i = 0; i < st.accesses.count; i++) lw_bind(f, st.accesses.items[i], acc_vals[i]);
    lw_bind(f, body->params[0], new_val);
    if (st.initializes.count > 1) init_fields(f, body);
    else if (lw_block(f, body->stmts, body->stmt_count, body->end)) lw_return(f, lw_plain(NULL));
    return lw_end(f);
}

/* ---- Which ones ---- */

/* Written bodies precede the implicit accessors. Only the setter and
 * modify in this file call observers, even when other files may inline
 * code that uses the property. Keep the property's own linkage intact. */
static void local_observer(IrModule *m, const Dcl *storage, DclAcc which) {
    const Dcl *observer = dcl_accessor(m->cx, storage, which);
    const char *name = observer ? sym_func(m->cx, (TlFuncRef){.decl = observer}) : NULL;
    IrFunc *body = name ? ir_find_func(m, name) : NULL;
    if (body && body->decl == observer && !body->is_declaration &&
        (body->linkage == IR_PUBLIC || body->linkage == IR_HIDDEN)) body->linkage = IR_PRIVATE;
}

/* All that another file may ask for, as stock does when it compiles file by file or for tests. For a whole module it leaves
 * out each `modify` that is neither public, in a table, nor used. */
bool lw_accessors(IrModule *m, const Dcl *storage) {
    OneCx *cx = m->cx;
    static const DclAcc all[] = {DCL_GET, DCL_SET, DCL_MODIFY, DCL_READ};
    if (storage->parent && storage->parent->kind == DCL_PROTOCOL) return true;
    DclStorage st;
    if (!dcl_storage(cx, storage, &st)) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, storage->loc, "it is not known how a property is stored");
    }
    if (st.observed && sym_has_attr(storage, "@usableFromInline")) {
        if (st.written & PLACE_ACC(DCL_WILL_SET)) local_observer(m, storage, DCL_WILL_SET);
        if (st.written & PLACE_ACC(DCL_DID_SET)) local_observer(m, storage, DCL_DID_SET);
    }
    bool ok = true;
    for (uint32_t i = 0; i < sizeof all / sizeof *all; i++) {
        const uint32_t bit = PLACE_ACC(all[i]);
        if (!(st.entry_points & bit) || (st.written & bit)) continue;
        if (!one_use(cx, ONE_LOWER, ONE_CAP_ACCESSORS, storage->loc) || !make(m, storage, &st, all[i])) ok = false;
    }
    return ok;
}
