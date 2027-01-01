/*
 * lw_exist.c: existential values: making them, opening them, and the type of what is inside.
 *
 * There are four representations: memory that holds the value or a box (opaque), a class reference with witness tables
 * (class), the reference to a box (`any Error`) and a metatype with witness tables.
 */
#include "dcl_image.h"
#include "lw_flow.h"
#include "lw_foreign.h"
#include "lw_place.h"
#include "tt_priv.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); these lines go when they are there. */
typedef enum LwExist { LW_EX_NONE = 0, LW_EX_OPAQUE, LW_EX_CLASS, LW_EX_ERROR, LW_EX_META } LwExist;
LwExist lw_exist_kind(LwFn *f, const Ty *t);
bool lw_erase(LwFn *f, const TtExpr *e, const Ty *concrete, const Ty *exist, const Conf *const *confs, uint32_t count,
              LwWant want, LwVal *out);
LwVal lw_thick(LwFn *f, LwVal metatype);
LwVal lw_same_ref(LwFn *f, LwVal v, IrOp op, IrAttrs at);
typedef struct LwMerge LwMerge;
LwMerge *lw_merge(LwFn *f, const Ty *lowered, LwWant want);
void lw_merge_give(LwFn *f, LwMerge *m, LwVal v);
LwVal lw_merge_end(LwFn *f, LwMerge *m);
bool lw_opt_open(LwFn *f, LwVal v, IrBlock **none, IrValue **payload);

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_EXISTENTIALS, f->b.loc, "%s", what);
}

static IrValue *one(LwFn *f, IrOp op, IrValue *operand, IrAttrs at) {
    return irb_inst(&f->b, op, &operand, operand ? 1 : 0, &at, NULL, 0)->results[0];
}

LwExist lw_exist_kind(LwFn *f, const Ty *t) {
    if (ty_is(t, TY_EXIST_META)) return LW_EX_META;
    if (!ty_is(t, TY_EXIST)) return LW_EX_NONE;
    if (t->as.exist.any_object || t->as.exist.superclass) return LW_EX_CLASS;
    const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
    bool is_error = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (error && p == error) is_error = true;
        else if (!(p->flags & DCL_F_MARKER)) return LW_EX_OPAQUE;
    }
    return is_error ? LW_EX_ERROR : LW_EX_OPAQUE;
}

/* ---- Making one ---- */

/* A change of type that keeps the ownership: an owned value stays owned, and one that somebody else owns is only seen
 * differently, for as long as the scope lasts. */
LwVal lw_same_ref(LwFn *f, LwVal v, IrOp op, IrAttrs at) {
    if (v.cleanup.index) return lw_own(f, one(f, op, lw_forward(f, v), at));
    if (v.v->own != IR_OWNED) return lw_plain(one(f, op, v.v, at));
    IrValue *borrowed = irb_borrow(&f->b, v.v);
    lw_push_end_borrow(f, borrowed);
    return lw_plain(one(f, op, borrowed, at));
}

/* A metatype as the pointer to the metadata. A variable of a type like Int.Type holds none, since there is only one value,
 * and Objective-C holds the class objects. */
LwVal lw_thick(LwFn *f, LwVal metatype) {
    if (!metatype.v || metatype.v->is_addr) return metatype;
    if (metatype.v->ty->meta == TY_META_THIN) {
        return lw_plain(irb_metatype(&f->b, ty_metatype_as(f->cx, metatype.v->ty, TY_META_THICK)));
    }
    if (metatype.v->ty->meta != TY_META_OBJC) return metatype;
    const Ty *formal = ty_metatype_as(f->cx, metatype.v->ty, TY_META_NONE);
    return lw_plain(irb_cast(&f->b, IR_OBJC_TO_THICK_META_OP, metatype.v, formal));
}

typedef struct Erase {
    const TtExpr *value;
    const Ty *concrete, *exist;  /* formal */
    IrAttrs at;                  /* the conformances */
} Erase;

/* A big value lies in a box of its own, which is there before the value. */
static void free_unfilled(LwFn *f, void *memory, bool on_error) {
    (void)on_error;
    IrValue *v = memory;
    irb_inst(&f->b, IR_DEINIT_EXISTENTIAL_ADDR_OP, &v, 1, NULL, NULL, 0);
}

static bool into_opaque(LwFn *f, const Erase *x, LwWant want, LwVal *out) {
    const Ty *lowered = tl_lower(f->cx, x->exist, tl_exact());
    IrValue *memory = want.use == LW_INTO ? want.into : lw_temp(f, lowered);
    IrAttrs at = x->at;
    at.ty = x->concrete;
    at.ty2 = tl_lower(f->cx, x->concrete, tl_opaque());
    LwWant inner = lw_into(one(f, IR_INIT_EXISTENTIAL_ADDR_OP, memory, at));
    inner.pattern = tl_opaque();
    const LwCleanup unfilled = lw_push_cleanup(f, free_unfilled, memory);
    if (!lw_expr(f, x->value, inner, out)) return false;
    lw_cleanup_off(f, unfilled);
    *out = want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, memory);
    return true;
}

/* How `type` conforms to each protocol of an existential. */
static bool confs_of(LwFn *f, const Ty *type, const Ty *exist, IrAttrs *at) {
    const uint32_t count = exist->as.exist.proto_count;
    const Conf **confs = ONE_NEW_N(f->cx->arena, const Conf *, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        if (ty_conforms(f->cx, type, exist->as.exist.protos[i], f->sig, &confs[i]) == TY_YES) continue;
        return refuse(f, ONE_WHY_UNKNOWN, "it is not known how a value conforms to a protocol of its existential");
    }
    at->confs = confs;
    at->conf_count = count;
    return true;
}

/* ---- Errors ---- */

/* The value first, then its box, so that an error in between leaves no box behind. */
static LwVal box_error(LwFn *f, LwVal v, const Ty *concrete, IrAttrs at) {
    at.ty2 = concrete;
    IrValue *box = one(f, IR_ALLOC_ERROR_BOX_OP, NULL, at);
    lw_put(f, v, one(f, IR_PROJECT_ERROR_BOX_OP, box, (IrAttrs){.ty = concrete}));
    return lw_own(f, box);
}

/* An NSError is an `any Error` as it stands, and where Foundation is there no box may hide one: the program can see the
 * difference, in the type of the error and in how it prints. */
typedef enum ErrorForm { ERR_FAILED = 0, ERR_BOXED, ERR_OBJECT, ERR_STORES_ONE, ERR_MAY_HOLD_ONE } ErrorForm;

/* The image has every module of the SDK; a program that loads none with NSError only makes boxes, as stock does. */
static const Dcl *loaded_nserror(OneCx *cx) {
    const Dcl *d = dcl_known(cx, DCL_K_NSERROR), *module = d ? dcl_module_of(d) : NULL;
    return module && module->image && !dcl_image_is_linked(cx, module->image_id) ? NULL : d;
}

/* `conf`: how one that stores an NSError gives it. */
static ErrorForm error_form(LwFn *f, const Ty *concrete, const Ty **nserror, const Conf **conf) {
    const Dcl *object = loaded_nserror(f->cx), *stored = dcl_known(f->cx, DCL_K_BRIDGED_NSERROR);
    *nserror = object ? ty_nominal(f->cx, object, NULL, 0) : NULL;
    if (!object) return ERR_BOXED;
    for (const Ty *t = concrete; t; t = ty_superclass(f->cx, t, f->sig)) {
        if (t == *nserror) return ERR_OBJECT;
        if (!ty_known(t)) return refuse(f, ONE_WHY_UNKNOWN, "an error with an unknown superclass"), ERR_FAILED;
    }
    const TyAnswer holds = stored ? ty_conforms(f->cx, concrete, stored, f->sig, conf) : TY_NO;
    if (holds == TY_YES) return ERR_STORES_ONE;
    if (holds != TY_NO) return refuse(f, ONE_WHY_UNKNOWN, "it is not known whether an error stores an NSError"), ERR_FAILED;
    switch (concrete->kind) {
    case TY_PARAM: case TY_ASSOC: case TY_OPENED: case TY_OPAQUE: case TY_PACK_ELEMENT: return ERR_MAY_HOLD_ONE;
    default: return ERR_BOXED;
    }
}

static bool object_as_error(LwFn *f, LwVal object, const Ty *nserror, const Ty *exist, LwVal *out) {
    IrAttrs at = {.ty = exist};
    if (!confs_of(f, nserror, exist, &at)) return false;
    if (object.v->ty != nserror) object = lw_same_ref(f, object, IR_UPCAST_OP, (IrAttrs){.ty = nserror});
    *out = lw_same_ref(f, object, IR_INIT_EXISTENTIAL_REF_OP, at);
    return true;
}

static bool stored_as_error(LwFn *f, const Conf *stores, LwVal v, const Ty *nserror, const Ty *exist, LwVal *out) {
    LwVal object;
    return lw_call_witness(f, stores, DCL_K_STORED_NSERROR, v, &object) && object_as_error(f, object, nserror, exist, out);
}

/* What is inside a generic value or an existential: the library tells whether it holds an NSError. Both ways end in `m`,
 * which was made before `v`. */
static bool ask_for_object(LwFn *f, LwMerge *m, LwVal v, const Ty *concrete, const Ty *nserror, IrAttrs at) {
    const Dcl *ask = dcl_known(f->cx, DCL_K_EMBEDDED_NSERROR), *error = dcl_known(f->cx, DCL_K_ERROR);
    const GenSig *sig;
    const Conf *conf;
    if (!ask || !error || !dcl_sig(f->cx, ask, &sig) || !sig || sig->param_count != 1 ||
        ty_conforms(f->cx, concrete, error, f->sig, &conf) != TY_YES) {
        return refuse(f, ONE_WHY_UNKNOWN, "it is not known how to ask an error for its NSError");
    }
    LwVal seen = lw_plain(v.v), held;
    IrBlock *none;
    IrValue *object;
    if (!lw_call_decl(f, ask, ty_substs_with(f->cx, sig, &concrete, &conf), &seen, 1, lw_want(LW_OWNED), &held) ||
        !lw_opt_open(f, held, &none, &object)) return false;
    object = irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, object, nserror);
    if (!object_as_error(f, lw_own(f, object), nserror, at.ty, &held)) return false;
    lw_merge_give(f, m, held);
    irb_at(&f->b, none);
    lw_merge_give(f, m, box_error(f, v, concrete, at));
    return true;
}

static bool into_error(LwFn *f, const Erase *x, LwVal *out) {
    const Ty *nserror;
    const Conf *stores;
    const ErrorForm form = error_form(f, x->concrete, &nserror, &stores);
    if (form == ERR_FAILED) return false;
    IrAttrs at = x->at;
    at.ty = x->exist;
    LwVal v;
    if (form == ERR_STORES_ONE) {
        return lw_expr(f, x->value, lw_want(LW_BORROWED), &v) && stored_as_error(f, stores, v, nserror, x->exist, out);
    }
    LwWant inner = lw_want(form == ERR_OBJECT ? LW_ANY : LW_OWNED);
    inner.pattern = tl_opaque();
    if (form != ERR_MAY_HOLD_ONE) {
        if (!lw_expr(f, x->value, inner, &v)) return false;
        if (form == ERR_OBJECT) return object_as_error(f, v, nserror, x->exist, out);
        *out = box_error(f, v, x->concrete, at);
        return true;
    }
    LwMerge *m = lw_merge(f, tl_lower(f->cx, x->exist, tl_exact()), lw_want(LW_OWNED));
    if (!m) return false;
    const LwScope scope = lw_scope(f);
    if (!lw_expr(f, x->value, inner, &v) || !ask_for_object(f, m, v, x->concrete, nserror, at)) return false;
    lw_end_scope(f, scope);
    *out = lw_merge_end(f, m);
    return true;
}

static bool into_class_ref(LwFn *f, const Erase *x, LwVal *out) {
    LwVal v;
    if (!ty_is_class(f->cx, x->concrete, f->sig) && lw_exist_kind(f, x->concrete) != LW_EX_CLASS) {
        return refuse(f, ONE_WHY_UNKNOWN, "a class existential from something that is no class");
    }
    if (!lw_expr(f, x->value, lw_want(LW_ANY), &v)) return false;
    IrAttrs at = x->at;
    at.ty = x->exist;
    *out = lw_same_ref(f, v, IR_INIT_EXISTENTIAL_REF_OP, at);
    return true;
}

/* `any P.Type` holds thick metatypes, or the class objects of Objective-C protocols. */
static bool into_meta(LwFn *f, const Erase *x, LwVal *out) {
    const Ty *lowered = tl_lower(f->cx, x->exist, tl_exact());
    LwWant inner = lw_want(LW_ANY);
    inner.pattern = tl_opaque();
    LwVal v;
    if (!lw_expr(f, x->value, inner, &v)) return false;
    if (lowered->meta != TY_META_OBJC) v = lw_thick(f, v);
    else if (v.v->ty->meta == TY_META_THICK) v = lw_plain(irb_cast(&f->b, IR_THICK_TO_OBJC_META_OP, v.v, x->concrete));
    if (v.v->ty->meta != lowered->meta) return refuse(f, ONE_WHY_UNKNOWN, "a metatype in a form that cannot be erased");
    IrAttrs at = x->at;
    at.ty = x->exist;
    *out = lw_plain(one(f, IR_INIT_EXISTENTIAL_META_OP, v.v, at));
    return true;
}

/* The value of `e`, of the formal type `concrete`, as `exist`. */
bool lw_erase(LwFn *f, const TtExpr *e, const Ty *concrete, const Ty *exist, const Conf *const *confs, uint32_t count,
              LwWant want, LwVal *out) {
    if (want.use == LW_IGNORE) return lw_ignore_whole(f, e, out);
    const Erase x = {e, concrete, exist, {.confs = confs, .conf_count = count}};
    switch (lw_exist_kind(f, exist)) {
    case LW_EX_OPAQUE: return into_opaque(f, &x, want, out);
    case LW_EX_CLASS: return into_class_ref(f, &x, out);
    case LW_EX_ERROR: return into_error(f, &x, out);
    case LW_EX_META: return into_meta(f, &x, out);
    case LW_EX_NONE: break;
    }
    return refuse(f, ONE_WHY_BUG, "a value is erased to a type that is no existential");
}

bool lw_conv_erase(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    return lw_erase(f, value, value->ty, e->ty, e->as.convert.confs, e->as.convert.conf_count, want, out);
}

bool lw_conv_erase_meta(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return lw_conv_erase(f, e, want, out); }

/* ---- Opening ---- */

/* What is inside of `v`, with the type `opened`, or its metatype for LW_EX_META. */
static bool open_value(LwFn *f, LwVal v, LwExist kind, const Ty *opened, bool is_mutable, LwVal *out) {
    IrAttrs at = {.ty = opened, .flags = is_mutable ? IR_F_MUTABLE : 0u};
    switch (kind) {
    case LW_EX_OPAQUE:
        if (!v.v->is_addr) break;
        *out = lw_plain(one(f, IR_OPEN_EXISTENTIAL_ADDR_OP, v.v, at));
        return true;
    case LW_EX_CLASS:
        if (v.v->is_addr) break;
        *out = lw_same_ref(f, v, IR_OPEN_EXISTENTIAL_REF_OP, at);
        return true;
    case LW_EX_ERROR:
        if (v.v->is_addr) break;
        *out = lw_plain(one(f, IR_OPEN_ERROR_BOX_OP, v.v, at));
        return true;
    case LW_EX_META:
        if (v.v->is_addr) break;
        at.ty = ty_metatype(f->cx, opened);
        *out = lw_plain(one(f, IR_OPEN_EXISTENTIAL_META_OP, v.v, at));
        return true;
    case LW_EX_NONE: break;
    }
    return refuse(f, ONE_WHY_UNKNOWN, "an existential value in a form that cannot be opened");
}

bool lw_open_box(LwFn *f, LwVal v, const Ty *exist, const Ty *opened, bool is_mutable, LwVal *out) {
    return open_value(f, v, lw_exist_kind(f, exist), opened, is_mutable, out);
}

/* The existential type behind any number of `.Type`. */
static const Ty *instance_of(const Ty *t) {
    while (ty_is(t, TY_EXIST_META) || ty_is(t, TY_METATYPE)) t = t->as.inner;
    return t;
}

/* Whether an expression may reach a variable: by its name, or through a function of the same body that names it. */
typedef struct Reach { const Dcl *var; bool found; } Reach;

static bool look_for(void *ctx, const TtExpr *e) {
    Reach *r = ctx;
    const TtShape shape = tt_expr_shape(e->kind);
    const Dcl *d = shape == TT_SH_REF ? e->as.ref.decl : shape == TT_SH_CALL ? e->as.call.callee.decl : NULL;
    if (e->kind == TT_E_CLOSURE || (d && (d == r->var || (d->kind == DCL_FUNC && dcl_is_in_code(d))))) r->found = true;
    return !r->found;
}

/* A variable of this function that no closure keeps and `body` does not touch, or a stored part of one. */
static bool is_private(LwFn *f, const TtExpr *e, const TtExpr *body) {
    while (e && e->lvalue) {
        if (e->kind == TT_E_VAR) {
            const LwVar *var = dcl_is_in_code(e->as.ref.decl) ? lw_var(f, e->as.ref.decl) : NULL;
            Reach reach = {.var = e->as.ref.decl};
            const TtVisit visit = {.ctx = &reach, .expr = look_for};
            if (var && !var->box) tt_walk_expr(&visit, body);
            return var && !var->box && !reach.found;
        }
        if (e->kind == TT_E_MEMBER && e->as.ref.direct_storage) e = e->as.ref.base;
        else if (e->kind == TT_E_ELEM) e = e->as.elem.base;
        else if (e->kind == TT_E_FORCE) e = e->as.unary;
        else return false;
    }
    return false;
}

/* Making this value neither runs code of somebody else nor reads memory. */
static bool is_quiet(const TtExpr *e) {
    switch (e->kind) {
    case TT_E_PLACEHOLDER: case TT_E_TYPE: case TT_E_CLOSURE: return true;
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING: case TT_E_NIL:
        return !e->as.lit.conf || e->as.lit.raw == e->ty;
    case TT_E_VAR: return !e->lvalue && dcl_is_in_code(e->as.ref.decl);
    case TT_E_CONVERT: return e->as.convert.how == TT_C_WRAP && is_quiet(e->as.convert.expr);
    default: return false;
    }
}

static bool are_quiet(const TtCall *call) {
    for (uint32_t i = 0; i < call->arg_count; i++) {
        if (call->args[i].kind != TT_ARG_VALUE || !is_quiet(call->args[i].expr)) return false;
    }
    return true;
}

/* Whether what is opened is the first thing that `e` needs. */
static bool is_used_first(const TtExpr *e) {
    while (e && e->kind != TT_E_PLACEHOLDER) {
        switch (e->kind) {
        case TT_E_TRY: case TT_E_AWAIT: case TT_E_INOUT: case TT_E_DISCARD: e = e->as.unary; break;
        case TT_E_CONVERT: e = e->as.convert.expr; break;
        case TT_E_LOAD: e = e->as.load.place; break;
        case TT_E_ELEM: e = e->as.elem.base; break;
        case TT_E_MEMBER: e = e->as.ref.base; break;
        case TT_E_CALL: case TT_E_SUBSCRIPT: e = are_quiet(&e->as.call) ? e->as.call.callee.base : NULL; break;
        case TT_E_ASSIGN: e = is_quiet(e->as.binary.rhs) ? e->as.binary.lhs : NULL; break;
        default: return false;
        }
    }
    return e != NULL;
}

/* ---- Deferred opening for shared existential places ---- */

typedef struct OpenPlaceLink {
    struct OpenPlaceLink *prev;
    const LwFn *f;
    uint32_t hole;
    LwPlace *place;
} OpenPlaceLink;

static _Thread_local OpenPlaceLink *open_places;

LwPlace *lw_hole_place(LwFn *f, uint32_t hole) {
    for (OpenPlaceLink *it = open_places; it; it = it->prev) {
        if (it->f == f && it->hole == hole) return it->place;
    }
    return NULL;
}

static bool ty_has_opened_id(const Ty *t, uint32_t id) {
    if (!t || !(t->flags & TY_HAS_OPENED)) return false;
    switch (t->kind) {
    case TY_OPENED: return t->as.opened.id == id || ty_has_opened_id(t->as.opened.exist, id);
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++)
            if (ty_has_opened_id(t->as.nominal.args[i], id)) return true;
        return false;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            if (ty_has_opened_id(t->as.tuple.elems[i].type, id)) return true;
        return false;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++)
            if (ty_has_opened_id(t->as.func.params[i].type, id)) return true;
        return ty_has_opened_id(t->as.func.result, id) || ty_has_opened_id(t->as.func.thrown, id);
    case TY_EXIST:
        if (ty_has_opened_id(t->as.exist.superclass, id)) return true;
        for (uint32_t i = 0; i < t->as.exist.req_count; i++)
            if (ty_has_opened_id(t->as.exist.reqs[i].type, id)) return true;
        return false;
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++)
            if (ty_has_opened_id(t->as.pack.elems[i], id)) return true;
        return false;
    case TY_REF: return ty_has_opened_id(t->as.ref.type, id);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF:
    case TY_ERROR_BOX: case TY_BLOCK_STORAGE:
        return ty_has_opened_id(t->as.inner, id);
    case TY_ASSOC: return ty_has_opened_id(t->as.assoc.base, id);
    default: return false;
    }
}

typedef struct OpenScan { uint32_t hole, opened_id; bool bad; } OpenScan;

static bool scan_bad(void *ctx, const TtExpr *e) {
    OpenScan *s = ctx;
    if ((e->kind == TT_E_PLACEHOLDER && e->as.hole == s->hole) || ty_has_opened_id(e->ty, s->opened_id)) s->bad = true;
    return !s->bad;
}

static bool no_hole_or_opened(const TtExpr *e, uint32_t hole, uint32_t opened_id) {
    if (!e) return true;
    OpenScan s = {.hole = hole, .opened_id = opened_id};
    const TtVisit v = {.ctx = &s, .expr = scan_bad};
    tt_walk_expr(&v, e);
    return !s.bad;
}

static bool is_place_chain_of_hole(const TtExpr *e, uint32_t hole, uint32_t opened_id) {
    if (!e) return false;
    switch (e->kind) {
    case TT_E_PLACEHOLDER: return e->as.hole == hole;
    /* The getter can finish its access before a method on the value
     * evaluates its arguments if the value no longer names the opening. */
    case TT_E_LOAD:
        return !ty_has_opened_id(e->ty, opened_id) && is_place_chain_of_hole(e->as.load.place, hole, opened_id);
    case TT_E_MEMBER: return is_place_chain_of_hole(e->as.ref.base, hole, opened_id);
    case TT_E_SUBSCRIPT:
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
            if (e->as.call.args[i].kind != TT_ARG_VALUE ||
                !no_hole_or_opened(e->as.call.args[i].expr, hole, opened_id)) return false;
        }
        return is_place_chain_of_hole(e->as.call.callee.base, hole, opened_id);
    case TT_E_ELEM: return is_place_chain_of_hole(e->as.elem.base, hole, opened_id);
    case TT_E_FORCE: return is_place_chain_of_hole(e->as.unary, hole, opened_id);
    case TT_E_CONVERT:
        return e->as.convert.how == TT_C_IUO && is_place_chain_of_hole(e->as.convert.expr, hole, opened_id);
    default: return false;
    }
}

static bool call_can_defer(const TtCall *call, uint32_t hole, uint32_t opened_id) {
    bool base_has = is_place_chain_of_hole(call->callee.base, hole, opened_id);
    if (!base_has && !no_hole_or_opened(call->callee.base, hole, opened_id)) return false;
    if (!no_hole_or_opened(call->value, hole, opened_id)) return false;
    bool arg_has = false;
    for (uint32_t i = 0; i < call->arg_count; i++) {
        const TtArg *a = &call->args[i];
        if (a->kind == TT_ARG_VALUE && a->expr && a->expr->kind == TT_E_INOUT) {
            if (is_place_chain_of_hole(a->expr->as.unary, hole, opened_id)) { arg_has = true; continue; }
            if (!no_hole_or_opened(a->expr->as.unary, hole, opened_id)) return false;
            continue;
        }
        if (a->kind == TT_ARG_PACK) {
            for (uint32_t j = 0; j < a->item_count; j++)
                if (!no_hole_or_opened(a->items[j], hole, opened_id)) return false;
            continue;
        }
        if (!no_hole_or_opened(a->expr, hole, opened_id)) return false;
    }
    return base_has || arg_has;
}

static bool can_defer_open(const TtExpr *body, uint32_t hole, uint32_t opened_id) {
    while (body) {
        switch (body->kind) {
        case TT_E_TRY: case TT_E_AWAIT: case TT_E_DISCARD: body = body->as.unary; break;
        case TT_E_CONVERT:
            if (body->as.convert.how != TT_C_WRAP) return false;
            body = body->as.convert.expr;
            break;
        case TT_E_LET:
            if (!no_hole_or_opened(body->as.open.value, hole, opened_id)) return false;
            body = body->as.open.body;
            break;
        case TT_E_ASSIGN:
            return is_place_chain_of_hole(body->as.binary.lhs, hole, opened_id) &&
                   no_hole_or_opened(body->as.binary.rhs, hole, opened_id);
        case TT_E_LOAD:
            return is_place_chain_of_hole(body->as.load.place, hole, opened_id);
        case TT_E_CALL: case TT_E_SUBSCRIPT:
            return !ty_has_opened_id(body->ty, opened_id) && call_can_defer(&body->as.call, hole, opened_id);
        default: return false;
        }
    }
    return false;
}

/* A getter opens self for just its call, choosing read or modify from its signature. Delay the open for other
 * operations too if evaluating an argument or the new value can observe the access. */
static bool open_place(LwFn *f, const TtExpr *e, LwExist kind, const Ty *opened, IrAccess access,
                       LwVal *out, LwPlace **deferred) {
    if (kind != LW_EX_OPAQUE) return refuse(f, ONE_WHY_TODO, "changing a class or error existential through its protocol");
    const TtExpr *value = e->as.open.value, *body = e->as.open.body;
    const bool later = !is_used_first(body) && !is_private(f, value, body);
    const TtExpr *base = body->kind == TT_E_CALL ? body->as.call.callee.base : body;
    const bool load = base && base->kind == TT_E_LOAD && !ty_has_opened_id(base->ty, opened->as.opened.id);
    const bool defer = (later || load) && can_defer_open(body, e->as.open.hole, opened->as.opened.id);
    if (later && !defer) return refuse(f, ONE_WHY_TODO, "a shared existential is changed with a value that is made while it is open");
    LwPlace *place = place_find(f, value, access);
    if (!place) return false;
    if (defer) {
        *deferred = lw_place_opened(f, place, opened);
        return *deferred != NULL;
    }
    IrValue *addr = lw_place_open(f, place, access);
    return addr && open_value(f, lw_plain(addr), kind, opened, access == IR_ACCESS_MODIFY, out);
}

/* The trees number what they open like their holes, and one that comes later may have any number that is free now. */
uint32_t lw_new_opened(LwFn *f) {
    const uint32_t id = tt_new_hole(f->cx);
    if (f->func->opened_count <= id) f->func->opened_count = id + 1;
    return id;
}

static bool open_and_use(LwFn *f, const TtExpr *e, IrAccess access, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.open.value;
    const uint32_t id = e->as.open.opened_id;
    const LwExist kind = lw_exist_kind(f, value->ty);
    const Ty *exist = instance_of(value->ty);
    LwVal v, opened;
    LwPlace *deferred = NULL;
    if (kind == LW_EX_NONE || !ty_is(exist, TY_EXIST)) return refuse(f, ONE_WHY_BUG, "something that is no existential is opened");
    if (kind == LW_EX_META && value->ty->as.inner != exist) return refuse(f, ONE_WHY_TODO, "a metatype of a metatype is opened");
    if (f->func->opened_count <= id) f->func->opened_count = id + 1;
    const Ty *type = ty_opened(f->cx, id, exist);
    if (value->lvalue) {
        if (!open_place(f, e, kind, type, access, &opened, &deferred)) return false;
    } else if (!lw_expr(f, value, lw_want(LW_ANY), &v) || !open_value(f, v, kind, type, false, &opened)) {
        return false;
    }
    if (deferred) {
        OpenPlaceLink link = {.prev = open_places, .f = f, .hole = e->as.open.hole, .place = deferred};
        open_places = &link;
        const bool ok = lw_expr(f, e->as.open.body, want, out);
        open_places = link.prev;
        return ok;
    }
    lw_bind_hole(f, e->as.open.hole, opened);
    return lw_expr(f, e->as.open.body, want, out);
}

/* Optional binding can start an access while finding the receiver, before the getter is called. A writable
 * requirement can still have an ordinary getter. Check each getter on the way back to the opened receiver. */
static bool getter_access(LwFn *f, const TtExpr *e, IrAccess *access) {
    const TtExpr *body = e->as.open.body;
    while (body->kind == TT_E_CONVERT && (body->as.convert.how == TT_C_ERASE || body->as.convert.how == TT_C_WRAP))
        body = body->as.convert.expr;
    if (body->kind != TT_E_LOAD) return false;
    const TtExpr *place = body->as.load.place;
    bool mutating = false;
    do {
        if (!place || (place->kind != TT_E_MEMBER && place->kind != TT_E_SUBSCRIPT)) return false;
        const TtRef *ref = place->kind == TT_E_MEMBER ? &place->as.ref : &place->as.call.callee;
        DclStorage storage;
        if (!ref->decl || !dcl_storage(f->cx, ref->decl, &storage)) return false;
        mutating |= storage.get_mutating;
        place = ref->base;
    } while (place && place->kind != TT_E_PLACEHOLDER);
    if (!place || place->as.hole != e->as.open.hole) return false;
    *access = mutating ? IR_ACCESS_MODIFY : IR_ACCESS_READ;
    return true;
}

/* A conversion such as erasure can need the opened type before the load. End that access once the converted
 * result is safe to keep, just as for a temporary class or error object made only to be opened. */
bool lw_expr_open(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.open.value;
    const LwExist kind = lw_exist_kind(f, value->ty);
    IrAccess access = IR_ACCESS_MODIFY;
    const bool getter = kind == LW_EX_OPAQUE && value->lvalue && !e->lvalue && getter_access(f, e, &access);
    const bool converted = getter && e->as.open.body->kind == TT_E_CONVERT;
    const bool temporary = (kind == LW_EX_CLASS || kind == LW_EX_ERROR) && !value->lvalue && !e->lvalue &&
                           lw_makes_temporary(f, value);
    Outlive o;
    if (!(converted || temporary) || !lw_can_copy(f, lw_type(f, e->ty))) return open_and_use(f, e, access, want, out);
    if (!place_outlive_begin(f, e->ty, want, &o) || !open_and_use(f, e, access, o.inner, out)) return false;
    *out = place_outlive_end(f, &o, *out);
    return true;
}

/* ---- any P & Q to any P ---- */

static bool reopen_opaque(LwFn *f, LwVal inside, const Ty *opened, const Ty *to, IrAttrs at, LwWant want, LwVal *out) {
    IrValue *memory = want.use == LW_INTO ? want.into : lw_temp(f, tl_lower(f->cx, to, tl_exact()));
    at.ty = opened;
    at.ty2 = tl_lower(f->cx, opened, tl_opaque());
    lw_put(f, inside, one(f, IR_INIT_EXISTENTIAL_ADDR_OP, memory, at));
    *out = want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, memory);
    return true;
}

static bool reopen_error(LwFn *f, LwVal inside, const Ty *opened, const Ty *to, IrAttrs at, LwVal *out) {
    const Ty *nserror;
    const Conf *stores;
    const ErrorForm form = error_form(f, opened, &nserror, &stores);
    if (form == ERR_FAILED) return false;
    at.ty = to;
    if (form == ERR_OBJECT) return object_as_error(f, inside, nserror, to, out);
    if (form == ERR_STORES_ONE) return stored_as_error(f, stores, inside, nserror, to, out);
    if (form == ERR_BOXED) { *out = box_error(f, inside, opened, at); return true; }
    LwMerge *m = lw_merge(f, tl_lower(f->cx, to, tl_exact()), lw_want(LW_OWNED));
    if (!m) return false;
    const LwScope scope = lw_scope(f);
    if (!ask_for_object(f, m, lw_plain(inside.v), opened, nserror, at)) return false;
    lw_end_scope(f, scope);
    *out = lw_merge_end(f, m);
    return true;
}

bool lw_conv_exist_to_exist(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    const LwExist from = lw_exist_kind(f, value->ty), to = lw_exist_kind(f, e->ty);
    const Ty *exist = instance_of(value->ty), *target = instance_of(e->ty);
    LwVal v, inside;
    if (want.use == LW_IGNORE) return lw_expr(f, value, want, out);
    if (from == LW_EX_NONE || to == LW_EX_NONE || !ty_is(exist, TY_EXIST) || !ty_is(target, TY_EXIST)) {
        return refuse(f, ONE_WHY_BUG, "a conversion between types that are no existentials");
    }
    if ((from == LW_EX_META) != (to == LW_EX_META)) return refuse(f, ONE_WHY_BUG, "an existential and a metatype of one");
    if (!lw_expr(f, value, lw_want(LW_ANY), &v)) return false;
    if (v.v && v.v->ty == tl_lower(f->cx, e->ty, tl_exact())) { *out = v; return true; }
    const Ty *opened = ty_opened(f->cx, lw_new_opened(f), exist);
    IrAttrs at = {0};
    if (!confs_of(f, opened, target, &at) || !open_value(f, v, from, opened, false, &inside)) return false;
    at.ty = e->ty;
    switch (to) {
    case LW_EX_OPAQUE: return reopen_opaque(f, inside, opened, e->ty, at, want, out);
    case LW_EX_ERROR: return reopen_error(f, inside, opened, e->ty, at, out);
    case LW_EX_CLASS:
        if (from != LW_EX_CLASS) return refuse(f, ONE_WHY_BUG, "a class existential from one that holds any type");
        *out = lw_same_ref(f, inside, IR_INIT_EXISTENTIAL_REF_OP, at);
        return true;
    case LW_EX_META:
        *out = lw_plain(one(f, IR_INIT_EXISTENTIAL_META_OP, lw_thick(f, inside).v, at));
        return true;
    case LW_EX_NONE: break;
    }
    return false;
}

/* ---- type(of:) ---- */

/* Whether the type of the value may differ from its static type. A metatype does not say: type(of: t) for a t of the type
 * Animal.Type is Animal.Type, also when it holds a subclass. */
static bool is_dynamic(LwFn *f, const Ty *t) {
    return ty_is_class(f->cx, t, f->sig) || ty_is(t, TY_PARAM) || ty_is(t, TY_ASSOC) || ty_is(t, TY_OPAQUE) ||
           ty_is(t, TY_OPENED) || ty_is(t, TY_PACK_ELEMENT) || ty_is(t, TY_SELF);
}

static bool type_of_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.unary;
    if (lw_exist_kind(f, value->ty) != LW_EX_NONE) {
        if (!ty_is(e->ty, TY_EXIST_META)) return refuse(f, ONE_WHY_BUG, "the type of an existential value is another one");
        if (!lw_expr(f, value, lw_want(LW_BORROWED), out)) return false;
        *out = lw_plain(one(f, IR_EXISTENTIAL_METATYPE_OP, out->v, (IrAttrs){.ty = e->ty}));
        return true;
    }
    if (!is_dynamic(f, value->ty)) {
        if (!lw_expr(f, value, lw_want(LW_IGNORE), out)) return false;
        *out = lw_plain(lw_metatype(f, e->ty, tl_lower(f->cx, e->ty, want.pattern)));
        return out->v != NULL;
    }
    if (!lw_expr(f, value, lw_want(LW_BORROWED), out)) return false;
    *out = lw_plain(one(f, IR_VALUE_METATYPE_OP, out->v, (IrAttrs){.ty = e->ty}));
    return true;
}

/* A type is all that is wanted: an object made only for it ends here, but an existential in memory with the scope
 * around it, as when it is opened. */
bool lw_expr_type_of(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (lw_exist_kind(f, e->as.unary->ty) == LW_EX_OPAQUE) return type_of_value(f, e, want, out);
    const LwScope scope = lw_scope(f);
    if (!type_of_value(f, e, want, out)) return false;
    lw_end_scope(f, scope);
    return true;
}
