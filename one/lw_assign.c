/*
 * lw_assign.c: the nodes that use places: LOAD, ASSIGN, INOUT, a subscript as a value, and the way between weak or unowned
 * storage and a strong reference. The left side of an assignment is found first, then comes the value, then the write.
 * Several places on the left are several ASSIGN nodes: the tree builder has taken the tuple apart.
 */
#include "lw_isolation.h"
#include "lw_place.h"

bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */

/* ---- Loads ---- */

/* Memory of another actor is read there. An accessor does its hop itself, between its arguments and the call. */
static bool read_there(LwFn *f, const TtLoad *load, LwPlace *p, bool strong, LwWant want, LwVal *out) {
    const bool hops = load->hop.needed && place_in_memory(p);
    LwVal actor = lw_plain(NULL);
    if (hops) {
        if (load->hop.actor && !lw_expr(f, load->hop.actor, lw_want(LW_BORROWED), &actor)) return false;
        lw_hop(f, load->hop.to, actor.v);
    }
    if (!(strong ? place_read_value(f, p, want, out) : lw_place_read(f, p, want, out))) return false;
    if (hops) lw_hop_back(f);
    return true;
}

/* Only the place whose storage has the hop or the effects runs a getter with them; it is the outermost one. */
static LwPlace *place_to_load(LwFn *f, const TtLoad *load) {
    LwPlace *p = place_find(f, load->place, IR_ACCESS_READ);
    const bool has_effects = load->hop.needed || load->can_throw || load->is_async;
    if (!p || !has_effects) return p;
    p->load = load;
    if (p->kind == PLACE_ACCESSOR || (place_in_memory(p) && !load->can_throw && !load->is_async)) return p;
    lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, load->place->loc, "a read with effects of something that has none");
    return NULL;
}

/* Whether the value of `e` is one that nobody else holds. A variable, or a part of one, is only looked at. */
bool lw_makes_temporary(LwFn *f, const TtExpr *e) {
    while (e->kind == TT_E_MEMBER && !e->lvalue && e->as.ref.direct_storage && e->as.ref.base &&
           ty_is(e->as.ref.base->ty, TY_NOMINAL) && e->as.ref.base->ty->as.nominal.decl->kind == DCL_STRUCT) e = e->as.ref.base;
    if (e->kind == TT_E_VAR || e->kind == TT_E_PLACEHOLDER) return false;
    const TlClass is = lw_class(f, lw_type(f, e->ty));
    return is.known && !is.trivial;
}

/* What finding a place does before the place is read. */
typedef struct Way {
    bool temporary;              /* makes the object that has the place, for this one read */
    bool optional;               /* `x?` reads x, and keeps its memory open for the rest of the place */
    bool index;                  /* evaluates an index */
    bool global;                 /* takes the address of a global, whose first use makes its initial value */
} Way;

static Way way_to(LwFn *f, const TtExpr *place) {
    Way way = {false, false, false, false};
    const TtExpr *inner = NULL;
    while (place) {
        way.global = place_is_global(f, place);              /* a `let` is one too, though it is no lvalue */
        if (way.global) return way;
        if (!place->lvalue) {
            way.temporary = inner && inner->kind != TT_E_OPT_BIND && lw_makes_temporary(f, place);
            return way;
        }
        inner = place;
        switch (place->kind) {
        case TT_E_MEMBER: place = place->as.ref.base; break;
        case TT_E_OPT_BIND: way.optional = true; place = place->as.unary; break;
        case TT_E_SUBSCRIPT: way.index = true; place = place->as.call.callee.base; break;
        case TT_E_ELEM: place = place->as.elem.base; break;
        case TT_E_FORCE: place = place->as.unary; break;
        case TT_E_CONVERT: place = place->as.convert.expr; break;
        default: return way;
        }
    }
    return way;
}

static bool load_place(LwFn *f, const TtLoad *load, bool strong, LwWant want, LwVal *out) {
    LwPlace *p = place_to_load(f, load);
    return p && read_there(f, load, p, strong, want, out);
}

static void run_hop_back(LwFn *f, void *data, bool on_error) {
    (void)data; (void)on_error;
    lw_hop_back(f);
}

/* The way to the place already belongs on the actor of what is read. Indexes do not, and here they would go there too. */
static bool hop_first(LwFn *f, const TtLoad *load, const Way *way) {
    LwVal actor = lw_plain(NULL);
    if (way->index) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, load->place->loc, "an index on the way to memory of another actor");
    }
    if (load->hop.actor && !lw_expr(f, load->hop.actor, lw_want(LW_BORROWED), &actor)) return false;
    lw_hop(f, load->hop.to, actor.v);
    lw_push_cleanup(f, run_hop_back, NULL);
    return true;
}

/* A result that outlives what it is read from is a copy, so there must be one. */
static bool can_outlive(LwFn *f, const Ty *formal) { return lw_can_copy(f, lw_type(f, formal)); }

/* In `a.x?.object.change()` the access to x is over when the object is there: the call may change x. The object that a call
 * makes for `make().x` is gone once x is read. */
static bool load(LwFn *f, const TtLoad *load, bool strong, LwWant want, LwVal *out) {
    const Way way = way_to(f, load->place);
    const bool is_there = load->hop.needed && (way.global || way.optional);
    const Ty *formal = strong ? place_value_type(load->place->ty) : load->place->ty;
    const bool ends_early = way.temporary && !ty_is(formal, TY_REF) && can_outlive(f, formal);
    const bool keep_open = !is_there && way.optional && !ty_is(formal, TY_REF) && !can_outlive(f, formal);
    if ((!is_there && !way.optional && !ends_early) || keep_open) return load_place(f, load, strong, want, out);
    TtLoad *here = ONE_NEW(f->cx->arena, TtLoad);
    *here = *load;
    if (is_there) here->hop.needed = false;
    Outlive o;
    if (!place_outlive_begin(f, formal, want, &o) || (is_there && !hop_first(f, load, &way))) return false;
    if (!load_place(f, here, strong, o.inner, out)) return false;
    *out = place_outlive_end(f, &o, *out);
    return true;
}

bool lw_expr_load(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *place = e->as.load.place;
    if (place->kind == TT_E_VAR && lw_is_async_let(f, place->as.ref.decl)) return lw_async_let_read(f, e, want, out);
    /* A consuming read of x!, x? or an implicit unwrap takes the optional
     * itself. Projecting an address first would leave its storage marked live
     * after the payload has moved, and skip the move on the nil path. */
    bool implicit = place->kind == TT_E_CONVERT && place->as.convert.how == TT_C_IUO;
    if ((implicit || place->kind == TT_E_FORCE || place->kind == TT_E_OPT_BIND) &&
        (want.use == LW_OWNED || want.use == LW_INTO) && !can_outlive(f, e->ty)) {
        TtExpr *base = implicit ? place->as.convert.expr : place->as.unary;
        TtExpr *whole = ONE_NEW(f->cx->arena, TtExpr);
        *whole = *e;
        whole->ty = base->ty;
        whole->as.load.place = base;
        TtExpr unwrap = *place;
        unwrap.lvalue = false;
        if (implicit) unwrap.as.convert.expr = whole;
        else unwrap.as.unary = whole;
        return lw_expr(f, &unwrap, want, out);
    }
    return load(f, &e->as.load, false, want, out);
}

/* A member of a value. When it is read, nobody needs the value any more: it does not live until the end of the statement.
 * A part of what a variable holds is lent, so there nothing is copied. */
bool lw_member_of_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtRef *ref = e->kind == TT_E_SUBSCRIPT ? &e->as.call.callee : &e->as.ref;
    DclStorage st;
    const bool is_called = ref->base && !ref->direct_storage && dcl_storage(f->cx, ref->decl, &st) && !st.stored &&
                           (st.entry_points >> DCL_GET & 1u);
    const Ty *formal = place_value_type(e->ty);
    const bool outlives = !ty_is(e->ty, TY_REF) &&
                          (is_called || (ref->base && !ref->base->lvalue && lw_makes_temporary(f, ref->base) &&
                                         can_outlive(f, formal)));
    Outlive o;
    if (outlives && !place_outlive_begin(f, formal, want, &o)) return false;
    LwPlace *p = place_find(f, e, IR_ACCESS_READ);
    if (!p || !lw_place_read(f, p, outlives ? o.inner : want, out)) return false;
    if (outlives) *out = place_outlive_end(f, &o, *out);
    return true;
}

bool lw_expr_subscript(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (e->lvalue) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, e->loc, "a place is used as a value without a load");
    return lw_member_of_value(f, e, want, out);
}

/* ---- Assignments ---- */

static bool is_to_ref(const TtExpr *e) {
    return e->kind == TT_E_CONVERT && e->as.convert.how == TT_C_LVALUE_REF && ty_is(e->ty, TY_REF);
}

static const TtExpr *unwrap_emplace(const TtExpr *rhs) {
    while (rhs && rhs->kind == TT_E_TRY) rhs = rhs->as.unary;
    if (rhs && rhs->kind == TT_E_BUILTIN && sv_eq_cstr(rhs->as.builtin.name, "emplace")) return rhs;
    return NULL;
}

/* Builtin.FixedArray drops its count and element arguments in lowered IR, so emplacing into the sole stored field of a
 * struct allocates and assigns the enclosing struct instead, preserving full runtime metadata. */
static bool try_emplace_fixed_array(LwFn *f, const TtExpr *lhs, const TtExpr *rhs, LwVal *out, bool *ok) {
    const TtExpr *emplace = unwrap_emplace(rhs);
    if (!emplace || lhs->kind != TT_E_MEMBER || !lhs->as.ref.base || !lhs->as.ref.decl) return false;
    const Ty *ft = lw_type(f, lhs->ty);
    if (!ty_is(ft, TY_BUILTIN) || !sv_eq_cstr(ft->as.builtin, "FixedArray")) return false;
    const TtExpr *owner = lhs->as.ref.base;
    if (owner->kind == TT_E_LOAD) owner = owner->as.load.place;
    const Ty *owner_ty = lw_type(f, owner->ty);
    if (!ty_is(owner_ty, TY_NOMINAL)) return false;
    DclList fields;
    if (!dcl_fields(f->cx, ty_decl(owner_ty), &fields) || fields.count != 1 || fields.items[0] != lhs->as.ref.decl)
        return false;
    LwScope scope = lw_scope(f);
    LwPlace *p = place_find(f, owner, IR_ACCESS_MODIFY);
    if (!p) { *ok = false; return true; }
    LwVal value = lw_plain(NULL);
    if (!lw_builtin_emplace_as(f, emplace, owner_ty, &value) || !lw_place_write(f, p, value)) {
        *ok = false;
        return true;
    }
    lw_end_scope(f, scope);
    *out = lw_plain(NULL);
    *ok = true;
    return true;
}

bool lw_expr_assign(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    const TtExpr *lhs = e->as.binary.lhs, *rhs = e->as.binary.rhs;
    bool ok = false;
    if (try_emplace_fixed_array(f, lhs, rhs, out, &ok)) return ok;
    LwScope scope = lw_scope(f);
    LwPlace *p = place_find(f, lhs, IR_ACCESS_MODIFY);
    if (!p) return false;
    LwVal value;
    /* Weak storage is made from the strong value where it lies, not before. */
    if (is_to_ref(rhs)) rhs = rhs->as.convert.expr;
    const LwLent lent = lw_lent(f);
    if (!lw_expr(f, rhs, lw_want(LW_OWNED), &value) || !lw_leaves_lender(f, lent, rhs->ty) || !lw_place_write(f, p, value)) return false;
    lw_end_scope(f, scope);
    *out = lw_plain(NULL);
    return true;
}

/* The call that has the parameter opens the place itself, after all its arguments. */
bool lw_expr_inout(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, e->loc, "an inout argument without a call around it");
}

/* ---- Weak and unowned storage ---- */

static bool to_strong(LwFn *f, const TtExpr *storage, LwWant want, LwVal *out) {
    if (storage->kind == TT_E_LOAD) return load(f, &storage->as.load, true, want, out);
    if (storage->kind == TT_E_VAR || storage->kind == TT_E_MEMBER || storage->kind == TT_E_SUBSCRIPT) {
        LwPlace *p = place_find(f, storage, IR_ACCESS_READ);
        return p && place_read_value(f, p, want, out);
    }
    LwVal held;
    return lw_expr(f, storage, lw_want(LW_ANY), &held) && place_strong(f, held, out);
}

bool lw_conv_lvalue_ref(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *from = e->as.convert.expr;
    if (!ty_is(e->ty, TY_REF)) return to_strong(f, from, want, out);
    LwVal strong;
    if (!lw_expr(f, from, lw_want(LW_OWNED), &strong)) return false;
    IrValue *into = want.use == LW_INTO ? want.into : lw_temp(f, lw_type(f, e->ty));
    place_store_ref(f, strong, into, IR_F_INIT);
    *out = want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, into);
    return true;
}
