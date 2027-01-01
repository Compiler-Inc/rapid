/*
 * lw_tuple.c: tuples, their elements, and enum cases, whose payload is laid out like a tuple.
 *
 * What can be an object is made as one. Anything else is made in its memory, element by element; until all of them are
 * there each has a cleanup of its own, for an error in between.
 */
#include "lw_flow.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); this line goes when it is there. */
bool lw_case_payload(LwFn *f, const Ty *lowered_enum, const Dcl *the_case, const Ty **lowered, TlPattern *pattern);

/* Proposed for lw.h (REVIEW_BUILDERS.md, P44); these lines go when they are there. */
IrValue *lw_tuple_elem(LwFn *f, IrValue *tuple, uint32_t index);
bool lw_expand_into(LwFn *f, const TtExpr *e, IrValue *tuple, uint32_t index, TlPattern pattern, LwCleanup *made);

static bool bug(LwFn *f, const char *what) { return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_TUPLES, f->b.loc, "%s", what); }

/* ---- Several expressions as one value ---- */

typedef struct Parts {
    TtExpr *const *items;
    uint32_t count;
    const uint32_t *order;       /* of evaluation; NULL: as they stand */
    const Ty *lowered;           /* of the whole: a tuple with one element for each item */
    TlPattern pattern;
} Parts;

static bool parts_fit(LwFn *f, const Parts *p) {
    if (ty_is(p->lowered, TY_TUPLE) && p->lowered->as.tuple.count == p->count) return true;
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_TUPLES, f->b.loc, "the type of a tuple does not fit its elements");
}

static bool eval_part(LwFn *f, const Parts *p, uint32_t nth, LwWant want, uint32_t *index, LwVal *out) {
    *index = p->order ? p->order[nth] : nth;
    if (*index >= p->count) return bug(f, "the order of the elements names one that does not exist");
    const TtExpr *e = p->items[*index];
    if (!e) return bug(f, "an element is missing");
    want.pattern = tl_elem(f->cx, p->pattern, *index);
    return lw_expr(f, e, want, out);
}

/* Fills `whole`. An element counts as one of the function's own values until the last one is made. */
static bool parts_into(LwFn *f, const Parts *p, IrValue *whole) {
    LwCleanup *made = ONE_NEW_N(f->cx->arena, LwCleanup, p->count + 1);
    for (uint32_t n = 0; n < p->count; n++) {
        const uint32_t at = p->order ? p->order[n] : n;
        if (at >= p->count) return bug(f, "the order of the elements names one that does not exist");
        uint32_t index;
        LwVal ignored;
        if (p->items[at] && p->items[at]->kind == TT_E_PACK_EXPAND) {
            if (!lw_expand_into(f, p->items[at], whole, at, tl_elem(f->cx, p->pattern, at), &made[n])) return false;
            continue;
        }
        IrValue *slot = lw_tuple_elem(f, whole, at);
        if (!eval_part(f, p, n, lw_into(slot), &index, &ignored)) return false;
        made[n] = lw_push_destroy_addr(f, slot);
    }
    for (uint32_t n = 0; n < p->count; n++) lw_cleanup_off(f, made[n]);
    return true;
}

static bool parts_as_object(LwFn *f, const Parts *p, LwVal *out) {
    LwVal *values = ONE_NEW_N(f->cx->arena, LwVal, p->count + 1);
    IrValue **objects = ONE_NEW_N(f->cx->arena, IrValue *, p->count + 1);
    for (uint32_t n = 0; n < p->count; n++) {
        uint32_t index;
        LwVal v;
        if (!eval_part(f, p, n, lw_want(LW_OWNED), &index, &v)) return false;
        values[index] = v;
    }
    for (uint32_t i = 0; i < p->count; i++) {
        objects[i] = lw_forward(f, values[i]);
        if (!objects[i]) objects[i] = irb_tuple(&f->b, ty_void(f->cx), NULL, 0);
    }
    *out = lw_own(f, irb_tuple(&f->b, p->lowered, objects, p->count));
    return true;
}

/* Evaluated for its effects only: what it gives ends before anything else runs. */
static bool drop_part(LwFn *f, const TtExpr *e) {
    const LwScope own = lw_scope(f);
    LwVal ignored;
    if (!lw_expr(f, e, lw_want(LW_IGNORE), &ignored)) return false;
    lw_end_scope(f, own);
    return true;
}

static bool make_parts(LwFn *f, const Parts *p, LwWant want, LwVal *out) {
    *out = lw_plain(NULL);
    if (want.use == LW_IGNORE) {
        for (uint32_t n = 0; n < p->count; n++) {
            const uint32_t index = p->order ? p->order[n] : n;
            if (index >= p->count || !p->items[index]) return bug(f, "an element is missing");
            if (!drop_part(f, p->items[index])) return false;
        }
        return true;
    }
    if (!parts_fit(f, p)) return false;
    if (!p->count) return true;
    TlClass c = lw_class(f, p->lowered);
    if (!c.known) return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_TUPLES, f->b.loc, "it is not known how a tuple is held");
    if (want.use == LW_INTO) return parts_into(f, p, want.into);
    if (!c.address_only) return parts_as_object(f, p, out);
    IrValue *whole = lw_temp(f, p->lowered);
    if (!parts_into(f, p, whole)) return false;
    *out = lw_own(f, whole);
    return true;
}

/* ---- Tuples ---- */

bool lw_expr_tuple(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TlPattern pattern = lw_pattern_here(f, want.pattern);
    const Parts p = {
        .items = e->as.list.items, .count = e->as.list.count, .lowered = tl_lower(f->cx, e->ty, pattern),
        .pattern = pattern,
    };
    return make_parts(f, &p, want, out);
}

/* To convert elements has no effects, but where the results need memory all of them exist at the same time. */
static bool ignore_converted(LwFn *f, const TtExpr *e, LwVal *out) {
    const TtExpr *from = e->as.convert.expr;
    if (from->kind == TT_E_TUPLE && !lw_class(f, lw_type(f, e->ty)).address_only) return lw_expr(f, from, lw_want(LW_IGNORE), out);
    if (!lw_expr(f, from, lw_want(LW_ANY), out)) return false;
    lw_loosen(f, *out);
    *out = lw_plain(NULL);
    return true;
}

/* The elements of an owned tuple, each owned by itself. */
static LwVal *take_apart(LwFn *f, LwVal tuple) {
    const uint32_t count = tuple.v->ty->as.tuple.count;
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, count + 1);
    uint32_t objects = 0;
    lw_cleanup_off(f, tuple.cleanup);
    IrValue *const *values = tuple.v->is_addr ? NULL : irb_destructure(&f->b, tuple.v, &objects);
    for (uint32_t i = 0; i < count; i++) {
        parts[i] = tuple.v->is_addr ? lw_own(f, irb_elem(&f->b, tuple.v, i)) : i < objects ? lw_own(f, values[i]) : lw_plain(NULL);
    }
    return parts;
}

/* The elements are made from a placeholder that stands for the whole tuple. Those of a tuple that nobody else has are moved
 * out of it, the others copied. */
bool lw_conv_tuple(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal from;
    if (want.use == LW_IGNORE) return ignore_converted(f, e, out);
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_ANY), &from)) return false;
    lw_bind_hole(f, e->as.convert.hole, lw_plain(from.v));
    if (from.cleanup.index && ty_is(from.v->ty, TY_TUPLE) && !(from.v->ty->flags & TY_HAS_PACK)) {
        lw_bind_split(f, e->as.convert.hole, take_apart(f, from));
    }
    const TlPattern pattern = lw_pattern_here(f, want.pattern);
    const Parts p = {
        .items = e->as.convert.elems, .count = e->as.convert.elem_count, .lowered = tl_lower(f->cx, e->ty, pattern),
        .pattern = pattern,
    };
    return make_parts(f, &p, want, out);
}

/* ---- What nobody has a name for ---- */

bool lw_unused(LwFn *f, const TtExpr *e) {
    if (e->kind == TT_E_TUPLE) {
        for (uint32_t i = 0; i < e->as.list.count; i++) if (!lw_unused(f, e->as.list.items[i])) return false;
        return true;
    }
    LwVal v;
    if (e->kind == TT_E_PACK_EXPAND || e->kind == TT_E_CASE) return drop_part(f, e);
    if (lw_class(f, lw_type(f, e->ty)).address_only) return lw_expr(f, e, lw_want(LW_ANY), &v);
    if (!ty_is(e->ty, TY_TUPLE)) return drop_part(f, e);     /* the value goes before what was made for it */
    const LwScope own = lw_scope(f);
    if (!lw_expr(f, e, lw_want(LW_ANY), &v)) return false;
    lw_loosen(f, v);
    lw_end_scope(f, own);
    return true;
}

bool lw_ignore_whole(LwFn *f, const TtExpr *e, LwVal *out) {
    if (!lw_expr(f, e, lw_want(ty_is(e->ty, TY_TUPLE) ? LW_ANY : LW_IGNORE), out)) return false;
    *out = lw_plain(NULL);
    return true;
}

static void find_parts(LwFn *f, const TtExpr *e, const TtPat *pat, LwParts *out) {
    if (e->kind == TT_E_TUPLE && pat->kind == TT_P_TUPLE && pat->sub_count == e->as.list.count) {
        for (uint32_t i = 0; i < pat->sub_count; i++) find_parts(f, e->as.list.items[i], pat->subs[i], out);
        return;
    }
    const Ty *ty = lw_type(f, e->ty);
    IrValue *memory = pat->kind != TT_P_ANY && lw_class(f, ty).address_only ? lw_temp(f, ty) : NULL;
    *ONE_PUSH(f->cx->arena, &out->items) = (LwPart){.pat = pat, .e = e, .memory = memory};
}

bool lw_make_parts(LwFn *f, const TtExpr *e, const TtPat *pat, LwParts *out) {
    find_parts(f, e, pat, out);
    const LwScope temporaries = lw_scope(f);
    const LwLent lent = lw_lent(f);
    for (uint32_t i = 0; i < out->items.count; i++) {
        LwPart *p = &out->items.items[i];
        const bool ok = p->pat->kind == TT_P_ANY ? lw_unused(f, p->e)
                                                 : lw_expr(f, p->e, p->memory ? lw_into(p->memory) : lw_want(LW_OWNED), &p->v);
        if (!ok) return false;
        if (p->memory) p->made = lw_push_destroy_addr(f, p->memory);
    }
    for (uint32_t i = 0; i < out->items.count; i++) {
        LwPart *p = &out->items.items[i];
        if (p->memory) lw_cleanup_off(f, p->made);
        p->v.v = p->memory ? p->memory : p->pat->kind == TT_P_ANY ? NULL : lw_forward(f, p->v);
    }
    lw_end_making(f, temporaries, lent, e->ty);
    for (uint32_t i = 0; i < out->items.count; i++) {
        LwPart *p = &out->items.items[i];
        p->v = p->v.v ? lw_own(f, p->v.v) : lw_plain(NULL);
    }
    return true;
}

/* `(a, b).0`: no tuple is made. */
static bool one_of_several(LwFn *f, const TtExpr *tuple, uint32_t index, LwWant want, LwVal *out) {
    for (uint32_t i = 0; i < tuple->as.list.count; i++) {
        const TtExpr *item = tuple->as.list.items[i];
        if (i == index && want.use != LW_IGNORE ? !lw_expr(f, item, want, out) : !lw_unused(f, item)) return false;
    }
    if (want.use == LW_IGNORE) *out = lw_plain(NULL);
    return true;
}

static bool has_expansion(const TtExpr *tuple) {
    for (uint32_t i = 0; i < tuple->as.list.count; i++) if (tuple->as.list.items[i]->kind == TT_E_PACK_EXPAND) return true;
    return false;
}

/* An owned tuple is taken apart: the wanted element lives on, the others are left over. Those that must be in memory stay there
 * until the scope around it ends, also when a member of the wanted one is read, as in the stock compiler. */
typedef struct Taken { LwVal *parts; uint32_t count, index; } Taken;
typedef struct Path { ONE_VEC(Taken) steps; } Path;          /* `x.0.1`: from the outer tuple to the inner one */

static LwVal take_element(LwFn *f, LwVal tuple, uint32_t index, Path *path) {
    const uint32_t count = tuple.v->ty->as.tuple.count;
    LwVal *parts;
    if (tuple.v->is_addr) {
        parts = ONE_NEW_N(f->cx->arena, LwVal, count);
        lw_cleanup_off(f, tuple.cleanup);
        for (uint32_t i = 0; i < count; i++) {
            const TlClass is = lw_class(f, tuple.v->ty->as.tuple.elems[i].type);
            if (i == index && is.address_only) parts[i] = lw_own(f, irb_elem(&f->b, tuple.v, i));   /* ends in its place among the others */
            if (i == index || is.trivial) continue;
            IrValue *other = irb_elem(&f->b, tuple.v, i);
            if (!is.address_only) { parts[i] = lw_own(f, other); continue; }
            const LwScope before = lw_scope(f);
            lw_push_destroy_addr(f, other);
            lw_keep_memory(f, before);
        }
        if (!parts[index].v) parts[index] = lw_own(f, irb_elem(&f->b, tuple.v, index));
    } else {
        parts = lw_split(f, tuple, count);
    }
    *ONE_PUSH(f->cx->arena, &path->steps) = (Taken){parts, count, index};
    return parts[index];
}

/* The others in the order in which they stood. */
static void end_others(LwFn *f, const Path *path) {
    LwRests rests = {0};
    for (uint32_t s = 0; s < path->steps.count; s++) {
        const Taken *t = &path->steps.items[s];
        for (uint32_t i = 0; i < t->index; i++) lw_leave(f, t->parts[i], &rests);
    }
    for (uint32_t s = path->steps.count; s-- > 0;) {
        const Taken *t = &path->steps.items[s];
        for (uint32_t i = t->index + 1; i < t->count; i++) lw_leave(f, t->parts[i], &rests);
    }
    lw_end_rests(f, &rests);
}

static bool is_written_out(const TtExpr *elem) {
    const TtExpr *base = elem->as.elem.base;
    return base->kind == TT_E_TUPLE && elem->as.elem.index < base->as.list.count && !has_expansion(base);
}

static bool element(LwFn *f, const TtExpr *e, Path *path, LwVal *out) {
    const uint32_t index = e->as.elem.index;
    const TtExpr *base = e->as.elem.base;
    const bool deeper = base->kind == TT_E_ELEM && !base->lvalue && !is_written_out(base);
    if (deeper ? !element(f, base, path, out) : !lw_expr(f, base, lw_want(LW_ANY), out)) return false;
    if (ty_is_void(e->ty)) { *out = lw_plain(NULL); return true; }
    const bool is_part = lw_take_part(f, base, index, out);
    if (is_part && !out->v) return bug(f, "an element of a tuple is taken twice");
    if (!is_part && (!out->v || !ty_is(out->v->ty, TY_TUPLE) || index >= out->v->ty->as.tuple.count)) {
        return bug(f, "the element of something that is no tuple");
    }
    if (!is_part) *out = out->cleanup.index ? take_element(f, *out, index, path) : lw_plain(irb_elem(&f->b, out->v, index));
    return true;
}

bool lw_expr_elem(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    Path path = {0};
    if (e->lvalue) return bug(f, "a place is used as a value without a load");
    if (is_written_out(e)) return one_of_several(f, e->as.elem.base, e->as.elem.index, want, out);
    if (want.use == LW_IGNORE) return lw_expr(f, e->as.elem.base, want, out);
    if (!element(f, e, &path, out)) return false;
    end_others(f, &path);
    if (!out->v) return true;
    const Ty *wanted = lw_lowered(f, e->ty, want.pattern);
    if (out->v->ty != wanted) *out = lw_reabstract(f, *out, e->ty, tl_exact(), want.pattern);
    return out->v != NULL;
}

/* ---- Enum cases ---- */

/* What a case holds, the box of an indirect one left aside. *lowered NULL: nothing. Several values are one tuple. */
bool lw_case_payload(LwFn *f, const Ty *lowered_enum, const Dcl *the_case, const Ty **lowered, TlPattern *pattern) {
    OneCx *cx = f->cx;
    const Ty *type = dcl_type(cx, the_case), *payload;
    const GenSig *sig = NULL;
    *lowered = NULL;
    if (!ty_is(type, TY_FUNC) || !dcl_sig(cx, the_case, &sig)) {
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, f->b.loc, "it is not known what an enum case holds");
    }
    const TyFunc *func = &type->as.func;
    if (!func->param_count) return true;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(cx, the_case, &params, &count) || count != func->param_count) {
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, f->b.loc, "the names of what an enum case holds are not known");
    }
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, count);
    for (uint32_t i = 0; i < count; i++) elems[i] = (TyElem){.label = params[i].label, .type = func->params[i].type};
    payload = count == 1 ? elems[0].type : ty_tuple(cx, elems, count);
    *pattern = (TlPattern){payload, sig, false};
    /* The payload of an Optional is part of the lowered type, and that says already how it is held. */
    const Ty *wrapped = ty_wrapped(cx, lowered_enum);
    if (wrapped) { *lowered = wrapped; return true; }
    const Substs *subs = sig ? ty_nominal_substs(cx, lowered_enum, f->sig) : NULL;
    payload = sig && !subs ? NULL : ty_subst(cx, payload, subs, f->sig);
    *lowered = ty_known(payload) ? tl_lower(cx, payload, *pattern) : NULL;
    if (ty_known(*lowered)) return true;
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, f->b.loc, "it is not known how the values in an enum case are held");
}

typedef struct Case {
    const TtCall *call;
    const Dcl *decl;
    TtExpr **items;              /* the values of the arguments */
    const Ty *lowered, *payload; /* of the enum; of what it holds, NULL: nothing */
    TlPattern pattern;           /* of what it holds */
    bool boxed;
} Case;

static bool eval_payload(LwFn *f, const Case *c, LwWant want, LwVal *out) {
    want.pattern = c->pattern;
    if (c->call->arg_count == 1) return lw_expr(f, c->items[0], want, out);
    const Parts p = {c->items, c->call->arg_count, c->call->order, c->payload, c->pattern};
    return make_parts(f, &p, want, out);
}

static void free_box(LwFn *f, void *box, bool on_error) {
    (void)on_error;
    IrValue *v = box;
    const IrAttrs at = {.ty = v->def->at.ty};
    irb_inst(&f->b, IR_DEALLOC_BOX_OP, &v, 1, &at, NULL, 0);
}

/* The payload of an indirect case, in a box of its own. */
static bool eval_boxed(LwFn *f, const Case *c, LwVal *out) {
    IrValue *box = irb_alloc_box(&f->b, c->payload, NULL);
    LwCleanup unfilled = lw_push_cleanup(f, free_box, box);
    LwVal ignored;
    if (!eval_payload(f, c, lw_into(irb_project_box(&f->b, box, c->payload)), &ignored)) return false;
    lw_cleanup_off(f, unfilled);
    *out = lw_own(f, box);
    return true;
}

static IrValue *case_op(LwFn *f, IrOp op, IrValue *whole, const Dcl *the_case) {
    const IrAttrs at = {.decl = the_case};
    const IrInst *i = irb_inst(&f->b, op, &whole, 1, &at, NULL, 0);
    return i->result_count ? i->results[0] : NULL;
}

static bool case_in_memory(LwFn *f, const Case *c, IrValue *whole) {
    LwVal v = lw_plain(NULL);
    if (c->payload) {
        IrValue *slot = case_op(f, IR_INIT_ENUM_DATA_ADDR_OP, whole, c->decl);
        if (c->boxed ? !eval_boxed(f, c, &v) : !eval_payload(f, c, lw_into(slot), &v)) return false;
        if (c->boxed) lw_put(f, v, slot);
    }
    case_op(f, IR_INJECT_ENUM_ADDR_OP, whole, c->decl);
    return true;
}

static bool case_as_object(LwFn *f, const Case *c, LwVal *out) {
    LwVal v = lw_plain(NULL);
    IrValue *payload = NULL;
    if (c->payload) {
        if (c->boxed ? !eval_boxed(f, c, &v) : !eval_payload(f, c, lw_want(LW_OWNED), &v)) return false;
        payload = lw_forward(f, v);
        if (!payload) payload = irb_tuple(&f->b, ty_void(f->cx), NULL, 0);
    }
    *out = lw_own(f, irb_enum(&f->b, c->lowered, c->decl, payload));
    return true;
}

static bool begin_case(LwFn *f, const TtExpr *e, TlPattern pattern, Case *c) {
    const TtCall *call = &e->as.call;
    *c = (Case){.call = call, .decl = call->callee.decl, .lowered = lw_lowered(f, e->ty, pattern)};
    const Dcl *owner = ty_decl(c->lowered);
    if (!c->decl || c->decl->kind != DCL_CASE || !owner) return bug(f, "the case of something that is no enum");
    if (!lw_case_payload(f, c->lowered, c->decl, &c->payload, &c->pattern)) return false;
    if (ty_wrapped(f->cx, c->lowered)) c->pattern = tl_wrapped(f->cx, pattern);
    c->boxed = ((c->decl->flags | owner->flags) & DCL_F_INDIRECT) != 0;
    c->items = ONE_NEW_N(f->cx->arena, TtExpr *, call->arg_count + 1);
    for (uint32_t i = 0; i < call->arg_count; i++) {
        if (call->args[i].kind != TT_ARG_VALUE) return bug(f, "an enum case with an argument of another kind");
        c->items[i] = call->args[i].expr;
    }
    if (!c->payload == !call->arg_count) return true;
    return bug(f, "an enum case with another number of values than it is declared with");
}

bool lw_expr_case(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *base = e->as.call.callee.base;
    Case c;
    if (base && base->kind != TT_E_TYPE && !lw_expr(f, base, lw_want(LW_IGNORE), out)) return false;
    if (!begin_case(f, e, want.pattern, &c)) return false;
    TlClass held = lw_class(f, c.lowered);
    if (want.use == LW_IGNORE && held.known && !held.address_only && !c.boxed) {
        for (uint32_t n = 0; n < c.call->arg_count; n++) if (!lw_unused(f, c.items[c.call->order ? c.call->order[n] : n])) return false;
        *out = lw_plain(NULL);
        return true;
    }
    if (!held.known) return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, e->loc, "it is not known how an enum is held");
    if (!held.address_only) return case_as_object(f, &c, out);
    IrValue *whole = want.use == LW_INTO ? want.into : lw_temp(f, c.lowered);
    if (!case_in_memory(f, &c, whole)) return false;
    *out = want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, whole);
    return true;
}
