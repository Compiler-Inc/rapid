/*
 * tb_call.c: calls, operators and subscripts, and their arguments: defaults, variadics, packs, autoclosures, `&x`.
 *
 * The callee is built before the arguments and these in the order in which they are evaluated, since closures are
 * numbered as they are met. The nodes stand in the order of the parameters.
 */
#include "tb.h"
#include "dcl_lists.h"
#include "dcl_sendable.h"
#include "tt_priv.h"
#include "ty_say.h"
#include "typecheck.h"

#include <string.h>

/* ---- Arguments ---- */

static bool is_sendable_erasure(OneCx *cx, const Ty *from, const Ty *to, bool nested, bool *dropped) {
    if (from == to) return true;
    if (!ty_known(from) || !ty_known(to) || from->kind != to->kind) return false;
    switch (from->kind) {
    case TY_EXIST: {
        if (!nested && cx->options->language_mode >= 6u) return false;
        if (from->as.exist.any_object != to->as.exist.any_object ||
            from->as.exist.superclass != to->as.exist.superclass ||
            from->as.exist.inverses != to->as.exist.inverses ||
            from->as.exist.req_count != to->as.exist.req_count) return false;
        for (uint32_t i = 0; i < from->as.exist.req_count; i++) {
            const GenReq *a = &from->as.exist.reqs[i], *b = &to->as.exist.reqs[i];
            if (a->kind != b->kind || a->subject != b->subject || a->proto != b->proto || a->type != b->type) return false;
        }
        for (uint32_t i = 0; i < to->as.exist.proto_count; i++) {
            bool found = false;
            for (uint32_t j = 0; j < from->as.exist.proto_count; j++)
                if (from->as.exist.protos[j] == to->as.exist.protos[i]) { found = true; break; }
            if (!found) return false;
        }
        for (uint32_t i = 0; i < from->as.exist.proto_count; i++) {
            bool found = false;
            for (uint32_t j = 0; j < to->as.exist.proto_count; j++)
                if (from->as.exist.protos[i] == to->as.exist.protos[j]) { found = true; break; }
            if (found) continue;
            if (!dcl_is_known(cx, from->as.exist.protos[i], DCL_K_SENDABLE)) return false;
            *dropped = true;
        }
        return true;
    }
    case TY_EXIST_META:
        return is_sendable_erasure(cx, from->as.inner, to->as.inner, true, dropped);
    case TY_NOMINAL:
        if (from->as.nominal.decl != to->as.nominal.decl ||
            from->as.nominal.arg_count != to->as.nominal.arg_count || !from->as.nominal.arg_count) return false;
        for (uint32_t i = 0; i < from->as.nominal.arg_count; i++)
            if (!is_sendable_erasure(cx, from->as.nominal.args[i], to->as.nominal.args[i], true, dropped)) return false;
        return true;
    case TY_TUPLE:
        if (from->as.tuple.count != to->as.tuple.count) return false;
        for (uint32_t i = 0; i < from->as.tuple.count; i++) {
            if (!sv_eq(from->as.tuple.elems[i].label, to->as.tuple.elems[i].label)) return false;
            if (!is_sendable_erasure(cx, from->as.tuple.elems[i].type, to->as.tuple.elems[i].type, true, dropped)) return false;
        }
        return true;
    default:
        return false;
    }
}

static bool is_preconcurrency_inout(OneCx *cx, const TtExpr *place, const Ty *want) {
    const Dcl *decl = NULL;
    if (place->kind == TT_E_VAR || place->kind == TT_E_MEMBER) decl = place->as.ref.decl;
    else if (place->kind == TT_E_SUBSCRIPT) decl = place->as.call.callee.decl;
    if (!decl || !dcl_predates_concurrency(cx, decl)) return false;
    bool dropped = false;
    return is_sendable_erasure(cx, place->ty, want, false, &dropped) && dropped;
}

static TtExpr *place_of(TbFn *f, const AstExpr *place, const Ty *want) {
    TtExpr *x = tb_link(f, tb_core(place));     /* in parentheses it would end here and be read */
    return x && x->lvalue && x->ty != want && ty_wrapped(f->cx, x->ty) == want ? tb_forced(f, place, x) : x;
}

/* `at` is where the `&` stands: what is wrong with the access is said there. */
static TtExpr *pass_inout(TbFn *f, TtExpr *x, const Ty *want, SrcLoc at, bool to_c) {
    if (!x) return NULL;
    if (!x->lvalue) {
        tb_refuse(f, UNKNOWN, ACCESSORS, x->loc, "an argument is passed inout and is no place");
        return NULL;
    }
    /* Weak and unowned storage is opened into a strong temporary and
     * written back at the end of the access, including on a throw. */
    const Ty *value = x->ty->kind == TY_REF ? x->ty->as.ref.type : x->ty;
    TtExpr *e = tb_node(f, TT_E_INOUT, value, at);
    e->as.unary = x;
    if (!to_c && value != want && is_preconcurrency_inout(f->cx, x, want)) return e;
    return to_c ? tb_convert_for_c(f, e, want) : tb_convert(f, e, want, false);
}

SrcLoc tb_start_of(const AstExpr *e) {
    for (;;) {
        const AstExpr *first = NULL;
        switch (e->kind) {
        case EXPR_MEMBER: first = e->as.member.base; break;
        case EXPR_CALL: case EXPR_SUBSCRIPT: first = e->as.call.callee; break;
        case EXPR_SPECIALIZE: first = e->as.specialize.base; break;
        case EXPR_FORCE_UNWRAP: case EXPR_OPTIONAL_CHAIN: first = e->as.unary.inner; break;
        case EXPR_BINARY: case EXPR_ASSIGN: first = e->as.op_expr.lhs; break;
        case EXPR_TERNARY: first = e->as.ternary.cond; break;
        case EXPR_CAST: first = e->as.cast.expr; break;
        default: break;
        }
        if (!first) return e->loc;
        e = first;
    }
}

static TtExpr *inout_of(TbFn *f, const AstExpr *place, const Ty *want, bool to_c) {
    const AstExpr *inner = place->kind == EXPR_INOUT ? place->as.unary.inner : place;
    f->write_depth++;
    TtExpr *p = place_of(f, inner, want);
    f->write_depth--;
    return pass_inout(f, p, want, tb_start_of(place), to_c);
}

TtExpr *tb_inout(TbFn *f, const AstExpr *place, const Ty *want) { return inout_of(f, place, want, false); }

/* What a function or method of a header is given. */
static TtExpr *c_argument(TbFn *f, const TqArg *a, const TyParam *p) {
    const AstExpr *x = a->exprs[0];
    return x->kind == EXPR_INOUT ? inout_of(f, x, p->type, true) : tb_value_for_c(f, x, p->type);
}

static TtExpr *plain_argument(TbFn *f, const TqArg *a, const TyParam *p) {
    const AstExpr *x = a->exprs[0];
    if (x->kind == EXPR_INOUT || p->own == TY_OWN_INOUT) return tb_inout(f, x, p->type);
    if (p->autoclosure && !a->forwards) return tb_autoclosure(f, x, p->type);
    return tb_value_as(f, x, p->type);
}

static TtExpr *variadic_argument(TbFn *f, const TqArg *a, const TyParam *p, SrcLoc loc) {
    const Dcl *array = dcl_known(f->cx, DCL_K_ARRAY);
    if (!array) {
        tb_refuse(f, UNKNOWN, COLLECTIONS, loc, "the array type of the library is not known");
        return NULL;
    }
    TtExpr *e = tb_node(f, TT_E_ARRAY, ty_nominal(f->cx, array, &p->type, 1), loc);
    TtExpr **items = a->count ? ONE_NEW_N(f->cx->arena, TtExpr *, a->count) : NULL;
    bool ok = true;
    for (uint32_t i = 0; i < a->count; i++) {
        items[i] = tb_value_as(f, a->exprs[i], p->type);
        ok = items[i] && ok;
    }
    e->as.list.items = items;
    e->as.list.count = a->count;
    return ok ? e : NULL;
}

static bool pack_argument(TbFn *f, const TqArg *a, const TyParam *params, TtArg *out) {
    TtExpr **items = a->count ? ONE_NEW_N(f->cx->arena, TtExpr *, a->count) : NULL;
    bool ok = true;
    for (uint32_t i = 0; i < a->count; i++) {
        TqArg one = {.kind = TQ_ARG_VALUE, .exprs = &a->exprs[i], .count = 1};
        items[i] = plain_argument(f, &one, &params[i]);
        ok = items[i] && ok;
    }
    out->kind = TT_ARG_PACK;
    out->items = items;
    out->item_count = a->count;
    return ok;
}

/* ---- Default arguments ---- */

static bool is_plain_literal(const AstExpr *e) {
    e = tb_core(e);
    if (e->kind == EXPR_ARRAY) return e->as.array.elem_count == 0;
    if (e->kind == EXPR_DICT) return e->as.dict.elem_count == 0;
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs) {
        return e->as.op_expr.rhs->kind == EXPR_INT || e->as.op_expr.rhs->kind == EXPR_FLOAT;
    }
    return e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_BOOL || e->kind == EXPR_STRING
        || e->kind == EXPR_NIL;
}

static AstExprKind default_literal_kind(const AstExpr *e) {
    e = tb_core(e);
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs) {
        if (e->as.op_expr.rhs->kind == EXPR_INT || e->as.op_expr.rhs->kind == EXPR_FLOAT) return e->as.op_expr.rhs->kind;
    }
    if (e->kind == EXPR_POUND_EXPR && !ast_is_expanded(e)) {
        static const char *const strings[] = {"#file", "#fileID", "#filePath", "#function"};
        for (size_t i = 0; i < sizeof strings / sizeof *strings; i++)
            if (sv_eq_cstr(e->as.pound.name, strings[i])) return EXPR_STRING;
        if (sv_eq_cstr(e->as.pound.name, "#line") || sv_eq_cstr(e->as.pound.name, "#column")) return EXPR_INT;
    }
    return e->kind;
}

typedef struct DefaultLitTq {
    TqApi api;
    const Ty *type, *want;
    TqLiteral lit;
} DefaultLitTq;

static const Ty *dl_type(void *ctx, const AstExpr *e) { (void)e; return ((const DefaultLitTq *)ctx)->type; }
static const Ty *dl_want(void *ctx, const AstExpr *e) { (void)e; return ((const DefaultLitTq *)ctx)->want; }
static const TqLiteral *dl_literal(void *ctx, const AstExpr *e) { (void)e; return &((const DefaultLitTq *)ctx)->lit; }
static bool dl_forces(void *ctx, const AstExpr *e, bool *known) { (void)ctx; (void)e; *known = true; return false; }
static bool dl_is_lvalue(void *ctx, const AstExpr *e, bool *out) { (void)ctx; (void)e; *out = false; return true; }
static const AstExpr *dl_replaced(void *ctx, const AstExpr *e) { (void)ctx; (void)e; return NULL; }
static const TqRef *dl_ref(void *ctx, const AstExpr *e) { (void)ctx; (void)e; return NULL; }
static const TqCall *dl_call(void *ctx, const AstExpr *e) { (void)ctx; (void)e; return NULL; }
static const Ty *dl_value_param(void *ctx, const AstExpr *e) { (void)ctx; (void)e; return NULL; }
static const char *dl_why(void *ctx) { (void)ctx; return NULL; }

/* A caller-evaluated literal (`nil`, `[]`, `[:]`, `#line`, `#function`, plain literals) gets its conformance in the
 * caller's generic signature for the substituted parameter type, even in the same file or inside a generic caller. */
static const TqApi *caller_literal_tq(TbFn *f, const AstExpr *expr, const Ty *want) {
    if (!ty_known(want)) return NULL;
    const AstExpr *core = tb_core(expr);
    const AstExprKind kind = default_literal_kind(core);
    if (kind == EXPR_ARRAY && core->as.array.elem_count) return NULL;
    if (kind == EXPR_DICT && core->as.dict.elem_count) return NULL;
    DclKnown protos[3];
    uint32_t proto_count = 0;
    const char *own_alias = NULL;
    switch (kind) {
        case EXPR_INT: protos[0] = DCL_K_BY_INTEGER; proto_count = 1; own_alias = "IntegerLiteralType"; break;
        case EXPR_FLOAT: protos[0] = DCL_K_BY_FLOAT; proto_count = 1; own_alias = "FloatLiteralType"; break;
        case EXPR_BOOL: protos[0] = DCL_K_BY_BOOL; proto_count = 1; own_alias = "BooleanLiteralType"; break;
        case EXPR_NIL: protos[0] = DCL_K_BY_NIL; proto_count = 1; break;
        case EXPR_ARRAY: protos[0] = DCL_K_BY_ARRAY; proto_count = 1; break;
        case EXPR_DICT: protos[0] = DCL_K_BY_DICTIONARY; proto_count = 1; break;
        case EXPR_STRING:
            protos[0] = DCL_K_BY_STRING;
            proto_count = 1;
            if (core->kind == EXPR_STRING) {
                protos[1] = DCL_K_BY_CLUSTER;
                protos[2] = DCL_K_BY_SCALAR;
                proto_count = 3;
            }
            own_alias = "StringLiteralType";
            break;
        default: return NULL;
    }
    if (own_alias && f->cx->options->module_name && dcl_find_type(f->cx, f->cx->options->module_name, own_alias)) return NULL;
    const Ty *t = want;
    while (kind != EXPR_NIL && ty_wrapped(f->cx, t)) t = ty_wrapped(f->cx, t);
    if (t->kind == TY_EXIST) {
        const DclKnown def = kind == EXPR_INT ? DCL_K_INT : kind == EXPR_FLOAT ? DCL_K_DOUBLE :
                             kind == EXPR_BOOL ? DCL_K_BOOL : kind == EXPR_STRING ? DCL_K_STRING : DCL_K_COUNT;
        const Dcl *d = def != DCL_K_COUNT ? dcl_known(f->cx, def) : NULL;
        if (!d) return NULL;
        t = ty_nominal(f->cx, d, NULL, 0);
    }
    TqLiteral lit = {.type = t};
    const bool direct_nil = kind == EXPR_NIL && ty_wrapped(f->cx, t) != NULL;
    const Dcl *direct_coll = kind == EXPR_ARRAY ? dcl_known(f->cx, DCL_K_ARRAY) :
                             kind == EXPR_DICT ? dcl_known(f->cx, DCL_K_DICTIONARY) : NULL;
    const bool direct = direct_nil || (direct_coll && t->kind == TY_NOMINAL && t->as.nominal.decl == direct_coll);
    if (!direct) {
        const GenSig *in = tb_sig(f);
        const Dcl *proto = NULL;
        for (uint32_t i = 0; i < proto_count; i++) {
            const Dcl *cand = dcl_known(f->cx, protos[i]);
            if (!cand) return NULL;
            const TyAnswer ans = ty_conforms(f->cx, t, cand, in, &lit.conf);
            if (ans == TY_YES) { proto = cand; break; }
            if (ans == TY_CANNOT_TELL) return NULL;
        }
        if (!proto || !lit.conf) return NULL;
        DclList inits = {0};
        if (!dcl_lookup(f->cx, proto, sv_from_cstr("init"), &inits)) return NULL;
        const Dcl *req = NULL;
        for (uint32_t i = 0; i < inits.count && !req; i++)
            if (inits.items[i]->kind == DCL_INIT && inits.items[i]->parent == proto) req = inits.items[i];
        const DclParam *params = NULL;
        uint32_t count = 0;
        const GenSig *rsig = NULL;
        if (!req || !dcl_params(f->cx, req, &params, &count) || !dcl_sig(f->cx, req, &rsig) || !rsig) return NULL;
        const Substs *subs = ty_substs(f->cx, rsig, &t, in);
        if (!subs) return NULL;
        if (count && kind != EXPR_NIL) {
            lit.raw = ty_subst(f->cx, params[0].type, subs, in);
            if (!ty_known(lit.raw)) return NULL;
        }
        const Conf *stated = lit.conf;
        while (stated->kind == CONF_INHERITED) stated = stated->base;
        lit.init = req;
        if (stated->kind == CONF_CONCRETE) {
            DclWitness w = {0};
            if (dcl_witness(f->cx, stated->stated, req, &w) && w.decl && !w.is_default) lit.init = w.decl;
        }
    }
    DefaultLitTq *dl = ONE_NEW(f->cx->arena, DefaultLitTq);
    dl->type = t;
    dl->want = want;
    dl->lit = lit;
    dl->api = (TqApi){
        .ctx = dl, .type = dl_type, .want = dl_want, .forces = dl_forces, .is_lvalue = dl_is_lvalue,
        .ref = dl_ref, .call = dl_call, .literal = dl_literal, .replaced = dl_replaced,
        .value_param = dl_value_param, .why = dl_why,
    };
    return &dl->api;
}

static bool has_generic_ty(const Ty *t) {
    return t && (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_SELF | TY_HAS_OPENED)) != 0;
}

static bool has_generic_subs(const Substs *s) {
    if (!s) return false;
    for (uint32_t i = 0; i < s->sig->param_count; i++)
        if (has_generic_ty(s->types[i])) return true;
    return false;
}

static bool check_closed_expr(void *ctx, const TtExpr *e) {
    bool *open = ctx;
    if (*open) return false;
    if (has_generic_ty(e->ty)) { *open = true; return false; }
    switch (e->kind) {
        case TT_E_CALL: case TT_E_CASE: case TT_E_SUBSCRIPT:
            if (has_generic_ty(e->as.call.func_type) || has_generic_subs(e->as.call.callee.subs)) *open = true;
            break;
        case TT_E_VAR: case TT_E_MEMBER: case TT_E_FUNC: case TT_E_SELECTOR:
            if (has_generic_subs(e->as.ref.subs)) *open = true;
            break;
        case TT_E_DEFAULT_ARG:
            if (has_generic_subs(e->as.default_arg.subs)) *open = true;
            break;
        case TT_E_BUILTIN:
            if (has_generic_subs(e->as.builtin.subs)) *open = true;
            break;
        case TT_E_CONVERT:
            for (uint32_t i = 0; i < e->as.convert.conf_count && !*open; i++)
                if (e->as.convert.confs[i] && has_generic_ty(e->as.convert.confs[i]->type)) *open = true;
            break;
        case TT_E_KEYPATH:
            if (e->as.keypath) {
                if (has_generic_ty(e->as.keypath->root) || has_generic_ty(e->as.keypath->value)) *open = true;
                for (uint32_t i = 0; i < e->as.keypath->part_count && !*open; i++)
                    if (has_generic_ty(e->as.keypath->parts[i].type) || has_generic_subs(e->as.keypath->parts[i].ref.subs)) *open = true;
            }
            break;
        case TT_E_AS_OPT: case TT_E_AS_FORCE: case TT_E_IS:
            if (has_generic_ty(e->as.cast.to)) *open = true;
            break;
        case TT_E_ARRAY: case TT_E_DICT:
            if (has_generic_subs(e->as.list.init.subs)) *open = true;
            break;
        case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING: case TT_E_NIL: case TT_E_REGEX:
            if (has_generic_ty(e->as.lit.raw) || has_generic_subs(e->as.lit.init.subs)) *open = true;
            break;
        default: break;
    }
    return !*open;
}

static bool check_closed_pat(void *ctx, const TtPat *p) {
    bool *open = ctx;
    if (*open) return false;
    if (has_generic_ty(p->ty)) *open = true;
    return !*open;
}

static bool check_closed_body(void *ctx, const TtBody *b) {
    bool *open = ctx;
    if (*open) return false;
    if (has_generic_ty(b->type)) { *open = true; return false; }
    for (uint32_t i = 0; i < b->capture_count; i++)
        if (has_generic_ty(b->captures[i].type)) { *open = true; return false; }
    return true;
}

static bool expr_uses_generic(const TtExpr *e) {
    bool open = false;
    const TtVisit v = {.ctx = &open, .expr = check_closed_expr, .pat = check_closed_pat, .body = check_closed_body};
    tt_walk_expr(&v, e);
    return open;
}

static TtExpr *generator_default(TbFn *f, const TbMember *m, uint32_t number, const Ty *type, SrcLoc loc) {
    const Dcl *owner = dcl_default_owner(f->cx, m->ref.decl);
    const GenSig *owner_sig = NULL;
    if (!dcl_sig(f->cx, owner, &owner_sig)) {
        tb_refuse(f, UNKNOWN, BASE, loc, "the generic signature of a default argument is not known");
        return NULL;
    }
    const Substs *subs = NULL;
    if (owner_sig) {
        if (owner == m->ref.decl) subs = m->ref.subs;
        else if (!(subs = dl_default_substs(f->cx, m->ref.decl, owner, m->ref.subs, tb_sig(f)))) {
            tb_refuse(f, UNKNOWN, BASE, loc, "the generic arguments of a default argument are not known");
            return NULL;
        }
    }
    TtExpr *e = tb_node(f, TT_E_DEFAULT_ARG, type, loc);
    e->as.default_arg.func = owner;
    e->as.default_arg.param = number;
    e->as.default_arg.subs = subs;
    return e;
}

/* A `var` of an Optional type without an initial value: the memberwise init has no text for it. */
static bool is_unset_field(const TbFn *f, const Dcl *init, const DclParam *d) {
    if (d->expr || d->def != DCL_DEF_CLIENT || init->kind != DCL_INIT || !(init->flags & DCL_F_IMPLICIT)) return false;
    const DclReach home = dcl_home(f->cx, init);
    return (home == DCL_HERE || home == DCL_SIBLING) && init->parent->kind == DCL_STRUCT;
}

/* The default is written in the library and evaluated here: checked in its own scope, built in this body. That of a generic
 * function speaks of the parameters of the function, so this file gets a copy of its generator. */
static TtExpr *nil_default(TbFn *f, const Ty *ty, SrcLoc loc) {
    if (ty_wrapped(f->cx, ty)) return tb_node(f, TT_E_NIL, ty, loc);
    if (!ty_is(ty, TY_TUPLE)) return NULL;
    TtExpr *tuple = tb_node(f, TT_E_TUPLE, ty, loc);
    TtExpr **items = ONE_NEW_N(f->cx->arena, TtExpr *, ty->as.tuple.count);
    for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
        items[i] = nil_default(f, ty->as.tuple.elems[i].type, loc);
        if (!items[i]) return NULL;
    }
    tuple->as.list.items = items;
    tuple->as.list.count = ty->as.tuple.count;
    return tuple;
}

static TtExpr *client_default(TbFn *f, const TbArgs *a, const DclParam *d, uint32_t number, const TyParam *p, SrcLoc loc) {
    const Dcl *owner = dcl_default_owner(f->cx, a->m->ref.decl);
    const GenSig *sig = NULL;
    if (is_unset_field(f, a->m->ref.decl, d)) {
        TtExpr *def = nil_default(f, p->type, loc);
        if (def) return def;
    }
    /* `x: T? = nil` was checked for a T, and here T is known. */
    if (d->expr && tb_core(d->expr)->kind == EXPR_NIL && ty_wrapped(f->cx, p->type)) return tb_node(f, TT_E_NIL, p->type, loc);
    if (!d->expr || !dcl_sig(f->cx, owner, &sig)) {
        tb_refuse(f, UNKNOWN, CLIENT_BODIES, loc, "the text of a default argument is not known");
        return NULL;
    }
    const bool wraps = p->autoclosure && p->type->kind == TY_FUNC;
    const Ty *inner = wraps ? p->type->as.func.result : p->type;
    const bool at_call = d->def == DCL_DEF_CALLER;
    if (at_call && !a->use) {
        tb_refuse(f, UNSUPPORTED, BASE, loc, "a default argument asks for its place where no call is written");
        return NULL;
    }
    /* A caller default starts at the argument list, including a lone trailing closure.
     * The callee's name remains the location for diagnostics and stepping. */
    if (at_call && a->use->kind == EXPR_CALL) loc = a->use->loc;
    if (at_call && f->call_place) loc = *f->call_place;              /* a call in what such a default stands for */
    const bool plain = is_plain_literal(d->expr);
    const bool check_closed = sig && d->def == DCL_DEF_CLIENT && !plain;
    if (check_closed) {
        if (dcl_shares_defaults(f->cx, owner)) return generator_default(f, a->m, number, p->type, loc);
        if (has_generic_ty(d->type) || has_generic_ty(p->type)) {
            tb_refuse(f, UNSUPPORTED, CLIENT_BODIES, loc,
                      "a default argument of a generic function is evaluated at the call");
            return NULL;
        }
    }
    /* `#isolation` and `#dsohandle` have fixed types independent of the declaration's file. */
    const bool is_magic_fixed = d->expr->kind == EXPR_POUND_EXPR &&
        (sv_eq_cstr(d->expr->as.pound.name, "#isolation") || sv_eq_cstr(d->expr->as.pound.name, "#dsohandle"));
    const TqApi *own = is_magic_fixed ? f->tq : NULL;
    if (!own && (plain || (at_call && !ast_is_expanded(d->expr)))) own = caller_literal_tq(f, d->expr, inner);
    if (!own && sig && d->def == DCL_DEF_CLIENT && dcl_shares_defaults(f->cx, owner)) {
        return generator_default(f, a->m, number, p->type, loc);
    }
    if (!own) own = tq_check_expr(f->cx, d->expr, inner, owner);
    if (!own) return NULL;
    if (at_call && !ast_is_expanded(d->expr)) {
        if (!wraps) return tb_convert(f, tb_magic(f, own, d->expr, p->type, loc), p->type, false);
        TbFn g;
        if (!tb_implicit_open(&g, f, p->type, tb_autoclosure_iso(f, &p->type->as.func), NULL, NULL, loc)) return NULL;
        TtExpr *val = tb_convert(&g, tb_magic(&g, own, d->expr, inner, loc), inner, false);
        return tb_implicit_close(&g, f, val);
    }
    const TqApi *tq = f->tq;
    const Dcl *self = f->self;
    const SrcLoc *place = f->call_place;
    f->tq = own;
    f->self = NULL;
    f->call_place = at_call ? &loc : NULL;
    TtExpr *e = wraps ? tb_autoclosure(f, d->expr, p->type) : tb_value_as(f, d->expr, p->type);
    f->tq = tq;
    f->self = self;
    f->call_place = place;
    if (e && check_closed && expr_uses_generic(e)) {
        tb_refuse(f, UNSUPPORTED, CLIENT_BODIES, loc,
                  "a default argument of a generic function is evaluated at the call");
        return NULL;
    }
    return e;
}

typedef struct TbDefaultUse {
    const AstExpr *expr;
    const struct TbDefaultUse *next;
} TbDefaultUse;

/* A default in a local function can read variables of the surrounding body. The checked expression names their
 * declarations, even where other names hide them at the call. Build it only for an omitted argument, with the
 * other arguments, so a closure that calls the function captures those variables too. */
static TtExpr *local_default(TbFn *f, const DclParam *d, const TyParam *p, SrcLoc loc) {
    for (const TbFn *body = f; body; body = body->outer) {
        for (const TbDefaultUse *u = body->active_default; u; u = u->next) {
            if (u->expr == d->expr) {
                tb_refuse(f, UNSUPPORTED, BASE, loc, "a recursive default argument of a local function");
                return NULL;
            }
        }
    }
    const TbDefaultUse use = {d->expr, f->active_default};
    f->active_default = &use;
    TtExpr *value = p->autoclosure ? tb_autoclosure(f, d->expr, p->type) : tb_value_as(f, d->expr, p->type);
    f->active_default = use.next;
    return value;
}

static TtExpr *default_argument(TbFn *f, const TbArgs *a, uint32_t number, const TyParam *p, SrcLoc loc, bool *local) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!a->m || !dcl_params(f->cx, a->m->ref.decl, &params, &count) || number >= count) {
        tb_refuse(f, UNKNOWN, BASE, loc, "the parameter of an argument that is left out is not known");
        return NULL;
    }
    const DclParam *d = &params[number];
    if (d->variadic) return variadic_argument(f, &(TqArg){.kind = TQ_ARG_VARIADIC}, p, loc);
    switch (d->def) {
        case DCL_DEF_GENERATOR:
            if (d->expr && d->type == p->type && a->m->ref.decl->kind == DCL_FUNC && dcl_is_in_code(a->m->ref.decl)) {
                *local = true;
                return local_default(f, d, p, loc);
            }
            return generator_default(f, a->m, number, p->type, loc);
        case DCL_DEF_CLIENT:
        case DCL_DEF_CALLER: return client_default(f, a, d, number, p, loc);
        case DCL_DEF_NONE: break;
    }
    tb_refuse(f, UNKNOWN, BASE, loc, "an argument is left out and its parameter has no default");
    return NULL;
}

/* ---- All arguments of a call ---- */

/* An argument beside one whose box is opened: a closure for `(T) -> Void` is written as one that takes `any P`. */
static TtExpr *argument_beside(TbFn *f, const TbArgs *a, const TqArg *arg, const TyParam *p) {
    TyParam outside = *p;
    outside.type = a->outside->as.func.params[p - a->func_type->as.func.params].type;
    return tb_convert(f, plain_argument(f, arg, &outside), p->type, false);
}

/* True when a value call directly invokes a C struct/union function-pointer field (`api.fn(p)`, `api.opt_fn?(p)`,
 * `optApi?.fn(p)`). Saved locals, parameters, and Swift-declared properties return false. */
static bool is_c_field_callee(const TbFn *f, const TtExpr *v) {
    while (v) {
        switch (v->kind) {
            case TT_E_LOAD: v = v->as.load.place; continue;
            case TT_E_FORCE:
            case TT_E_OPT_BIND:
            case TT_E_OPT_SCOPE: v = v->as.unary; continue;
            case TT_E_CONVERT:
                if (!v->as.convert.is_explicit &&
                    (v->as.convert.how == TT_C_IUO || v->as.convert.how == TT_C_FUNC)) {
                    v = v->as.convert.expr;
                    continue;
                }
                return false;
            case TT_E_PLACEHOLDER: {
                const TtExpr *found = NULL;
                for (const TbOpen *o = f->opens; o; o = o->up) {
                    if (o->node->kind == TT_E_LET && o->node->as.open.hole == v->as.hole) {
                        found = o->node->as.open.value;
                        break;
                    }
                }
                if (!found) return false;
                v = found;
                continue;
            }
            case TT_E_MEMBER: {
                const Dcl *d = v->as.ref.decl;
                return d && d->kind == DCL_VAR && !(d->flags & DCL_F_STATIC) &&
                       d->parent && d->parent->kind == DCL_STRUCT &&
                       dcl_foreign(f->cx, d) && dcl_foreign(f->cx, d->parent);
            }
            default: return false;
        }
    }
    return false;
}

static TtExpr *given_argument(TbFn *f, const TbArgs *a, const TqArg *arg, uint32_t number, const TyParam *params) {
    const Dcl *to = a->m ? a->m->ref.decl : NULL;
    const Ty *declared = to && (to->kind == DCL_FUNC || to->kind == DCL_INIT) ? dcl_type(f->cx, to) : NULL;
    const bool fits = ty_is(declared, TY_FUNC) && declared->as.func.param_count == a->count;
    const TbGiven outer = f->given;
    f->given = (TbGiven){.expr = arg->exprs[0], .is_argument = true, .param = fits ? declared->as.func.params[number].type : NULL, .to = to};
    const bool to_c = !a->opened && params->own != TY_OWN_INOUT &&
                      ((to && dcl_foreign(f->cx, to)) || (!a->m && a->first && is_c_field_callee(f, *a->first)));
    TtExpr *e = a->outside ? argument_beside(f, a, arg, params) :
                to_c ? c_argument(f, arg, params) : plain_argument(f, arg, params);
    f->given = outer;
    /* The same isolation inferred for a closure literal also applies to a function passed directly. */
    if (e && e->kind == TT_E_CONVERT && e->as.convert.how == TT_C_FUNC && !e->as.convert.is_explicit &&
        tc_is_for_main_queue(a->use)) {
        const Dcl *actor = dcl_known(f->cx, DCL_K_MAIN_ACTOR);
        if (actor) e->as.convert.argument_actor = ty_nominal(f->cx, actor, NULL, 0);
    }
    if (e && e->kind == TT_E_CONVERT && !e->as.convert.is_explicit && arg->context_actor) {
        const Ty *source = e->as.convert.expr->ty;
        e->as.convert.preserves_actor = ty_is(source, TY_FUNC) && source->as.func.global_actor == arg->context_actor;
    }
    return e;
}

/* An init keeps what it is given, a function if its parameter says so. */
static bool keeps(const TbArgs *a, const TyParam *p) {
    return p->own == TY_OWN_CONSUMING || (p->own == TY_OWN_DEFAULT && a->m && a->m->ref.decl->kind == DCL_INIT);
}

static bool one_argument(TbFn *f, const TbArgs *a, uint32_t number, const TyParam *params, SrcLoc loc, TtArg *out) {
    const TqArg *arg = &a->args[number];
    bool has_expr = arg->count && arg->exprs;
    out->kind = TT_ARG_VALUE;
    if (number == a->given) {
        out->expr = tb_fit(f, NULL, a->value, params->type);
        return out->expr != NULL;
    }
    if (a->opened && a->opened[number]) {
        TtExpr *x = a->opened[number];
        out->expr = x->lvalue ? pass_inout(f, x, params->type, x->loc, false) : tb_convert(f, x, params->type, false);
        return out->expr != NULL;
    }
    switch (arg->kind) {
        case TQ_ARG_VALUE:
            if (!has_expr) return tb_refuse(f, BUG, BASE, loc, "an argument has no expression");
            out->expr = given_argument(f, a, arg, number, params);
            if (keeps(a, params) && tb_core(arg->exprs[0]) == arg->exprs[0]) out->expr = tb_hand_on(f, out->expr);
            break;
        case TQ_ARG_DEFAULT:
            out->expr = default_argument(f, a, number, params, loc, &out->local_default);
            if (out->expr && params->variadic) out->kind = TT_ARG_VARIADIC;
            break;
        case TQ_ARG_VARIADIC:
            out->kind = TT_ARG_VARIADIC;
            out->expr = variadic_argument(f, arg, params, has_expr ? arg->exprs[0]->loc : loc);
            break;
        case TQ_ARG_PACK: return pack_argument(f, arg, params, out);
        case TQ_ARG_TUPLE_SPLAT:
            return tb_refuse(f, UNSUPPORTED, TUPLES, loc, "one tuple is passed for several parameters");
    }
    return out->expr != NULL;
}

/* The written order, then what is not written. NULL after a refusal. */
static uint32_t *evaluation_order(TbFn *f, const TbArgs *a, SrcLoc loc) {
    uint32_t *order = ONE_NEW_N(f->cx->arena, uint32_t, a->count), n = 0;
    bool *seen = ONE_NEW_N(f->cx->arena, bool, a->count);
    for (uint32_t i = 0; i < a->order_count; i++) {
        uint32_t p = a->order[i];
        if (p >= a->count || seen[p]) {
            tb_refuse(f, BUG, BASE, loc, "the order of the arguments names one twice or one that does not exist");
            return NULL;
        }
        seen[p] = true;
        order[n++] = p;
    }
    for (uint32_t p = 0; p < a->count; p++)
        if (!seen[p]) order[n++] = p;
    return order;
}

/* The first parameter of each argument: a pack fills one per item. False: arguments and parameters do not match. */
static bool first_params(const TbArgs *a, uint32_t *first) {
    uint32_t next = 0, count = a->func_type->as.func.param_count;
    for (uint32_t i = 0; i < a->count; i++) {
        first[i] = next;
        uint32_t takes = a->args[i].kind == TQ_ARG_PACK ? a->args[i].count : 1;
        if (takes > count - next) return false;
        next += takes;
    }
    return next == count;
}

/* Substitution spreads a pack in the function type, so only the declaration tells that these arguments are one pack. */
static bool packs_named(TbFn *f, const TbArgs *a, SrcLoc loc) {
    const Ty *t = a->m ? dcl_type(f->cx, a->m->ref.decl) : NULL;
    if (!ty_known(t) || t->kind != TY_FUNC || !(t->flags & TY_HAS_PACK)) return true;
    for (uint32_t i = 0; i < t->as.func.param_count; i++) {
        if (t->as.func.params[i].type->kind != TY_PACK_EXPANSION) continue;
        if (i < a->count && a->args[i].kind == TQ_ARG_PACK) continue;
        return tb_refuse(f, UNKNOWN, PACKS, loc, "it is not known which arguments a parameter pack takes");
    }
    return true;
}

bool tb_args(TbFn *f, const TbArgs *a, SrcLoc loc, TtArg **out, uint32_t **order) {
    *out = NULL;
    *order = NULL;
    if (!packs_named(f, a, loc)) return false;
    uint32_t *first = ONE_NEW_N(f->cx->arena, uint32_t, a->count + 1);
    if (!first_params(a, first)) {
        return tb_refuse(f, BUG, BASE, loc, "a call has another number of arguments than parameters");
    }
    if (!a->count) return true;
    *order = evaluation_order(f, a, loc);
    if (!*order) return false;
    *out = ONE_NEW_N(f->cx->arena, TtArg, a->count);
    bool ok = true;
    for (uint32_t i = 0; i < a->count; i++) {
        uint32_t n = (*order)[i];
        TbOpen *mark = f->opens;
        ok = one_argument(f, a, n, a->func_type->as.func.params + first[n], loc, &(*out)[n]) && ok;
        /* The boxes of arguments are opened around the whole call, before anything else of it is evaluated. */
        ok = ok && (f->opens == mark || a->args[n].opened || tb_keep_order(f, mark, a->first, *out, *order, i));
    }
    return ok;
}

/* ---- Calls ---- */

/* One call while it is put together. */
typedef struct Use {
    const TqCall *q;
    const AstExpr *e;               /* the whole expression, NULL for the `~=` of a pattern */
    const AstExpr *written;         /* the base in the source, or the function value */
    uint32_t given;
    TtExpr *value;
    SrcLoc loc;                     /* where to diagnose the call */
    SrcLoc place;                   /* where the program is while it runs: at the name of what is called */
    TtExpr **opened;                /* see TbArgs */
    const Ty *outside;              /* with opened base or args: func_type as checker sees it */
    bool wants_constant;            /* TtRef.wants_constant */
} Use;

/* A call stands where the name of its function does, for messages as for the debugger. */
SrcLoc tb_name_loc(const AstExpr *e) {
    for (;;) {
        e = tb_core(e);
        switch (e->kind) {
            case EXPR_CALL: e = e->as.call.callee; continue;
            case EXPR_SPECIALIZE: e = e->as.specialize.base; continue;
            case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: e = e->as.unary.inner; continue;
            case EXPR_MEMBER: return e->as.member.member.loc.line ? e->as.member.member.loc : e->loc;
            default: return e->loc;
        }
    }
}

static bool good_func_type(TbFn *f, const Ty *t, SrcLoc loc) {
    return (ty_known(t) && t->kind == TY_FUNC)
        || tb_refuse(f, UNKNOWN, BASE, loc, "the type of a called function is not known");
}

/* Everything of a CALL, CASE or SUBSCRIPT but its callee. */
static bool fill_call(TbFn *f, const Use *u, const TbMember *m, TtExpr *call) {
    TtArg *args;
    uint32_t *order;
    TbArgs a = {u->q->args, u->q->arg_count, u->q->order, u->q->order_count, call->as.call.func_type, m, u->e, u->given,
                u->value, m ? &call->as.call.callee.base : &call->as.call.value, u->opened,
                m && u->outside ? u->outside : m && u->opened ? tb_own_type(f, m, u->q->func_type) : NULL};
    if (!tb_args(f, &a, u->loc, &args, &order)) return false;
    call->as.call.args = args;
    call->as.call.arg_count = a.count;
    call->as.call.order = order;
    tb_check_aliases(f, &call->as.call);
    return true;
}

static void fill_effects(const Use *u, TtExpr *call) {
    const TyFunc *func = &call->as.call.func_type->as.func;
    call->as.call.can_throw = u->q->can_throw && func->thrown;
    call->as.call.is_async = func->async;
}

/* self.init and super.init fill the object that is there. */
static const Ty *result_of(TbFn *f, const TbMember *m, const Ty *func) {
    const Dcl *d = m->ref.decl;
    if (d->kind != DCL_INIT || m->ref.allocating) return func->as.func.result;
    return d->flags & DCL_F_FAILABLE ? ty_optional(f->cx, ty_void(f->cx)) : ty_void(f->cx);
}

static TtExpr *value_call(TbFn *f, const Use *u, TtExpr *value) {
    if (!good_func_type(f, u->q->func_type, u->loc)) return NULL;
    value = tb_convert(f, value, u->q->func_type, false);
    if (!value) return NULL;
    TtExpr *call = tb_node(f, TT_E_CALL, u->q->func_type->as.func.result, u->place);
    call->as.call.callee.dispatch = TT_VALUE;
    call->as.call.value = value;
    call->as.call.func_type = u->q->func_type;
    if (!fill_call(f, u, NULL, call)) return NULL;
    fill_effects(u, call);
    return tb_hop_call(f, u->e, call);
}

static TtExpr *callee_value(TbFn *f, const AstExpr *callee) {
    TtExpr *v = tb_read(f, tb_core(callee), tb_link(f, callee));
    return v && ty_wrapped(f->cx, v->ty) ? tb_forced(f, callee, v) : v;
}

/* A pack before it takes as many parameters as it has arguments. */
static bool is_inout_param(const TqCall *q, uint32_t number) {
    uint32_t at = 0;
    for (uint32_t i = 0; i < number; i++) at += q->args[i].kind == TQ_ARG_PACK ? q->args[i].count : 1;
    return at < q->func_type->as.func.param_count && q->func_type->as.func.params[at].own == TY_OWN_INOUT;
}

/* The box of argument `number`, opened with the hole `hole`. */
static TtExpr *open_argument(TbFn *f, const TqCall *q, uint32_t number, uint32_t hole) {
    const TqArg *a = &q->args[number];
    const AstExpr *x = a->exprs[0];
    const bool is_inout = x->kind == EXPR_INOUT || is_inout_param(q, number);
    const Ty *type = f->tq->type(f->tq->ctx, x), *box = a->opened->as.opened.exist;
    if (ty_known(type) && type->kind == TY_EXIST_META) box = ty_metatype(f->cx, box);
    if (is_inout) f->write_depth++;
    TtExpr *value = is_inout ? place_of(f, x->kind == EXPR_INOUT ? x->as.unary.inner : x, box) : tb_value_as(f, x, box);
    if (is_inout) f->write_depth--;
    if (value && is_inout && !value->lvalue) {
        tb_refuse(f, UNKNOWN, ACCESSORS, x->loc, "an argument is passed inout and is no place");
        return NULL;
    }
    return value ? tb_open_box(f, value, hole) : NULL;
}

/* What is in the box of an `any (~Copyable).Type` may be a type that cannot be copied, and a parameter that does not say
 * `~Copyable` takes none of those. */
static bool fits_param(TbFn *f, const Use *u, const Dcl *callee, const GenSig *sig, uint32_t k, const Ty *box) {
    const GenParam *p = &sig->params[k];
    const uint32_t loose = ty_is(box, TY_EXIST) ? box->as.exist.inverses : 0;
    const bool copy = (loose & TY_NOT_COPYABLE) && !p->not_copyable, escape = (loose & TY_NOT_ESCAPABLE) && !p->not_escapable;
    if (!copy && !escape) return true;
    uint32_t depth = 0;
    while (k >= sig->depth_counts[depth]) k -= sig->depth_counts[depth++];
    const StrView name = dcl_generic_name(f->cx, callee, depth, k);
    return tb_refuse(f, SOURCE, EXISTENTIALS, u->place, "%s '%s' requires that '%.*s' conform to '%s'",
                     ty_say_code(callee), ty_say_name(f->cx, callee), (int)name.len, name.ptr, copy ? "Copyable" : "Escapable");
}

/* Boxes are opened before the base and all other arguments are evaluated. Their types get numbers of this body. */
static bool open_arguments(TbFn *f, Use *u, TqRef *r, const Ty **func) {
    const Substs *subs = r->subs;
    const Ty **types = NULL;
    for (uint32_t i = 0; i < u->q->arg_count; i++) {
        const Ty *o = u->q->args[i].opened;
        if (!o) continue;
        if (!u->e) return tb_refuse(f, UNKNOWN, EXISTENTIALS, u->loc, "a box is opened for something that is no call");
        if (!types) {
            types = ONE_NEW_N(f->cx->arena, const Ty *, subs->sig->param_count);
            memcpy(types, subs->types, subs->sig->param_count * sizeof(*types));
            u->opened = ONE_NEW_N(f->cx->arena, TtExpr *, u->q->arg_count);
        }
        const uint32_t hole = tt_new_hole(f->cx);
        const Ty *own = ty_opened(f->cx, hole, o->as.opened.exist);
        for (uint32_t k = 0; k < subs->sig->param_count; k++) {
            types[k] = ty_replace_opened_in(f->cx, types[k], o->as.opened.id, own, tb_sig(f));
            if (types[k] == own && !fits_param(f, u, r->decl, subs->sig, k, o->as.opened.exist)) return false;
        }
        if (!(u->opened[i] = open_argument(f, u->q, i, hole))) return false;
    }
    if (!types) return true;
    r->subs = ty_substs(f->cx, subs->sig, types, tb_sig(f));
    *func = r->subs ? ty_subst(f->cx, dcl_type(f->cx, r->decl), r->subs, tb_sig(f)) : NULL;
    return ty_known(*func)
        || tb_refuse(f, UNKNOWN, EXISTENTIALS, u->loc, "the type of a call that opens a box could not be made");
}

/* When an existential base is opened, the checker closes covariant opened-type
 * occurrences inside closure parameters; recover the callee's opened parameter
 * types so the call matches the requirement while arguments still match the checker. */
static const Ty *reopen_base_params(TbFn *f, Use *u, const TbMember *m, const Ty *func) {
    if (u->opened || !m->opened || !m->ref.subs || !ty_is(func, TY_FUNC)) return func;
    const Ty *raw = ty_subst(f->cx, dcl_type(f->cx, m->ref.decl), m->ref.subs, tb_sig(f));
    if (!ty_is(raw, TY_FUNC) || raw->as.func.param_count != func->as.func.param_count) return func;
    bool differs = false;
    for (uint32_t i = 0; i < raw->as.func.param_count && !differs; i++)
        differs = (raw->as.func.params[i].type->flags & TY_HAS_OPENED) &&
                  raw->as.func.params[i].type != func->as.func.params[i].type;
    if (!differs) return func;
    u->outside = func;
    TyFunc opened = func->as.func;
    TyParam *ps = ONE_NEW_N(f->cx->arena, TyParam, opened.param_count);
    for (uint32_t i = 0; i < opened.param_count; i++) {
        ps[i] = opened.params[i];
        if (raw->as.func.params[i].type->flags & TY_HAS_OPENED)
            ps[i].type = raw->as.func.params[i].type;
    }
    opened.params = ps;
    return ty_func(f->cx, &opened);
}

static TtExpr *func_call(TbFn *f, Use *u) {
    TqRef r = u->q->callee;
    const Ty *func = u->q->func_type;
    if (!open_arguments(f, u, &r, &func)) return NULL;
    if (r.decl->kind == DCL_FUNC && !tb_is_member(r.decl)) r.decl = tb_local(f, r.decl, u->loc);
    TbMember m;
    if (!r.decl || !tb_member(f, &r, TB_USE_FUNC, u->e, u->written, u->place, &m)) return NULL;
    func = reopen_base_params(f, u, &m, tb_own_type(f, &m, func));
    if (!good_func_type(f, func, u->loc)) return NULL;
    bool is_case = r.decl->kind == DCL_CASE;
    TtExpr *call = tb_node(f, is_case ? TT_E_CASE : TT_E_CALL, result_of(f, &m, func), u->place);
    call->as.call.callee = m.ref;
    call->as.call.callee.wants_constant = u->wants_constant;
    call->as.call.func_type = func;
    if (!fill_call(f, u, &m, call)) return NULL;
    if (r.decl->flags & DCL_F_CONSUMING) call->as.call.callee.base = tb_hand_on(f, call->as.call.callee.base);
    if (is_case) {
        tb_drop_type_base(&call->as.call.callee);
        return call;
    }
    fill_effects(u, call);
    return tb_hop_call(f, u->e, call);
}

/* ---- Functions that are not called ---- */

static const AstExpr *only_value(const TqCall *q, uint32_t i) {
    bool has = i < q->arg_count && q->args[i].kind == TQ_ARG_VALUE && q->args[i].count == 1;
    return has ? q->args[i].exprs[0] : NULL;
}

static TtExpr *type_of(TbFn *f, const Use *u) {
    const AstExpr *x = only_value(u->q, 0);
    const Ty *ty = u->e ? f->tq->type(f->tq->ctx, u->e) : NULL;
    if (!x || !ty_known(ty)) {
        tb_refuse(f, UNKNOWN, CASTS, u->loc, "the type that type(of:) gives is not known");
        return NULL;
    }
    TtExpr *value = tb_value_any(f, x);
    if (!value) return NULL;
    /* The operand alone decides the result; what the place wants, like Any.Type, is a conversion. Self stays Self. */
    const bool is_self = ty_is(ty, TY_METATYPE) && ty_is(ty->as.inner, TY_SELF) && ty->as.inner->as.inner == value->ty;
    TtExpr *e = tb_node(f, TT_E_TYPE_OF, is_self ? ty : ty_metatype(f->cx, value->ty), u->loc);
    e->as.unary = value;
    return e->ty == ty ? e : tb_convert(f, e, ty, false);
}

/* withoutActuallyEscaping(closure, do: body): `body` is called with a closure that may escape. */
static TtExpr *make_escapable(TbFn *f, const Use *u) {
    const AstExpr *closure = only_value(u->q, 0), *body = only_value(u->q, 1);
    const Ty *func = u->q->func_type;
    bool known = closure && body && ty_known(func) && func->kind == TY_FUNC && func->as.func.param_count == 2;
    const Ty *held = known ? func->as.func.params[0].type : NULL, *taker = known ? func->as.func.params[1].type : NULL;
    if (!known || held->kind != TY_FUNC || taker->kind != TY_FUNC || taker->as.func.param_count != 1) {
        tb_refuse(f, UNKNOWN, CLOSURES, u->loc, "the types of withoutActuallyEscaping are not known");
        return NULL;
    }
    TtExpr *e = tb_node(f, TT_E_MAKE_ESCAPABLE, func->as.func.result, u->loc);
    e->as.open.value = tb_value_as(f, closure, held);
    e->as.open.hole = tt_new_hole(f->cx);
    /* The intrinsic is reasync. Its declaration has a synchronous body parameter,
     * but the body is called directly and may suspend for this invocation. */
    TtExpr *value = tb_expr(f, body);
    if (!e->as.open.value || !value) return NULL;
    if (body->kind == EXPR_CLOSURE && value->kind == TT_E_CLOSURE &&
        !value->ty->as.func.async && tc_closure_waits(body)) {
        TyFunc actual = value->ty->as.func;
        actual.async = true;
        value->ty = value->as.closure->type = ty_func(f->cx, &actual);
    }
    if (ty_is(value->ty, TY_FUNC) && value->ty->as.func.async && !taker->as.func.async) {
        TyFunc invocation = taker->as.func;
        invocation.async = true;
        taker = ty_func(f->cx, &invocation);
        value = tb_convert(f, tb_read(f, body, value), taker, false);
    } else {
        value = tb_fit(f, body, value, taker);
    }
    TtExpr *call = tb_node(f, TT_E_CALL, taker->as.func.result, u->loc);
    call->as.call.callee.dispatch = TT_VALUE;
    call->as.call.func_type = taker;
    call->as.call.value = value;
    if (!call->as.call.value) return NULL;
    TyFunc escaping = held->as.func;
    escaping.escaping = true;
    TtArg *arg = ONE_NEW(f->cx->arena, TtArg);
    TtExpr *hole = tb_hole(f, e->as.open.hole, ty_func(f->cx, &escaping), u->loc);
    arg->expr = tb_convert(f, hole, taker->as.func.params[0].type, false);
    if (!arg->expr) return NULL;
    call->as.call.args = arg;
    call->as.call.arg_count = 1;
    call->as.call.order = ONE_NEW(f->cx->arena, uint32_t);
    fill_effects(u, call);
    e->as.open.body = call;
    return e;
}

typedef enum Special { SP_NONE = 0, SP_CONSTANT, SP_TYPE_OF, SP_ESCAPABLE, SP_REFUSED } Special;

/* The bodies of these library functions only trap, or need a text that is constant when they are compiled: the compiler
 * has to know them. The copy of the second kind that the library exports crashes. */
static Special special(TbFn *f, const Dcl *d, SrcLoc loc) {
    const StrView *texts = NULL;
    uint32_t count = 0;
    if (d->kind != DCL_FUNC || d->file != UINT32_MAX) return SP_NONE;
    if (!dcl_semantics(f->cx, d, &texts, &count)) {
        tb_refuse(f, UNKNOWN, BASE, loc, "it is not known whether a library function has a meaning of its own");
        return SP_REFUSED;
    }
    for (uint32_t i = 0; i < count; i++) {
        /* Measured: a log function traps unless the compiler has made a constant of the format of its message. */
        if (sv_starts_with_cstr(texts[i], "oslog.")) return SP_CONSTANT;
        if (!sv_starts_with_cstr(texts[i], "typechecker.")) continue;
        if (sv_eq_cstr(texts[i], "typechecker.type(of:)")) return SP_TYPE_OF;
        if (sv_eq_cstr(texts[i], "typechecker.withoutActuallyEscaping(_:do:)")) return SP_ESCAPABLE;
        tb_refuse(f, UNSUPPORTED, EXISTENTIALS, loc,
                  "a library function is called that only the compiler can carry out");
        return SP_REFUSED;
    }
    return tt_may_need_constant(f->cx, d) ? SP_CONSTANT : SP_NONE;
}

static TtExpr *declared_call(TbFn *f, Use *u, const AstExpr *callee) {
    const TqRef *r = &u->q->callee;
    if (!r->decl) {
        tb_refuse(f, UNKNOWN, BASE, u->loc, "it is not known which function is called");
        return NULL;
    }
    if (r->unbound_method) return value_call(f, u, tb_ref(f, r, callee, NULL, u->loc));
    switch (special(f, r->decl, u->loc)) {
        case SP_TYPE_OF: return type_of(f, u);
        case SP_ESCAPABLE: return make_escapable(f, u);
        case SP_REFUSED: return NULL;
        case SP_CONSTANT: u->wants_constant = true; break;
        case SP_NONE: break;
    }
    return func_call(f, u);
}

/* ---- From the source ---- */

/* The callee without what only narrows it down: parentheses, `<T>`, the labels of a full name. */
static const AstExpr *bare_callee(const AstExpr *e) {
    for (;;) {
        const AstExpr *in = tb_core(e);
        if (in->kind == EXPR_SPECIALIZE) in = in->as.specialize.base;
        else if (in->kind == EXPR_CALL && in->as.call.arg_count && !in->as.call.args[0].value) in = in->as.call.callee;
        if (in == e) return e;
        e = in;
    }
}

/* The isolated body of a distributed entry has a distinct symbol but is called
 * with the spelling of the entry in source. Keep the receiver as the base. */
static bool names_method(const Dcl *d, StrView name) {
    if (sv_eq(name, d->name)) return true;
    if (d->kind != DCL_FUNC || !d->ast || !d->parent || !d->parent->ast ||
        (d->parent->kind != DCL_ACTOR && d->parent->kind != DCL_EXTENSION)) return false;
    const AstDecl *owner = d->parent->ast;
    for (uint32_t i = 0; i < owner->as.type_decl.member_count; i++) {
        const AstDecl *m = owner->as.type_decl.members[i];
        if (m->kind == DECL_FUNC && m->as.func_decl.distributed_body == d->ast &&
            sv_eq(m->as.func_decl.name.name, name)) return true;
    }
    return false;
}

/* What stands in front of the called member: `b` in `b.f(x)`; all of `b.f` where that is a value with callAsFunction,
 * or names a type whose init is called. */
static const AstExpr *base_of_callee(TbFn *f, const AstExpr *callee, const TqRef *r) {
    const AstExpr *c = bare_callee(callee);
    if (c->kind == EXPR_MEMBER && r->decl && names_method(r->decl, c->as.member.member.name)) return c->as.member.base;
    return r->base == TQ_BASE_EXPR || (r->base == TQ_BASE_TYPE && tb_is_type_expr(f, callee)) ? callee : NULL;
}

/* `x.f?(1)`: a method that may be missing. The callee is an Optional function and not a base. */
static bool is_optional_method(const AstExpr *callee, const TqRef *r) {
    const AstExpr *c = bare_callee(callee);
    if (c->kind != EXPR_OPTIONAL_CHAIN || !r->decl) return false;
    c = bare_callee(c->as.unary.inner);
    return c->kind == EXPR_MEMBER && names_method(r->decl, c->as.member.member.name);
}

/* `Int8(5)`: a literal of that type, or a value that is converted. */
static TtExpr *cast_call(TbFn *f, const Use *u) {
    const Ty *target = f->tq->type(f->tq->ctx, u->e);
    if (target && target->kind == TY_TUPLE && u->q->arg_count == target->as.tuple.count) {
        const uint32_t count = target->as.tuple.count;
        TtExpr *e = tb_node(f, TT_E_TUPLE, target, u->loc);
        TtExpr **items = count ? ONE_NEW_N(f->cx->arena, TtExpr *, count) : NULL;
        e->as.list.items = items;
        e->as.list.count = count;
        for (uint32_t i = 0; i < count; i++) {
            const AstExpr *arg = only_value(u->q, i);
            if (!arg || !(items[i] = tb_value_as(f, arg, target->as.tuple.elems[i].type))) return NULL;
        }
        return e;
    }
    const AstExpr *x = only_value(u->q, 0);
    if (x) return tb_convert(f, tb_value(f, x), target, true);
    tb_refuse(f, UNKNOWN, CASTS, u->loc, "a conversion that is written as a call has no single argument");
    return NULL;
}

static TtExpr *written_call(TbFn *f, Use *u, const AstExpr *callee) {
    switch (u->q->kind) {
        case TQ_CALL_FUNC:
            if (callee && is_optional_method(callee, &u->q->callee)) {
                tb_refuse(f, UNSUPPORTED, OBJC_CALLS, u->loc, "a method that may be missing is called");
                return NULL;
            }
            u->written = callee ? base_of_callee(f, callee, &u->q->callee) : NULL;
            return declared_call(f, u, callee);
        case TQ_CALL_VALUE: return value_call(f, u, callee_value(f, callee));
        case TQ_CALL_CAST: return cast_call(f, u);
        case TQ_CALL_BUILTIN: return tb_builtin(f, u->e, u->q);
        case TQ_CALL_MACRO: break;
    }
    tb_refuse(f, UNSUPPORTED, MACROS, u->loc, "a macro is not expanded");
    return NULL;
}

static TtExpr *subscript(TbFn *f, Use *u) {
    TbMember m;
    if (!u->q->callee.decl || u->q->callee.decl->kind != DCL_SUBSCRIPT) {
        tb_refuse(f, UNKNOWN, ACCESSORS, u->loc, "it is not known which subscript is meant");
        return NULL;
    }
    if (u->q->callee.dynamic) return tb_dynamic(f, &u->q->callee, u->written, u->loc);
    TqRef r = u->q->callee;
    const Ty *func = u->q->func_type;
    if (!open_arguments(f, u, &r, &func) || !tb_member(f, &r, TB_USE_STORAGE, u->e, u->written, u->loc, &m)) return NULL;
    func = reopen_base_params(f, u, &m, tb_own_type(f, &m, func));
    if (!good_func_type(f, func, u->loc)) return NULL;
    TtExpr *e = tb_node(f, TT_E_SUBSCRIPT, func->as.func.result, u->place);
    e->as.call.callee = m.ref;
    e->as.call.func_type = func;
    e->lvalue = m.lvalue;
    return fill_call(f, u, &m, e) ? e : NULL;
}

/* `x.name` is `x[dynamicMember: "name"]` or `x[dynamicMember: \.name]`. */
TtExpr *tb_dynamic(TbFn *f, const TqRef *r, const AstExpr *written, SrcLoc loc) {
    Use u = {.q = f->tq->call(f->tq->ctx, r->dynamic), .e = r->dynamic, .written = written, .given = UINT32_MAX, .loc = loc, .place = loc};
    if (u.q && !u.q->callee.dynamic) return subscript(f, &u);
    tb_refuse(f, UNKNOWN, DYNAMIC, loc, "the subscript that finds a dynamic member is not known");
    return NULL;
}

TtExpr *tb_call(TbFn *f, const AstExpr *e) {
    bool is_keypath = false;
    if (e->kind == EXPR_SUBSCRIPT) {
        TtExpr *applied = tb_apply_keypath(f, e, &is_keypath);
        if (is_keypath) return applied;
    }
    Use u = {.q = f->tq->call(f->tq->ctx, e), .e = e, .given = UINT32_MAX, .loc = tb_name_loc(e), .place = tt_place(e)};
    if (!u.q) {
        const char *why = f->tq->why ? f->tq->why(f->tq->ctx) : NULL;
        tb_refuse(f, UNKNOWN, BASE, e->loc, "it is not known which function a call means%s%s", why ? ": " : "",
                  why ? why : "");
        return NULL;
    }
    if (e->kind == EXPR_SUBSCRIPT) {
        u.written = e->as.call.callee;
        return subscript(f, &u);
    }
    return written_call(f, &u, e->kind == EXPR_CALL ? e->as.call.callee : NULL);
}

TtExpr *tb_call_with(TbFn *f, const TqCall *call, uint32_t given, TtExpr *value, SrcLoc loc) {
    if (!call || !value) {
        if (value) tb_refuse(f, UNKNOWN, PATTERNS, loc, "it is not known which function compares a pattern");
        return NULL;
    }
    Use u = {.q = call, .given = given, .value = value, .loc = loc, .place = loc};
    TbOpen *mark = f->opens;
    TtExpr *e = call->kind == TQ_CALL_FUNC ? declared_call(f, &u, NULL) : NULL;
    if (e && f->opens == mark) return e;
    if (e || call->kind != TQ_CALL_FUNC) {
        tb_refuse(f, UNSUPPORTED, PATTERNS, loc, "a pattern is compared in an unusual way");
    }
    f->opens = mark;
    return NULL;
}
