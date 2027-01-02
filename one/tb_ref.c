/*
 * tb_ref.c: names and members. What a name means, what its base has to be, and which code or memory it leads to.
 *
 * Measured with the stock compiler: the base of a member stays a place only where the member can be written and
 * writing it changes the base (or where its getter does). In every other case the base is loaded first, so a `let` or a
 * property without setter is a plain value, and so is everything behind an object.
 */
#include "tb.h"
#include "dcl_lists.h"

/* ---- Small questions ---- */

static const Dcl *container(const Dcl *d) {
    return d->kind == DCL_ACCESSOR && d->parent ? d->parent->parent : d->parent;
}

bool tb_is_member(const Dcl *d) {
    const Dcl *c = container(d);
    return c && (dcl_is_type(c) || c->kind == DCL_EXTENSION || c->kind == DCL_PROTOCOL);
}

static bool is_metatype(const Ty *t) { return t->kind == TY_METATYPE || t->kind == TY_EXIST_META; }

static bool is_reference(TbFn *f, const Ty *t) {
    if (is_metatype(t)) return true;
    return t->kind == TY_EXIST ? t->as.exist.any_object : ty_is_class(f->cx, t, tb_sig(f));
}

static bool is_local(const Dcl *d) {
    return d->kind == DCL_PARAM || (d->kind == DCL_VAR && !tb_is_member(d) && dcl_is_in_code(d));
}

/* `t` or a class above it is `super`. Dynamic Self is below its class. */
static bool derives(TbFn *f, const Ty *t, const Ty *super) {
    while (ty_known(t)) {
        if (t == super) return true;
        t = t->kind == TY_SELF ? t->as.inner : ty_superclass(f->cx, t, tb_sig(f));
    }
    return false;
}

/* A name for a type that only the caller knows. */
static bool is_some_type(const Ty *t) {
    if (ty_is(t, TY_METATYPE)) t = t->as.inner;
    return ty_is(t, TY_PARAM) || ty_is(t, TY_ASSOC) || ty_is(t, TY_OPAQUE);
}

/* ---- Dispatch ---- */

static bool is_objc(TbFn *f, const Dcl *d) {
    if (d->flags & DCL_F_DYNAMIC || dcl_reach(f->cx, d) == DCL_OBJC) return true;
    return container(d)->kind == DCL_EXTENSION && d->flags & DCL_F_OBJC && !(d->flags & DCL_F_FINAL);
}

static bool has_slot(const Dcl *d, const Dcl *owner) {
    if (container(d)->kind == DCL_EXTENSION) return false;
    if (d->kind != DCL_INIT) return !(d->flags & DCL_F_FINAL);
    return !(owner->flags & DCL_F_FINAL) && (!(d->flags & DCL_F_CONVENIENCE) || d->flags & DCL_F_REQUIRED);
}

/* `dynamic_base`: the type of an object to be made is not written, but the value of a metatype or of `self`. */
TtDispatch tb_dispatch(TbFn *f, const TqRef *r, bool dynamic_base) {
    const Dcl *d = r->decl;
    if (!tb_is_member(d)) return TT_DIRECT;
    const bool is_super = r->base == TQ_BASE_SUPER;
    /* A class of a header has the members of its protocols without saying so: `super` finds them in the protocol. */
    if (container(d)->kind == DCL_PROTOCOL) return !(container(d)->flags & DCL_F_OBJC) ? TT_WITNESS : is_super ? TT_OBJC_SUPER : TT_OBJC;
    const Dcl *owner = dcl_nominal(f->cx, d);
    if (!owner || (owner->kind != DCL_CLASS && owner->kind != DCL_ACTOR)) return TT_DIRECT;
    const DclReach reach = dcl_reach(f->cx, d);
    if (reach == DCL_C || reach == DCL_INLINE_C) return TT_DIRECT;          /* a header has named the function into the class */
    if (is_objc(f, d) || dcl_may_lack(f->cx, d, r->base_type, tb_sig(f)))
        return is_super ? TT_OBJC_SUPER : TT_OBJC;
    if (!has_slot(d, owner)) return TT_DIRECT;
    if (d->kind == DCL_INIT) return is_super || !dynamic_base ? TT_DIRECT : TT_CLASS;
    return is_super ? TT_SUPER : TT_CLASS;
}

const Conf *tb_self_conf(const Substs *subs, const Dcl *proto) {
    uint32_t number = 0;
    for (uint32_t i = 0; subs && i < subs->sig->req_count; i++) {
        const GenReq *req = &subs->sig->reqs[i];
        if (req->kind != GEN_CONFORMS) continue;
        bool is_self = req->subject->kind == TY_PARAM && !req->subject->as.param.depth && !req->subject->as.param.index;
        if (is_self && req->proto == proto) return subs->confs[number];
        number++;
    }
    return NULL;
}

/* ---- Memory ---- */

/* An init sets the memory of the properties of its own type, an observer that of its own property: no accessor runs.
 * Not so in closures inside them, but an autoclosure belongs to the code that it stands in. */
static bool in_own_body(TbFn *f, const Dcl *d) {
    while (f->body->autoclosure && f->outer) f = f->outer;
    const Dcl *b = f->body->decl;
    if (!b) return false;
    if (b->kind == DCL_ACCESSOR && (b->acc == DCL_WILL_SET || b->acc == DCL_DID_SET)) return b->parent == d;
    bool sets_up = b->kind == DCL_INIT || b->kind == DCL_DEINIT || (b->kind == DCL_ACCESSOR && b->acc == DCL_INIT_ACC);
    return sets_up && tb_is_member(d) && !(d->flags & DCL_F_STATIC) && dcl_nominal(f->cx, b) == dcl_nominal(f->cx, d);
}

bool tb_is_direct(TbFn *f, const Dcl *d, const DclStorage *s, TtDispatch dispatch, bool on_self) {
    if (!s->stored) return false;
    if (on_self && in_own_body(f, d)) return true;
    return s->direct_here && !s->observed && dispatch == TT_DIRECT;
}

/* ---- self and local variables ---- */

/* Storage of a weak or unowned reference holds another type than the variable has. */
static bool stored_type(TbFn *f, const Dcl *d, const Ty **ty, SrcLoc loc) {
    DclStorage s = {0};
    if (d->kind != DCL_VAR) return true;
    if (!dcl_storage(f->cx, d, &s)) {
        return tb_refuse(f, UNKNOWN, ACCESSORS, loc, "it is not known how a variable is stored");
    }
    if (s.is_ref) *ty = ty_ref(f->cx, s.ref, *ty);
    return true;
}

static TtExpr *local_var(TbFn *f, const Dcl *d, const Ty *ty, SrcLoc loc) {
    d = tb_local(f, d, loc);
    if (!d) return NULL;
    if (!ty) ty = dcl_type(f->cx, d);
    if (!ty_known(ty)) {
        tb_refuse(f, UNKNOWN, BASE, loc, "the type of a local variable is not known");
        return NULL;
    }
    if (!stored_type(f, d, &ty, loc)) return NULL;
    TtExpr *e = tb_node(f, TT_E_VAR, ty, loc);
    e->as.ref.decl = d;
    e->as.ref.direct_storage = d->kind == DCL_VAR && in_own_body(f, d);
    e->lvalue = tb_local_is_place(f, d);
    return e;
}

TtExpr *tb_self(TbFn *f, const Dcl *self, const Ty *ty, SrcLoc loc) {
    if (!self) self = f->self;
    if (self) return local_var(f, self, ty, loc);
    tb_refuse(f, UNKNOWN, BASE, loc, "it is not known what self means here");
    return NULL;
}

TtExpr *tb_type_value(TbFn *f, const Ty *metatype, SrcLoc loc) {
    if (ty_known(metatype) && is_metatype(metatype)) return tb_node(f, TT_E_TYPE, metatype, loc);
    tb_refuse(f, UNKNOWN, BASE, loc, "it is not known which type an expression names");
    return NULL;
}

/* ---- Bases ---- */

/* `self` that is not written. Where an init or method gives Self, its variable has the dynamic type, `base_type` not. */
static TtExpr *implicit_self(TbFn *f, const TqRef *r, SrcLoc loc) {
    const Dcl *self = r->self ? r->self : f->self;
    bool says = self && ty_known(dcl_type(f->cx, self));
    return tb_self(f, self, says ? NULL : r->base_type, loc);
}

static TtExpr *written_base(TbFn *f, const TqRef *r, const AstExpr *written, SrcLoc loc) {
    switch (r->base) {
        case TQ_BASE_EXPR:
            if (written) return tb_link(f, written);
            break;
        case TQ_BASE_SELF: return implicit_self(f, r, loc);
        case TQ_BASE_SUPER: return tb_self(f, r->self, NULL, loc);
        case TQ_BASE_TYPE:
            /* `type(of: x).make()`: the value says more than its static type. */
            if (written && !tb_is_type_expr(f, written)) return tb_link(f, written);
            if (!ty_known(r->base_type)) return tb_type_value(f, NULL, loc);
            return tb_type_value(f, is_metatype(r->base_type) ? r->base_type : ty_metatype(f->cx, r->base_type), loc);
        case TQ_BASE_NONE:
        case TQ_BASE_MODULE: break;
    }
    tb_refuse(f, UNKNOWN, BASE, loc, "it is not known what a member belongs to");
    return NULL;
}

/* `x.member` for an `x` of type T!. */
static TtExpr *forced_base(TbFn *f, const TqRef *r, const AstExpr *written, TtExpr *base) {
    if (!base || !written || r->base_type == base->ty) return base;
    /* A dynamic metatype is still a value when it selects a static member or initializer. */
    if (r->base != TQ_BASE_EXPR && r->base != TQ_BASE_TYPE) return base;
    if (!ty_wrapped(f->cx, base->ty)) return base;
    return tb_forced(f, written, base);
}

TtExpr *tb_open_box(TbFn *f, TtExpr *box, uint32_t hole) {
    const Ty *t = box->ty, *exist = t->kind == TY_EXIST_META ? t->as.inner : t;
    if (exist->kind != TY_EXIST) {
        tb_refuse(f, BUG, EXISTENTIALS, box->loc, "something else than an existential is opened");
        return NULL;
    }
    TbOpen *o = ONE_NEW(f->cx->arena, TbOpen);
    o->node = tt_expr(f->cx, TT_E_OPEN, NULL, box->loc);
    o->node->as.open.value = box;
    o->node->as.open.hole = o->node->as.open.opened_id = hole;
    o->up = f->opens;
    f->opens = o;
    const Ty *opened = ty_opened(f->cx, hole, exist);
    TtExpr *inside = tb_hole(f, hole, exist == t ? opened : ty_metatype(f->cx, opened), box->loc);
    inside->lvalue = box->lvalue;
    return inside;
}

static TtExpr *open_base(TbFn *f, TtExpr *base, TbMember *m) {
    uint32_t hole = tt_new_hole(f->cx);
    TtExpr *inside = base ? tb_open_box(f, base, hole) : NULL;
    if (inside) m->opened = inside->ty->kind == TY_METATYPE ? inside->ty->as.inner : inside->ty;
    return inside;
}

const Ty *tb_own_type(TbFn *f, const TbMember *m, const Ty *t) {
    if (!m || !t) return t;
    if (m->opened && t->flags & TY_HAS_OPENED) t = ty_replace_opened_in(f->cx, t, 0, m->opened, tb_sig(f));
    if (!(t->flags & TY_HAS_SELF) || !m->ref.base) return t;
    /* `a.add(1)` with `func add(_:) -> Self` gives what `a` is. A Self that came with a type argument is that of the code here. */
    const Ty *declared = dcl_type(f->cx, m->ref.decl);
    if (ty_known(declared) && !(declared->flags & TY_HAS_SELF)) return t;
    const Ty *of = m->ref.base->ty;
    return ty_replace_self(f->cx, t, is_metatype(of) ? of->as.inner : of, tb_sig(f));
}

static const Substs *own_substs(TbFn *f, const TbMember *m, const Substs *subs) {
    if (!subs || !m->opened) return subs;
    uint32_t count = subs->sig->param_count;
    const Ty **types = ONE_NEW_N(f->cx->arena, const Ty *, count);
    for (uint32_t i = 0; i < count; i++) types[i] = tb_own_type(f, m, subs->types[i]);
    return ty_substs(f->cx, subs->sig, types, tb_sig(f));
}

static bool is_bare_any_object(const Ty *t) {
    if (ty_is(t, TY_OPENED)) t = t->as.opened.exist;
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

/* The base gets exactly the type of `self` in the member. A member that speaks of dynamic Self keeps the receiver, since
 * its result has that type, and so does a convenience init that a subclass inherits. */
static TtExpr *fit_base(TbFn *f, const TtRef *ref, TtExpr *base, bool meta) {
    if (!base) return NULL;
    const Ty *self = dcl_self_type(f->cx, container(ref->decl)), *type = dcl_type(f->cx, ref->decl);
    if (ty_known(self)) self = ty_subst(f->cx, self, ref->subs, tb_sig(f));
    if (!ty_known(self) || !ty_known(type)) {
        tb_refuse(f, UNKNOWN, BASE, base->loc, "the type of a member or of its self is not known");
        return NULL;
    }
    const Ty *want = meta ? ty_metatype(f->cx, self) : self;
    if (base->ty == want) return base;
    const Ty *have = meta && is_metatype(base->ty) ? base->ty->as.inner : base->ty;
    if (ref->dispatch == TT_OBJC && is_bare_any_object(have) &&
        dcl_may_lack(f->cx, ref->decl, base->ty, tb_sig(f)))
        return base;
    /* An init that a subclass inherits makes one of those, one of a type parameter with a superclass one of that, and
     * `Self(...)` a Self. */
    const bool makes_self = ref->decl->kind == DCL_INIT && (ref->decl->flags & DCL_F_CONVENIENCE || is_some_type(have) || (meta && ty_is(have, TY_SELF)));
    if ((type->flags & TY_HAS_SELF || makes_self) && derives(f, have, self)) return base;
    if (!meta && !(ref->decl->flags & DCL_F_STATIC) && ref->decl->kind != DCL_INIT &&
        have->kind == TY_NOMINAL && dcl_is_known(f->cx, have->as.nominal.decl, DCL_K_STRING) &&
        want->kind == TY_NOMINAL && want->as.nominal.decl &&
        sv_eq_cstr(want->as.nominal.decl->name, "NSString") &&
        dcl_module_of(want->as.nominal.decl) && sv_eq_cstr(dcl_module_of(want->as.nominal.decl)->name, "Foundation"))
        return tb_convert(f, base, want, true);
    return tb_convert(f, base, want, false);
}

/* ---- Members ---- */

typedef struct Plan {
    DclStorage s;
    bool on_self, meta, settable, needs_place, only_read;
} Plan;

static bool plan_storage(TbFn *f, const TqRef *r, const AstExpr *use, TtRef *ref, Plan *p, SrcLoc loc) {
    const Dcl *d = r->decl;
    if (!dcl_storage(f->cx, d, &p->s)) {
        return tb_refuse(f, UNKNOWN, ACCESSORS, loc, "it is not known how a property is stored");
    }
    bool on_self = p->on_self || !tb_is_member(d) || d->flags & DCL_F_STATIC;
    ref->direct_storage = tb_is_direct(f, d, &p->s, ref->dispatch, on_self);
    if (ref->direct_storage) ref->dispatch = TT_DIRECT;
    p->settable = p->s.settable || (p->s.stored && p->on_self && in_own_body(f, d));
    /* An init (or autoclosure in one) reads a stored property of self alone: the rest of self may not be set yet. */
    const bool in_init = f->body->decl && f->body->decl->kind == DCL_INIT;
    const bool alone = (f->body->autoclosure || in_init) && p->s.stored && p->on_self && in_own_body(f, d);
    /* The setter may be out of reach here, and a `let` may be set already. */
    bool says = false;
    if (use && f->tq->is_lvalue(f->tq->ctx, use, &says) && !says) {
        /* It is read there like any other variable, but nothing except a read may come of it here. */
        const bool has_no_base = !tb_is_member(d) || d->flags & DCL_F_STATIC;
        p->only_read = p->settable && (has_no_base || alone);
        p->settable = p->only_read;
    }
    p->needs_place = p->s.get_mutating || (p->settable && !p->s.set_nonmutating) || alone;
    return true;
}

static void plan_func(TbFn *f, const TqRef *r, const AstExpr *written, TtRef *ref, Plan *p) {
    const Dcl *d = r->decl;
    p->needs_place = d->kind == DCL_FUNC && d->flags & DCL_F_MUTATING;
    if (d->kind != DCL_INIT) return;
    /* self.init and super.init work on the object that is there, unless self is a metatype. */
    const Ty *self = p->on_self ? (written ? f->tq->type(f->tq->ctx, written) : r->base_type) : NULL;
    ref->allocating = r->base != TQ_BASE_SUPER && !(ty_known(self) && !is_metatype(self));
    p->meta = ref->allocating;
    p->needs_place = !ref->allocating;
}

static bool finish_subs(TbFn *f, const TqRef *r, TbMember *m, SrcLoc loc) {
    m->ref.subs = own_substs(f, m, r->subs);
    if (r->subs && !m->ref.subs) {
        return tb_refuse(f, UNKNOWN, EXISTENTIALS, loc, "a conformance of an opened type is missing");
    }
    if (m->ref.dispatch != TT_WITNESS) return true;
    const Dcl *proto = container(r->decl);
    const Substs *subs = m->ref.subs;
    m->ref.conf = tb_self_conf(subs, proto);
    /* A same-type requirement can imply Self's conformance through an associated type.
     * Recover the proof from the signature before applying the caller's substitutions. */
    if (!m->ref.conf && subs && subs->sig->param_count) {
        const Ty *self = ty_param(f->cx, 0, 0, false);
        const Conf *proof;
        if (ty_conforms(f->cx, self, proto, subs->sig, &proof) == TY_YES && proof->kind == CONF_ABSTRACT)
            m->ref.conf = ty_subst_conf(f->cx, proof, subs, tb_sig(f));
    }
    return m->ref.conf || tb_refuse(f, UNKNOWN, PROTOCOLS, loc, "the conformance behind a requirement is not known");
}

/* What stands in front of the member, read unless the member needs the place. An existential is not opened yet. */
static TtExpr *closed_base(TbFn *f, const TqRef *r, const AstExpr *written, bool needs_place, SrcLoc loc) {
    TtExpr *base = written_base(f, r, written, loc);
    const AstExpr *read = written && r->base != TQ_BASE_SUPER ? tb_core(written) : NULL;
    base = tb_border(f, read, base);
    if (base && base->ty->kind == TY_REF) base = tb_read(f, read, base);
    base = forced_base(f, r, written, base);
    /* A mutating protocol accessor can replace Self even when the
     * particular argument has a superclass bound. Keep its writeback. */
    const bool property = r->decl->kind == DCL_VAR || r->decl->kind == DCL_SUBSCRIPT;
    const Dcl *owner = property && needs_place ? dcl_nominal(f->cx, r->decl) : NULL;
    const bool mut_member = (owner && owner->kind == DCL_PROTOCOL) ||
                            ((r->decl->kind == DCL_FUNC || r->decl->kind == DCL_ACCESSOR) && (r->decl->flags & DCL_F_MUTATING));
    if (base && base->lvalue && (!needs_place || (is_reference(f, base->ty) && !mut_member))) base = tb_read(f, read, base);
    return base;
}

static bool add_base(TbFn *f, const TqRef *r, const AstExpr *written, const Plan *p, SrcLoc loc, TbMember *m) {
    TtExpr *base = closed_base(f, r, written, p->needs_place, loc);
    if (r->opens_base) base = open_base(f, base, m);
    if (!base || !finish_subs(f, r, m, loc)) return false;
    m->ref.base = fit_base(f, &m->ref, base, p->meta);
    return m->ref.base != NULL;
}

static bool is_plain_name(const AstExpr *use) {
    for (;;) {
        use = tb_core(use);
        if (use->kind == EXPR_CALL) use = use->as.call.callee;
        else if (use->kind == EXPR_SPECIALIZE) use = use->as.specialize.base;
        else return use->kind == EXPR_IDENT;
    }
}

/* `make()` in a static method is `self.make()`, and that self may be a subclass: naming the type would call another
 * method. An answer that only says "the type" is made exact here. */
static bool means_self(TbFn *f, const TqRef *r, const AstExpr *use, const AstExpr *written) {
    bool is_static = r->decl->flags & DCL_F_STATIC && r->decl->kind != DCL_CASE;
    const Dcl *me = r->self ? r->self : f->self;
    if (r->base != TQ_BASE_TYPE || written || !use || !is_static || !me || !is_plain_name(use)) return false;
    const Ty *self = dcl_type(f->cx, me), *owner = r->base_type;
    if (!ty_known(self) || !is_metatype(self) || !ty_known(owner)) return false;
    return derives(f, self->as.inner, is_metatype(owner) ? owner->as.inner : owner);
}

bool tb_member(TbFn *f, const TqRef *r, TbUse how, const AstExpr *use, const AstExpr *written, SrcLoc loc,
               TbMember *m) {
    const Dcl *d = r->decl;
    TqRef exact;
    if (means_self(f, r, use, written)) {
        exact = *r;
        exact.base = TQ_BASE_SELF;
        r = &exact;
    }
    *m = (TbMember){.ref = {.decl = d}};
    bool root_class_method = r->base == TQ_BASE_TYPE && !r->unbound_method &&
                             dl_is_root_class_object_method(f->cx, r->base_type, d);
    Plan p = {.meta = d->flags & DCL_F_STATIC || d->kind == DCL_CASE || root_class_method};
    p.on_self = r->base == TQ_BASE_SELF || (written && tb_core(written)->kind == EXPR_SELF);
    if (how == TB_USE_FUNC) plan_func(f, r, written, &m->ref, &p);
    bool names_type = r->base == TQ_BASE_TYPE && (!written || tb_is_type_expr(f, written));
    bool is_dynamic_self = ty_known(r->base_type) && (r->base_type->flags & TY_HAS_SELF || is_some_type(r->base_type));
    m->ref.dispatch = tb_dispatch(f, r, !names_type || is_dynamic_self);
    if (how == TB_USE_STORAGE && !plan_storage(f, r, use, &m->ref, &p, loc)) return false;
    m->is_ref = p.s.is_ref;
    m->ref_kind = p.s.ref;
    m->only_read = p.only_read;
    if (!tb_is_member(d) || r->unbound_method) {
        m->lvalue = p.settable;
        return finish_subs(f, r, m, loc);
    }
    if (!add_base(f, r, written, &p, loc, m)) return false;
    const TtExpr *base = m->ref.base;
    m->lvalue = base->lvalue || (p.settable && (p.s.set_nonmutating || is_reference(f, base->ty)));
    return true;
}

/* ---- Names as expressions ---- */

/* The checker may include the optional produced by a chain. A property
 * gives its declared type with Self bound to the receiver inside that chain. */
static const Ty *type_here(TbFn *f, const TbMember *m, const AstExpr *use) {
    const Ty *t = dcl_type(f->cx, m->ref.decl);
    if (!ty_known(t)) return NULL;
    const bool dynamic = t->flags & TY_HAS_SELF;
    const bool property = m->ref.decl->kind == DCL_VAR && m->ref.base;
    if ((dynamic && !property) || (m->ref.decl->kind == DCL_INIT && m->ref.allocating && use))
        return use ? f->tq->type(f->tq->ctx, use) : NULL;
    t = ty_subst(f->cx, t, m->ref.subs, tb_sig(f));
    if (dynamic && ty_known(t)) t = tb_own_type(f, m, t);
    return ty_known(t) && dcl_may_lack(f->cx, m->ref.decl, m->ref.base ? m->ref.base->ty : NULL, tb_sig(f)) ? ty_optional(f->cx, t) : t;
}

static bool check_type(TbFn *f, const Ty *t, SrcLoc loc) {
    return ty_known(t) || tb_refuse(f, UNKNOWN, BASE, loc, "the type of a declaration is not known");
}

static TtExpr *storage(TbFn *f, const TqRef *r, const AstExpr *use, const AstExpr *written, SrcLoc loc) {
    if (is_local(r->decl)) return local_var(f, r->decl, use ? f->tq->type(f->tq->ctx, use) : NULL, loc);
    TbMember m;
    if (!tb_member(f, r, TB_USE_STORAGE, use, written, loc, &m)) return NULL;
    const Ty *ty = type_here(f, &m, use);
    if (!check_type(f, ty, loc)) return NULL;
    if (m.is_ref) ty = ty_ref(f->cx, m.ref_kind, ty);
    bool is_part = m.ref.base && !(r->decl->flags & DCL_F_STATIC);
    TtExpr *e = tb_node(f, is_part ? TT_E_MEMBER : TT_E_VAR, ty, loc);
    e->as.ref = m.ref;
    e->lvalue = m.lvalue;
    return m.only_read ? tb_read(f, use, e) : e;
}

/* A case needs its type only where that comes from a variable. */
void tb_drop_type_base(TtRef *ref) {
    if (ref->base && ref->base->kind == TT_E_TYPE) ref->base = NULL;
}

/* `E.a`, or for a case with values the function that makes it. */
static TtExpr *enum_case(TbFn *f, const TbMember *m, const Ty *func, SrcLoc loc) {
    TtExpr *e = tb_node(f, TT_E_CASE, func->as.func.result, loc);
    e->as.call.callee = m->ref;
    tb_drop_type_base(&e->as.call.callee);
    e->as.call.func_type = func;
    return e;
}

/* A function as a value can be @Sendable by what it captures, which only the checker knows. */
static const Ty *as_captured(TbFn *f, const Ty *t, const AstExpr *use) {
    const Ty *seen = use && t->kind == TY_FUNC && !t->as.func.sendable ? f->tq->type(f->tq->ctx, use) : NULL;
    if (!ty_is(seen, TY_FUNC) || !seen->as.func.sendable) return t;
    TyFunc func = t->as.func;
    func.sendable = true;
    const Ty *shared = ty_func(f->cx, &func);
    return shared == seen ? shared : t;
}

/* The type of a function that is a value also says where that runs; `use` has it from the checker. */
static const Ty *with_isolation(TbFn *f, const AstExpr *use, const Ty *ty) {
    const Ty *said = use ? f->tq->type(f->tq->ctx, use) : NULL;
    if (!said) return ty;
    const Ty *inner = ty_wrapped(f->cx, ty), *said_inner = ty_wrapped(f->cx, said);
    const bool opt = inner && said_inner;
    const Ty *have = opt ? inner : ty, *want = opt ? said_inner : said;
    if (!ty_is(have, TY_FUNC) || have->as.func.iso != TY_ISO_NONE || !ty_is(want, TY_FUNC) ||
        (want->as.func.iso != TY_ISO_GLOBAL_ACTOR && want->as.func.iso != TY_ISO_CALLER)) return ty;
    TyFunc func = have->as.func;
    func.iso = want->as.func.iso;
    func.global_actor = want->as.func.global_actor;
    func.sendable = want->as.func.sendable;
    const Ty *fixed = ty_func(f->cx, &func);
    return opt ? ty_optional(f->cx, fixed) : fixed;
}

/* ---- A message as a function ---- */

/* `x.method` where the method is found by its selector and is not called. One that the object may lack is asked for first,
 * so it is no such closure. */
static bool is_bound_message(TbFn *f, const TqRef *r) {
    const Dcl *d = r->decl;
    if (d->kind != DCL_FUNC || !tb_is_member(d) || d->flags & DCL_F_STATIC || r->unbound_method ||
        dcl_may_lack(f->cx, d, r->base_type, tb_sig(f))) return false;
    bool root_class_method = r->base == TQ_BASE_TYPE && dl_is_root_class_object_method(f->cx, r->base_type, d);
    return (r->base == TQ_BASE_EXPR || r->base == TQ_BASE_SELF || root_class_method) &&
           tb_dispatch(f, r, true) == TT_OBJC;
}

/* Calls `m` with the parameters of `g`, inside what its base was opened by. */
static TtExpr *send(TbFn *g, const TbMember *m, SrcLoc loc) {
    const Ty *type = g->body->type;
    const TyFunc *func = &type->as.func;
    TtArg *args = ONE_NEW_N(g->cx->arena, TtArg, func->param_count + 1u);
    uint32_t *order = ONE_NEW_N(g->cx->arena, uint32_t, func->param_count + 1u);
    for (uint32_t i = 0; i < func->param_count; i++) {
        args[i] = (TtArg){.kind = TT_ARG_VALUE, .expr = tb_implicit_var(g, g->body->params[i], func->params[i].type, loc)};
        order[i] = i;
    }
    TtExpr *call = tb_node(g, TT_E_CALL, func->result, loc);
    call->as.call = (TtCall){.callee = m->ref, .func_type = type, .args = args, .arg_count = func->param_count,
                             .order = order, .can_throw = func->thrown != NULL};
    for (; g->opens; g->opens = g->opens->up) {
        TtExpr *open = g->opens->node;
        open->ty = call->ty;
        open->as.open.body = call;
        call = open;
    }
    return call;
}

/* `{ [x] in x.method($0) }`: `x` is evaluated where the method is named, and once. */
static TtExpr *bound_message(TbFn *f, const TqRef *r, const AstExpr *use, const AstExpr *written, SrcLoc loc) {
    const Ty *ty = f->tq->type(f->tq->ctx, use);
    if (!check_type(f, ty, loc)) return NULL;
    if (ty_wrapped(f->cx, ty)) ty = ty_wrapped(f->cx, ty);           /* `x?.method`: the chain adds the Optional */
    TtExpr *base = closed_base(f, r, written, false, loc);
    if (!base) return NULL;
    if (ty->kind != TY_FUNC || ty->as.func.async || (ty->flags | base->ty->flags) & (TY_HAS_SELF | TY_HAS_OPENED)) {
        tb_refuse(f, UNSUPPORTED, OBJC_CALLS, loc, "a method of Objective-C with an unusual type as a value");
        return NULL;
    }
    TbFn g;
    TbMember m = {.ref = {.decl = r->decl, .dispatch = TT_OBJC}};
    if (!tb_implicit_open(&g, f, ty, tb_autoclosure_iso(f, &ty->as.func), "$self$", base, loc)) return NULL;
    TtExpr *self = tb_implicit_var(&g, g.body->captures[0].inner, base->ty, loc);
    if (r->opens_base) self = open_base(&g, self, &m);
    bool meta = r->base == TQ_BASE_TYPE && dl_is_root_class_object_method(f->cx, r->base_type, r->decl);
    if (self && finish_subs(&g, r, &m, loc)) m.ref.base = fit_base(&g, &m.ref, self, meta);
    return tb_implicit_close(&g, f, m.ref.base ? send(&g, &m, loc) : NULL);
}

/* A method returning Self gets its result type from the receiver at the call. Keep that call in the closure,
 * evaluating an instance or a metatype expression just once where the method is named. */
static TtExpr *bound_self_result(TbFn *f, TbMember *m, const Ty *ty, SrcLoc loc) {
    TtExpr *base = m->ref.base;
    if (ty->kind != TY_FUNC || ty->as.func.async || (ty->flags | base->ty->flags) & (TY_HAS_SELF | TY_HAS_OPENED) ||
        (m->ref.dispatch != TT_DIRECT && m->ref.dispatch != TT_CLASS)) {
        tb_refuse(f, UNSUPPORTED, CLOSURES, loc, "a method with a dynamic result and an unusual type as a value");
        return NULL;
    }
    TbFn g;
    TtExpr *held = base->kind == TT_E_TYPE ? NULL : base;
    if (!tb_implicit_open(&g, f, ty, tb_autoclosure_iso(f, &ty->as.func), "$self$", held, loc)) return NULL;
    if (held) m->ref.base = tb_implicit_var(&g, g.body->captures[0].inner, held->ty, loc);
    return tb_implicit_close(&g, f, send(&g, m, loc));
}

static TtExpr *function(TbFn *f, const TqRef *r, const AstExpr *use, const AstExpr *written, SrcLoc loc) {
    if (is_bound_message(f, r)) return bound_message(f, r, use, written, loc);
    TqRef local = *r;
    if (r->decl->kind == DCL_FUNC && !tb_is_member(r->decl)) {
        local.decl = tb_local(f, r->decl, loc);
        tb_escape_local(f, local.decl);
    }
    TbMember m;
    if (!local.decl || !tb_member(f, &local, TB_USE_FUNC, use, written, loc, &m)) return NULL;
    const Ty *ty = r->unbound_method ? f->tq->type(f->tq->ctx, use) : with_isolation(f, use, type_here(f, &m, use));
    if (!check_type(f, ty, loc)) return NULL;
    ty = as_captured(f, ty, use);
    if (r->decl->kind == DCL_CASE && ty->kind == TY_FUNC)
        return ty->as.func.param_count ? tb_case_function(f, &m.ref, ty, loc) : enum_case(f, &m, ty, loc);
    if (r->decl->kind == DCL_INIT && ty->kind == TY_FUNC) return tb_init_value(f, &m.ref, ty, loc);
    if (r->decl->kind == DCL_FUNC && m.ref.base && (dcl_type(f->cx, r->decl)->flags & TY_HAS_SELF))
        return bound_self_result(f, &m, ty, loc);
    TtExpr *e = tb_node(f, TT_E_FUNC, ty, use ? tb_name_loc(use) : loc);
    e->as.ref = m.ref;
    return e;
}

TtExpr *tb_ref(TbFn *f, const TqRef *r, const AstExpr *use, const AstExpr *written, SrcLoc loc) {
    if (!r || !r->decl) {
        tb_refuse(f, UNKNOWN, BASE, loc, "it is not known what a name refers to");
        return NULL;
    }
    if (r->dynamic) return tb_dynamic(f, r, written, loc);
    switch (r->decl->kind) {
        case DCL_VAR:
        case DCL_PARAM: return storage(f, r, use, written, loc);
        case DCL_FUNC:
        case DCL_INIT:
        case DCL_CASE: return function(f, r, use, written, loc);
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: case DCL_PROTOCOL:
        case DCL_TYPEALIAS: case DCL_ASSOC:
            return tb_type_value(f, use ? f->tq->type(f->tq->ctx, use) : NULL, loc);
        default:
            tb_refuse(f, UNSUPPORTED, BASE, loc, "a name refers to something that has no value");
            return NULL;
    }
}
