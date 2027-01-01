/*
 * lw_init.c: inits that have a body.
 *
 *   struct, enum, protocol extension   one function (fC). `self` is a variable; what it holds at the end is returned
 *   class, convenience                 the same: self.init puts the object into the variable
 *   class, designated                  fC makes the object and calls fc. fc gets it without its fields being set
 *
 * In fc of a class without superclass the object itself is marked as not initialized. With a superclass it stands in a
 * variable: super.init takes it out and puts back what it returns.
 *
 * Every body ends in one of two blocks: one hands out `self`, the other returns nil. The way out of the variable, half
 * initialized or not, is the business of the initialization pass.
 */
#include "lw_whole.h"
#include "tt_priv.h"
#include "lw_foreign.h"
#include "ck.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); these lines go when they are there. */
bool lw_file_id(LwFn *f, StrView *out);
bool lw_library_literal(LwFn *f, TtExprKind kind, StrView text, DclKnown type, LwWant want, LwVal *out);

/* ---- The two ways out ---- */

static const TtStmt way_out = {.kind = TT_S_BLOCK};          /* names the pair of blocks for lw_target */

typedef struct Exits { LwJump done, fail; } Exits;

static void open_exits(LwFn *f, Exits *x, bool failable) {
    *x = (Exits){.done = lw_jump_here(f)};
    if (failable) x->fail = lw_jump_here(f);
    lw_push_target(f, &way_out, &x->done, &x->fail);
}

static bool leave(LwFn *f, bool with_nil) {
    LwJump *to = lw_target(f, &way_out, with_nil);
    if (!to || !to->block) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, f->b.loc, "a return that this init or deinit cannot have");
    lw_go(f, to, NULL, 0);
    return true;
}

bool lw_init_return(LwFn *f, const TtStmt *s) {
    if (s->as.expr && !ty_is_void(s->as.expr->ty)) return leave(f, true);
    if (s->as.expr) {
        LwVal ignored;
        if (!lw_expr(f, s->as.expr, lw_want(LW_IGNORE), &ignored)) return false;
    }
    return leave(f, false);
}

/* The body of a deinit; what follows it runs after a `return` as well. */
bool wf_run_deinit(LwFn *f, const TtBody *body) {
    Exits x;
    open_exits(f, &x, false);
    if (!lw_block(f, body->stmts, body->stmt_count, body->end)) return false;
    lw_go(f, &x.done, NULL, 0);
    lw_pop_target(f);
    irb_at(&f->b, x.done.used ? x.done.block : NULL);
    return true;
}

static bool implied_super(LwFn *f, const Ty *super);

static bool return_nil(LwFn *f) {
    const IrSlotTy *slot = &f->func->sig->results[0];
    const Dcl *none = wf_optional_case(f, false);
    if (!none) return false;
    if (!ir_conv_is_addr(slot->conv)) return lw_return(f, lw_plain(irb_enum(&f->b, slot->ty, none, NULL)));
    IrValue *out = f->func->blocks.items[0]->params.items[0];
    irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &out, 1, &(IrAttrs){.decl = none}, NULL, 0);
    return lw_return(f, lw_plain(NULL));
}

bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */

/* `self`: the variable, or the object. It is copied, and the cleanups destroy the original; or moved if it has to be. */
static bool return_self(LwFn *f, IrValue *self, bool failable) {
    const uint8_t how = lw_can_copy(f, self->ty) ? IR_F_COPY : IR_F_TAKE;
    const Dcl *some = failable ? wf_optional_case(f, true) : NULL;
    if (failable && !some) return false;
    if (self->is_addr && lw_class(f, self->ty).address_only) {
        if (!failable && how == IR_F_COPY) return lw_return(f, lw_plain(self));
        IrValue *out = f->func->blocks.items[0]->params.items[0];
        const IrAttrs at = {.decl = some};
        if (!failable) {
            irb_copy_addr(&f->b, self, out, IR_F_INIT | IR_F_TAKE);
            return lw_return(f, lw_plain(NULL));
        }
        irb_copy_addr(&f->b, self, irb_inst(&f->b, IR_INIT_ENUM_DATA_ADDR_OP, &out, 1, &at, NULL, 0)->results[0], how == IR_F_TAKE ? IR_F_INIT | IR_F_TAKE : IR_F_INIT);
        irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &out, 1, &at, NULL, 0);
        return lw_return(f, lw_plain(NULL));
    }
    IrValue *v = self->is_addr ? irb_load(&f->b, self, how) : irb_copy(&f->b, self);
    if (failable) v = irb_enum(&f->b, f->func->sig->results[0].ty, some, v);
    return lw_return(f, lw_own(f, v));
}

/* `super`: super.init() is still to be called. Each `return` leads there too, and the variables of the body are gone. */
static bool close_exits(LwFn *f, Exits *x, IrValue *self, const Ty *super, bool failable) {
    lw_go(f, &x->done, NULL, 0);
    irb_at(&f->b, x->done.used ? x->done.block : NULL);
    if (super && x->done.used && !implied_super(f, super)) return false;
    lw_pop_target(f);
    if (irb_reachable(&f->b) && !return_self(f, self, failable)) return false;
    if (failable && x->fail.used) {
        irb_at(&f->b, x->fail.block);
        if (!return_nil(f)) return false;
    }
    return true;
}

/* ---- self ---- */

/* Memory for `self`, in a box if a closure shares it. It is also found under the init, whatever a body calls it. */
static IrValue *self_variable(LwFn *f, const Dcl *self, const Ty *ty, IrUninit kind) {
    IrValue *box = lw_is_shared(f, self) ? irb_alloc_box(&f->b, ty, self) : NULL;
    IrValue *memory = box ? irb_project_box(&f->b, box, ty) : irb_alloc_stack(&f->b, ty, self);
    if (!box) lw_push_dealloc(f, memory);
    IrValue *marked = irb_mark_uninit(&f->b, memory, kind, self);
    if (box) lw_push_destroy(f, box);
    else lw_push_destroy_addr(f, marked);
    lw_bind(f, f->func->decl, lw_plain(marked));
    lw_bind(f, self, lw_plain(marked));
    LwVar *var = lw_var(f, self);
    var->box = box;
    var->uninit = true;
    return marked;
}

static const Dcl *self_of(const TtBody *body) { return body->has_self ? body->params[body->param_count - 1] : NULL; }

/* The type of the instance, without the mark of a dynamic Self. */
static const Ty *instance_type(OneCx *cx, const Dcl *self) {
    const Ty *t = dcl_type(cx, self);
    return ty_is(t, TY_SELF) ? t->as.inner : t;
}

/* ---- Does a body call an init on self? ---- */

typedef struct Search { bool found; } Search;

static bool look_at(void *ctx, const TtExpr *e) {
    Search *s = ctx;
    const TtRef *callee = e->kind == TT_E_CALL ? &e->as.call.callee : NULL;
    if (callee && callee->decl && callee->decl->kind == DCL_INIT && !callee->allocating) s->found = true;
    return !s->found;
}

static bool stay_out(void *ctx, const TtBody *closure) { (void)ctx; (void)closure; return false; }

static bool calls_init_on_self(const TtBody *body) {
    Search s = {false};
    const TtVisit v = {.ctx = &s, .expr = look_at, .body = stay_out};
    for (uint32_t i = 0; i < body->stmt_count && !s.found; i++) tt_walk_stmt(&v, body->stmts[i]);
    return s.found;
}

/* ---- self.init and super.init ---- */

typedef struct Forced { const TtExpr *call; bool found, is_implicit; } Forced;

static bool look_for_force(void *ctx, const TtExpr *e) {
    Forced *s = ctx;
    const bool is_implicit = e->kind == TT_E_CONVERT && e->as.convert.how == TT_C_IUO;
    if (e->kind != TT_E_FORCE && !is_implicit) return !s->found;
    const TtExpr *inner = is_implicit ? e->as.convert.expr : e->as.unary;
    while (inner->kind == TT_E_TRY || inner->kind == TT_E_AWAIT) inner = inner->as.unary;
    if (inner == s->call) *s = (Forced){.call = inner, .found = true, .is_implicit = is_implicit};
    return !s->found;
}

/* Is it `self.init(..)!`? The `!` itself comes too late: self has to be there behind it. */
static bool is_forced(const LwFn *f, const TtExpr *call, bool *is_implicit) {
    Forced s = {.call = call};
    const TtVisit v = {.ctx = &s, .expr = look_for_force, .body = stay_out};
    for (uint32_t i = 0; i < f->body->stmt_count && !s.found; i++) tt_walk_stmt(&v, f->body->stmts[i]);
    *is_implicit = s.is_implicit;
    return s.found;
}

/* The way for nil first, while nothing of the other one is open: it ends the init, or the program if `forced`. True:
 * it is at the payload now. */
static bool unwrap(LwFn *f, LwVal v, bool forced, bool is_implicit, SrcLoc loc, LwVal *payload) {
    const Dcl *some = wf_optional_case(f, true), *none = wf_optional_case(f, false);
    if (!some || !none) return false;
    IrValue *whole = v.v;
    const Ty *held = whole->ty->as.nominal.args[0];
    const IrCase cases[2] = {{.decl = some}, {.decl = none}};
    IrBlock *const blocks[2] = {irb_block(&f->b), irb_block(&f->b)};
    IrValue *given = NULL;
    if (whole->is_addr) lw_cleanup_off(f, v.cleanup);
    else whole = lw_forward(f, v);
    if (!whole->is_addr) given = irb_param(&f->b, blocks[0], held, false, lw_class(f, held).trivial ? IR_NONE : IR_OWNED);
    irb_switch_enum(&f->b, whole, cases, blocks, 2);
    irb_at(&f->b, blocks[1]);
    if (forced ? !lw_unexpected_nil(f, loc, is_implicit) : !leave(f, true)) return false;
    irb_at(&f->b, blocks[0]);
    if (!given) given = irb_inst(&f->b, IR_TAKE_ENUM_DATA_ADDR_OP, &whole, 1, &(IrAttrs){.decl = some}, NULL, 0)->results[0];
    *payload = lw_own(f, given);
    return true;
}

/* What the other init has made becomes self. */
static void give_self(LwFn *f, LwVal made, IrValue *self, bool of_super) {
    if (of_super) {
        IrValue *object = lw_forward(f, made);
        if (object->ty != self->ty) object = irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, object, self->ty);
        irb_store(&f->b, object, self, IR_F_INIT);
    } else if (made.v->is_addr) {
        lw_cleanup_off(f, made.cleanup);
        irb_copy_addr(&f->b, made.v, self, IR_F_TAKE);
    } else {
        irb_assign(&f->b, lw_forward(f, made), self);
    }
}

static TtExpr *placeholder(LwFn *f, uint32_t hole, const Ty *ty, SrcLoc loc) {
    TtExpr *e = tt_expr(f->cx, TT_E_PLACEHOLDER, ty, loc);
    e->as.hole = hole;
    return e;
}

/* The metatype that an init which delegates was called on; the bodies of fc have the object there. */
static IrValue *own_metatype(LwFn *f) {
    const Dcl *last = self_of(f->body);
    const LwVar *var = last ? lw_var(f, last) : NULL;
    return var && var->value && ty_is(var->value->ty, TY_METATYPE) ? var->value : NULL;
}

/* The body of an init that delegates and that Objective-C can call: the object is there already. */
static bool has_object_to_give(LwFn *f, const TtExpr *call) {
    const Dcl *init = f->func->decl, *owner = init && init->kind == DCL_INIT ? dcl_nominal(f->cx, init) : NULL;
    return owner && owner->kind == DCL_CLASS && init->flags & DCL_F_CONVENIENCE && !call->as.call.callee.allocating &&
           !own_metatype(f);
}

/* The class of the object in `self`, which stays where it is. */
static IrValue *class_of_self(LwFn *f, IrValue *self) {
    IrValue *object = irb_load_borrow(&f->b, self);
    const IrAttrs at = {.ty = ty_metatype_as(f->cx, ty_metatype(f->cx, self->ty), TY_META_THICK)};
    IrValue *cls = irb_inst(&f->b, IR_VALUE_METATYPE_OP, &object, 1, &at, NULL, 0)->results[0];
    irb_end_borrow(&f->b, object);
    return cls;
}

/* The same call as an ordinary one that returns what it made. */
static TtExpr *as_plain_call(LwFn *f, const TtExpr *e, const Ty *instance, IrValue *metatype) {
    TtExpr *copy = ONE_NEW(f->cx->arena, TtExpr);
    *copy = *e;
    TtRef *callee = &copy->as.call.callee;
    if (callee->base) instance = callee->base->ty;
    if (ty_is(instance, TY_SELF)) instance = instance->as.inner;
    copy->ty = ty_wrapped(f->cx, e->ty) ? ty_optional(f->cx, instance) : instance;
    if (!metatype) {
        callee->base = placeholder(f, LW_LATE_SELF, instance, e->loc);
        return copy;
    }
    callee->allocating = true;
    callee->delegates = true;
    callee->base = NULL;                                     /* a thin metatype is made at the call */
    if (metatype->ty->meta != TY_META_THIN) {
        const uint32_t hole = tt_new_hole(f->cx);
        lw_bind_hole(f, hole, lw_plain(metatype));
        callee->base = placeholder(f, hole, ty_metatype(f->cx, instance), e->loc);
    }
    return copy;
}

/* A failable one that stands alone as a statement ends the init around it when it gives nil. */
bool lw_init_call(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const LwVar *var = lw_var(f, f->func->decl);
    *out = lw_plain(NULL);
    if (!var || !var->addr) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, e->loc, "self.init or super.init where self cannot be set");
    }
    IrValue *self = var->addr, *metatype = own_metatype(f);
    /* Objective-C's inits take the object. The others make one of their own, and this one is not needed. */
    const bool gives = has_object_to_give(f, e), sends = gives && e->as.call.callee.decl->flags & DCL_F_OBJC;
    if (gives && !sends) metatype = class_of_self(f, self);
    TtExpr *call = as_plain_call(f, e, instance_type(f->cx, self_of(f->body)), metatype);
    if (sends) call->as.call.callee.dispatch = TT_OBJC;
    LwVal made;
    if (!lw_expr(f, call, lw_want(LW_OWNED), &made)) return false;
    if (!irb_reachable(&f->b)) return true;
    if (!ty_wrapped(f->cx, e->ty)) {
        give_self(f, made, self, !metatype);
        return true;
    }
    bool is_implicit = false;
    bool forced = want.use != LW_IGNORE && is_forced(f, e, &is_implicit);
    if (!forced && want.use == LW_IGNORE && !(f->func->decl->flags & DCL_F_FAILABLE) &&
        e->as.call.callee.decl && (e->as.call.callee.decl->flags & DCL_F_IUO)) {
        forced = true;
        is_implicit = true;
    }
    if (want.use != LW_IGNORE && !forced) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ERRORS, e->loc, "try? before a self.init or super.init that can fail");
    }
    LwVal payload;
    if (!unwrap(f, made, forced, is_implicit, e->loc, &payload)) return false;
    give_self(f, payload, self, !metatype);
    if (!forced) return true;
    const Dcl *some = wf_optional_case(f, true);
    *out = lw_plain(irb_enum(&f->b, lw_type(f, e->ty), some, irb_tuple(&f->b, ty_void(f->cx), NULL, 0)));
    return true;
}

bool lw_init_self(LwFn *f, const Ty *formal, LwVal *out) {
    const LwVar *var = lw_var(f, f->func->decl);
    if (!var || !var->addr) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLASSES, f->b.loc, "super.init where there is no object");
    IrValue *object = irb_load(&f->b, var->addr, IR_F_TAKE);
    const Ty *super = lw_type(f, formal);
    *out = lw_own(f, object->ty == super ? object : irb_cast(&f->b, IR_UPCAST_OP, object, super));
    return true;
}

/* ---- super.init() that nobody wrote ---- */

/* `private` in a class hides an init from its subclasses, unless they stand inside of it. */
static bool hides_init(LwFn *f, const Dcl *init) {
    const Dcl *here = f->body->decl;
    if (!init->ast || !(init->ast->mods & (MOD_PRIVATE | MOD_FILEPRIVATE))) return false;
    if (init->file != here->file) return true;
    if (init->ast->mods & MOD_FILEPRIVATE) return false;
    for (const Dcl *d = here->parent; d; d = d->parent) if (d == init->parent) return false;
    return true;
}

/* An init that nobody calls is only called for the user if the superclass has no other designated one, and if it needs no
 * arguments. NULL with `known`: there is none, and the initialization pass says that super.init was not called. */
static const Dcl *only_init(LwFn *f, const Dcl *super, bool *known) {
    DclList inits;
    const Dcl *only = NULL;
    *known = dcl_lookup(f->cx, super, sv_from_cstr("init"), &inits);
    for (uint32_t i = 0; *known && i < inits.count; i++) {
        const Dcl *d = inits.items[i];
        if (d->kind != DCL_INIT || (d->flags & DCL_F_CONVENIENCE) || hides_init(f, d) ||
            !dcl_sees(d, f->body->decl)) continue;
        if (only) return NULL;
        only = d;
    }
    const DclParam *params;
    uint32_t count;
    if (!only || !dcl_params(f->cx, only, &params, &count)) {        /* none of its own: it has those of its superclass */
        *known = false;
        return NULL;
    }
    for (uint32_t i = 0; i < count; i++) if (params[i].def == DCL_DEF_NONE && !params[i].variadic) return NULL;
    if ((only->flags & DCL_F_FAILABLE) && !(f->body->decl->flags & DCL_F_FAILABLE)) return NULL;
    return only;
}

static bool default_args(LwFn *f, const Dcl *init, const Ty *super, const Ty *type, const Substs *subs, TtExpr *call) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(f->cx, init, &params, &count)) return false;
    const Dcl *owner = dcl_default_owner(f->cx, init);
    const Substs *owner_subs = NULL;
    if (owner == init) {
        owner_subs = subs;
    } else {
        const GenSig *owner_sig = NULL, *cls_sig = NULL;
        const Dcl *target = dcl_nominal(f->cx, owner);
        if (!dcl_sig(f->cx, owner, &owner_sig)) return false;
        if (owner_sig) {
            const Ty *at = super;
            while (ty_known(at) && ty_decl(at) != target) at = ty_superclass(f->cx, at, f->sig);
            if (!target || !ty_known(at) || !dcl_sig(f->cx, target, &cls_sig) || owner_sig != cls_sig ||
                !(owner_subs = ty_nominal_substs(f->cx, at, f->sig))) {
                return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, call->loc,
                                 "the substitutions of an inherited default argument are not known");
            }
        }
    }
    TtArg *args = ONE_NEW_N(f->cx->arena, TtArg, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].def != DCL_DEF_GENERATOR || params[i].variadic) {
            return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_CLASSES, call->loc, "super.init that nobody wrote has an argument that is evaluated here");
        }
        TtExpr *e = tt_expr(f->cx, TT_E_DEFAULT_ARG, type->as.func.params[i].type, call->loc);
        e->as.default_arg.func = owner;
        e->as.default_arg.param = i;
        e->as.default_arg.subs = owner_subs;
        args[i] = (TtArg){.kind = TT_ARG_VALUE, .expr = e};
    }
    call->as.call.args = args;
    call->as.call.arg_count = count;
    return true;
}

/* It has to be written if it throws or waits and this init does not. */
static bool fits_around(LwFn *f, const Ty *type) {
    const Dcl *here = f->body->decl;
    const char *what = type->as.func.thrown && !(here->flags & DCL_F_THROWS) ? "a throwing" :
                       type->as.func.async && !(here->flags & DCL_F_ASYNC) ? "an async" : NULL;
    if (!what) return true;
    return lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_CLASSES, here->loc, "missing call to superclass's initializer; 'super.init' is %s "
                     "initializer and requires either an explicit call or that this initializer is also marked as '%s'", what,
                     what[1] == ' ' ? "throws" : "async");
}

static bool implied_super(LwFn *f, const Ty *super) {
    const SrcLoc loc = f->func->end;
    bool known = false;
    const Dcl *cls = ty_decl(super), *init = cls ? only_init(f, cls, &known) : NULL;
    if (!known) return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, loc, "the init() of the superclass is not known");
    if (!init) return true;
    const Substs *subs = ty_nominal_substs(f->cx, super, f->sig);
    const Ty *type = dcl_type(f->cx, init);
    const Ty *unit = ty_void(f->cx);
    TtExpr *e = tt_expr(f->cx, TT_E_CALL, init->flags & DCL_F_FAILABLE ? ty_optional(f->cx, unit) : unit, loc);
    e->as.call.callee = (TtRef){.decl = init, .subs = subs, .base = placeholder(f, LW_LATE_SELF, super, loc),
                                .dispatch = dcl_foreign(f->cx, cls) ? TT_OBJC_SUPER : TT_DIRECT};
    e->as.call.func_type = subs ? ty_subst(f->cx, type, subs, f->sig) : type;
    e->as.call.can_throw = ty_is(type, TY_FUNC) && type->as.func.thrown;
    if (!ty_is(e->as.call.func_type, TY_FUNC) || !fits_around(f, e->as.call.func_type)) return false;
    if (!default_args(f, init, super, e->as.call.func_type, subs, e)) return false;
    LwVal nothing;
    return lw_init_call(f, e, lw_want(LW_IGNORE), &nothing);
}

/* ---- Structs, enums, and classes that delegate ---- */

/* Others may see the layout of a struct of another module only through its own inits, and through those not
 * either if they are copied into a program while the layout may still change. */
static bool delegates(OneCx *cx, const TtBody *body, const Dcl *init, const Dcl *owner) {
    if (owner->kind != DCL_STRUCT || calls_init_on_self(body)) return true;
    /* The body of a library that others contain: such an init says `self = ` something, or it could not be read outside. */
    if (dcl_module_of(owner) != dcl_this_module(cx) && owner->flags & DCL_F_RESILIENT) return true;
    return dcl_module_of(owner) != dcl_module_of(init) && dcl_module_of(init) == dcl_this_module(cx);
}

/* `self` of the body is no parameter of the function: what stands there has the type `ty`. */
static TtBody *with_self(OneCx *cx, const TtBody *body, const Dcl *init, const Ty *ty) {
    TtBody *copy = ONE_NEW(cx->arena, TtBody);
    const Dcl **params = ONE_NEW_N(cx->arena, const Dcl *, body->param_count);
    *copy = *body;
    for (uint32_t i = 0; i + 1 < body->param_count; i++) params[i] = body->params[i];
    params[body->param_count - 1] = wf_param(cx, init, "self", ty);
    copy->params = params;
    return copy;
}

static bool value_init(IrModule *m, const TtBody *body, const Dcl *init, const Dcl *owner) {
    OneCx *cx = m->cx;
    const Dcl *self = self_of(body);
    const Ty *instance = instance_type(cx, self);
    const bool delegating = delegates(cx, body, init, owner), failable = (init->flags & DCL_F_FAILABLE) != 0;
    LwFn *f = wf_open(m, (TlFuncRef){.decl = init, .entry = TL_ENTRY_ALLOC}, body->sig, body->loc, body->end);
    if (!f) return false;
    if (!f->b.block || !lw_bind_params(f, with_self(cx, body, init, ty_metatype(cx, instance)))) return lw_end(f);
    if (f->func->sig->async) lw_hop_back(f);
    IrValue *var = self_variable(f, self, lw_type(f, instance), delegating ? IR_UNINIT_DELEGATING_SELF : IR_UNINIT_ROOT_SELF);
    Exits x;
    open_exits(f, &x, failable);
    if (delegating || wf_set_initials(f, init, owner, var)) {
        if (lw_block(f, body->stmts, body->stmt_count, body->end)) close_exits(f, &x, var, NULL, failable);
    }
    return lw_end(f);
}

/* ---- Designated inits of classes ---- */

/* An object of a class that descends from one of Objective-C is made by its runtime. */
static bool class_facts(OneCx *cx, const Dcl *cls, bool *has_super, bool *is_objc) {
    *has_super = *is_objc = false;
    for (const Dcl *c = cls; c;) {
        const Ty *super;
        if (dcl_foreign(cx, c)) *is_objc = true;
        if (!dcl_superclass(cx, c, &super)) {
            return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, cls->loc, "the superclass of a class is not known");
        }
        if (super && c == cls) *has_super = true;
        c = super && !*is_objc ? ty_decl(super) : NULL;
    }
    return true;
}

/* An init that Objective-C dispatches may be another one in a class made at run time, which `Self` then is. */
static bool send_init(LwFn *f, const Dcl *init, LwVal *args, uint32_t count, const Ty *result, LwVal *out) {
    const GenSig *generics = f->func->sig->generics;                /* those of the class: Objective-C knows no others */
    const TtRef ref = {.decl = init, .subs = generics ? ty_substs_identity(f->cx, generics) : NULL, .dispatch = TT_OBJC,
                       .allocating = true};
    const LwForeignCall call = {.ref = &ref, .can_throw = f->func->sig->error != NULL, .result = result};
    return lw_apply_foreign(f, &call, args, count, lw_want(LW_OWNED), out);
}

static IrValue *allocate_as(LwFn *f, IrValue *metatype, const Ty *instance) {
    const Ty *to = ty_metatype_as(f->cx, ty_metatype(f->cx, instance), TY_META_OBJC);
    IrValue *cls = irb_cast(&f->b, IR_THICK_TO_OBJC_META_OP, metatype, to);
    const IrAttrs at = {.ty = instance, .flags = IR_F_OBJC};
    return irb_inst(&f->b, IR_ALLOC_REF_DYNAMIC_OP, &cls, 1, &at, NULL, 0)->results[0];
}

/* What an extension adds is always dispatched by Objective-C. */
static bool is_dispatched_by_objc(const Dcl *init) {
    const bool added = init->parent && init->parent->kind == DCL_EXTENSION && !(init->flags & DCL_F_FINAL);
    return init->flags & DCL_F_OBJC && (added || init->flags & DCL_F_DYNAMIC);
}

/* The runtime chooses the proxy allocation size and initializes the remote actor
 * header. Its storage need only extend to the end of the actor system field. */
static IrValue *remote_object(LwFn *f, const Ty *instance) {
    OneCx *cx = f->cx;
    const Ty *meta = ty_metatype_as(cx, ty_metatype(cx, instance), TY_META_THICK);
    const IrSlotTy arg = {.ty = ty_builtin(cx, "RawPointer"), .conv = IR_IN_TRIVIAL};
    const IrSlotTy out = {.ty = ty_builtin(cx, "NativeObject"), .conv = IR_OUT_OWNED};
    const IrSig sig = {.rep = IR_REP_THIN, .params = &arg, .param_count = 1, .results = &out, .result_count = 1};
    IrFunc *fn = ir_func(f->m, "swift_distributedActor_remote_initialize", IR_EXTERNAL, ir_sig(cx, &sig), NULL);
    if (!fn) return NULL;
    IrValue *metadata = irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, irb_metatype(&f->b, meta), arg.ty);
    IrValue *object = irb_apply(&f->b, irb_func_ref(&f->b, fn), NULL, &metadata, 1, 0);
    return irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, object, lw_type(f, instance));
}

static bool making_init(IrModule *m, const TtBody *body, const Dcl *init, const Ty *instance, bool is_objc) {
    OneCx *cx = m->cx;
    LwFn *f = wf_open(m, (TlFuncRef){.decl = init, .entry = TL_ENTRY_ALLOC}, body->sig, body->loc, body->end);
    if (!f) return false;
    if (!f->b.block) return lw_end(f);
    uint32_t count;
    LwVal *args = wf_params(f, &count), v;
    const Ty *result = init->flags & DCL_F_FAILABLE ? ty_optional(cx, instance) : instance;
    if (is_objc && is_dispatched_by_objc(init)) {
        if (send_init(f, init, args, count, result, &v)) lw_return(f, v);
        return lw_end(f);
    }
    if (init->ast && init->ast->as.func_decl.remote_proxy_init) {
        IrValue *object = remote_object(f, instance);
        if (!object) return lw_end(f);
        args[count - 1] = lw_own(f, object);
    } else if (is_objc && (init->flags & (DCL_F_REQUIRED | DCL_F_CONVENIENCE))) {
        args[count - 1] = lw_own(f, allocate_as(f, args[count - 1].v, lw_type(f, instance)));
    } else {
        const IrAttrs at = {.ty = lw_type(f, instance), .flags = is_objc ? IR_F_OBJC : 0u};
        args[count - 1] = lw_own(f, irb_inst(&f->b, IR_ALLOC_REF_OP, NULL, 0, &at, NULL, 0)->results[0]);
    }
    const Substs *subs = body->sig ? ty_substs_identity(cx, body->sig) : NULL;
    if (wf_call(f, (TlFuncRef){.decl = init, .entry = TL_ENTRY_INIT}, subs, args, count, result, lw_want(LW_OWNED), &v)) {
        lw_return(f, v);
    }
    return lw_end(f);
}

/* The executor is there before anybody may ask for it. */
static void make_default_actor(LwFn *f, IrValue *object) {
    IrValue *borrow = irb_borrow(&f->b, object);
    irb_builtin(&f->b, "initializeDefaultActor", NULL, ty_void(f->cx), &borrow, 1);
    irb_end_borrow(&f->b, borrow);
}

/* The object of this function, marked. In memory if there is a superclass that will take it. */
static IrValue *mark_object(LwFn *f, const Dcl *self, bool has_super) {
    IrValue *object = lw_forward(f, lw_param(f, f->func->sig->param_count - 1));
    if (has_super) {
        IrValue *var = self_variable(f, self, object->ty, IR_UNINIT_DERIVED_SELF);
        irb_store(&f->b, object, var, IR_F_INIT);
        return var;
    }
    if (dcl_nominal(f->cx, f->func->decl)->flags & DCL_F_DEFAULT_ACTOR) make_default_actor(f, object);
    LwVal marked = lw_own(f, irb_mark_uninit(&f->b, object, IR_UNINIT_ROOT_SELF, self));
    lw_bind(f, self, marked);
    return marked.v;
}

/* A class that writes inits of its own does not inherit those of its superclass, but still has a slot for each. Whoever
 * gets there through a metatype is told so, and the program stops. No field is touched. */
static bool stop_unimplemented(LwFn *f, const Dcl *init, const Dcl *cls) {
    OneCx *cx = f->cx;
    const char *name = one_printf(cx->arena, "%s.%.*s", cx->options->module_name, (int)cls->name.len, cls->name.ptr);
    OneText labels = {.arena = cx->arena};
    const DclParam *params;
    uint32_t count;
    StrView file;
    if (!dcl_params(cx, init, &params, &count)) {
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, init->loc, "the parameters of an init that nobody wrote are not known");
    }
    if (!lw_file_id(f, &file)) return false;
    one_text(&labels, "init(");
    for (uint32_t i = 0; i < count; i++) {
        const StrView label = params[i].label;
        one_text(&labels, "%.*s:", label.len ? (int)label.len : 1, label.len ? label.ptr : "_");
    }
    one_text(&labels, ")");
    const StrView texts[] = {sv_from_cstr(name), sv_make(labels.items, labels.count), file};
    const uint32_t place[] = {cls->loc.line, cls->loc.col};
    LwVal args[5], never;
    for (uint32_t i = 0; i < 3; i++) {
        if (!lw_library_literal(f, TT_E_STRING, texts[i], DCL_K_STATIC_STRING, lw_want(LW_OWNED), &args[i])) return false;
    }
    for (uint32_t i = 0; i < 2; i++) {
        const StrView number = sv_from_cstr(one_printf(cx->arena, "%u", place[i]));
        if (!lw_library_literal(f, TT_E_INT, number, DCL_K_UINT, lw_want(LW_OWNED), &args[3 + i])) return false;
    }
    return lw_call_decl(f, dcl_known(cx, DCL_K_UNIMPLEMENTED_INIT), NULL, args, 5, lw_want(LW_IGNORE), &never);
}

static bool filling_init(IrModule *m, const TtBody *body, const Dcl *init, const Dcl *cls, const Ty *instance, bool has_super) {
    LwFn *f = wf_open(m, (TlFuncRef){.decl = init, .entry = TL_ENTRY_INIT}, body->sig, body->loc, body->end);
    if (!f) return false;
    if (f->b.block && init->ast && init->ast->as.func_decl.remote_proxy_init) {
        uint32_t count;
        LwVal *args = wf_params(f, &count);
        DclList fields;
        if (count != 3 || !dcl_fields(f->cx, cls, &fields) || fields.count < 2) {
            lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACTORS, body->loc, "remote actor without identity and system");
            return lw_end(f);
        }
        IrValue *self = irb_borrow(&f->b, args[2].v);
        for (uint32_t i = 0; i < 2; i++) wf_store_first(f, args[i], irb_field(&f->b, self, fields.items[i]));
        irb_end_borrow(&f->b, self);
        lw_return(f, args[2]);
        return lw_end(f);
    }
    if (!f->b.block || !lw_bind_params(f, body)) return lw_end(f);
    /* The pass goes over to the actor when it is complete. */
    const bool on_itself = body->iso.kind == DCL_ISO_SELF;
    if (f->func->sig->async && on_itself) lw_hop(f, (DclIso){.kind = DCL_ISO_NONE}, NULL);
    else if (f->func->sig->async) lw_hop_back(f);
    if (dcl_init_traps(init)) {
        stop_unimplemented(f, init, cls);
        return lw_end(f);
    }
    const bool failable = (init->flags & DCL_F_FAILABLE) != 0;
    IrValue *self = mark_object(f, self_of(body), has_super);
    Exits x;
    open_exits(f, &x, failable);
    const Ty *super = has_super && !calls_init_on_self(body) ? ty_superclass(m->cx, instance, body->sig) : NULL;
    if (wf_set_initials(f, init, cls, self) && lw_block(f, body->stmts, body->stmt_count, body->end)) close_exits(f, &x, self, super, failable);
    return lw_end(f);
}

/* An init that delegates and that Objective-C can call: its body gets the object, as that of a designated one does. */
static bool handing_init(IrModule *m, const TtBody *body, const Dcl *init) {
    LwFn *f = wf_open(m, (TlFuncRef){.decl = init, .entry = TL_ENTRY_INIT}, body->sig, body->loc, body->end);
    if (!f) return false;
    const Ty *instance = instance_type(m->cx, self_of(body));
    if (!f->b.block || !lw_bind_params(f, with_self(m->cx, body, init, instance))) return lw_end(f);
    if (f->func->sig->async) lw_hop_back(f);
    const bool failable = (init->flags & DCL_F_FAILABLE) != 0;
    IrValue *object = lw_forward(f, lw_param(f, f->func->sig->param_count - 1));
    IrValue *self = self_variable(f, self_of(body), object->ty, IR_UNINIT_DELEGATING_SELF);
    irb_store(&f->b, object, self, IR_F_INIT);
    Exits x;
    open_exits(f, &x, failable);
    if (lw_block(f, body->stmts, body->stmt_count, body->end)) close_exits(f, &x, self, NULL, failable);
    return lw_end(f);
}

bool lw_init(IrModule *m, const TtBody *body, const Dcl *init) {
    OneCx *cx = m->cx;
    if (body->refused) return false;                         /* the tree builder has said why */
    const Dcl *owner = dcl_nominal(cx, init), *self = self_of(body);
    if (!owner || !self || !ty_known(dcl_type(cx, self))) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, body->loc, "the type that an init makes is not known");
    }
    const bool is_class = owner->kind == DCL_CLASS || owner->kind == DCL_ACTOR;
    if (is_class && !one_use(cx, ONE_LOWER, owner->kind == DCL_ACTOR ? ONE_CAP_ACTORS : ONE_CAP_CLASSES, body->loc)) return false;
    /* In an extension of a class only a derived `init(from:)` is no convenience init: it fills the object itself. */
    const bool in_extension = init->parent && init->parent->kind == DCL_EXTENSION;
    const bool hands_over = (init->flags & DCL_F_CONVENIENCE) ||
                            (owner->kind == DCL_ACTOR && (in_extension || calls_init_on_self(body)));
    if (!is_class || (hands_over && !(init->flags & DCL_F_OBJC))) return value_init(m, body, init, owner);
    bool has_super, is_objc;
    if (!class_facts(cx, owner, &has_super, &is_objc)) return false;
    if (hands_over && !is_objc) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_TODO, ONE_CAP_OBJC_CLASSES, body->loc,
                          "an @objc convenience init of a class whose first superclass is one of Swift");
    }
    const Ty *instance = instance_type(cx, self);
    const bool made = making_init(m, body, init, instance, is_objc);
    if (hands_over) return handing_init(m, body, init) && made;
    return filling_init(m, body, init, owner, instance, has_super) && made;
}
