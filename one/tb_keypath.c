/*
 * tb_keypath.c: key paths and what is written with them, and Builtin calls.
 *
 * Measured with the stock compiler: a property is a stored part if this file may touch its memory, so not where it
 * has observers, can be overridden, or is weak or unowned. `\.a` as a function: tb_implicit.c.
 */
#include "tb.h"

/* ---- Parts ---- */

static bool part_type(TbFn *f, const Ty *t, SrcLoc loc) {
    return ty_known(t) || tb_refuse(f, UNKNOWN, KEYPATHS, loc, "the type of a part of a key path is not known");
}

/* The declaration of a part, without a base. */
static bool part_ref(TbFn *f, const TqRef *r, SrcLoc loc, TtKeyPathPart *out) {
    DclStorage s = {0};
    if (!r || !r->decl || (r->decl->kind != DCL_VAR && r->decl->kind != DCL_SUBSCRIPT) || r->dynamic) {
        return tb_refuse(f, UNSUPPORTED, KEYPATHS, loc, "a part of a key path is no plain property or subscript");
    }
    if (!dcl_storage(f->cx, r->decl, &s)) {
        return tb_refuse(f, UNKNOWN, KEYPATHS, loc, "it is not known how a property is stored");
    }
    out->ref = (TtRef){.decl = r->decl, .subs = r->subs, .dispatch = tb_dispatch(f, r, false)};
    /* A static one has no place in its type, so it is read by its getter: `\S.Type.a`. */
    bool in_object = !s.is_ref && !(r->decl->flags & DCL_F_STATIC);
    out->ref.direct_storage = in_object && tb_is_direct(f, r->decl, &s, out->ref.dispatch, false);
    out->kind = out->ref.direct_storage ? TT_KP_STORED : TT_KP_COMPUTED;
    if (out->ref.dispatch != TT_WITNESS) return true;
    out->ref.conf = tb_self_conf(r->subs, r->decl->parent);
    return out->ref.conf || tb_refuse(f, UNKNOWN, KEYPATHS, loc, "the conformance behind a requirement is not known");
}

/* `hashable` NULL: they are looked up here. */
static bool part_confs(TbFn *f, const Ty *func, const Conf *const *hashable, SrcLoc loc, TtKeyPathPart *out) {
    const Dcl *hash = dcl_known(f->cx, DCL_K_HASHABLE), *equal = dcl_known(f->cx, DCL_K_EQUATABLE);
    const Conf **h = ONE_NEW_N(f->cx->arena, const Conf *, out->arg_count);
    const Conf **e = ONE_NEW_N(f->cx->arena, const Conf *, out->arg_count);
    for (uint32_t i = 0; i < out->arg_count; i++) {
        h[i] = hashable ? hashable[i] : NULL;
        if (!hashable && hash) (void)ty_conforms(f->cx, func->as.func.params[i].type, hash, tb_sig(f), &h[i]);
        e[i] = h[i] && equal ? ty_base_conf(f->cx, h[i], equal) : NULL;
        if (!e[i]) return tb_refuse(f, UNKNOWN, KEYPATHS, loc, "an argument in a key path is not known to be Hashable");
    }
    out->hashable = h;
    out->equatable = e;
    return true;
}

static bool part_args(TbFn *f, const TqArg *args, uint32_t count, const Conf *const *hashable, SrcLoc loc,
                      TtKeyPathPart *out) {
    const Ty *func = dcl_type(f->cx, out->ref.decl);
    if (ty_known(func)) func = ty_subst(f->cx, func, out->ref.subs, tb_sig(f));
    if (!ty_known(func) || func->kind != TY_FUNC || func->as.func.param_count != count) {
        return tb_refuse(f, UNKNOWN, KEYPATHS, loc, "a subscript in a key path has other parameters than arguments");
    }
    TbMember m = {.ref = out->ref};
    TbArgs a = {.args = args, .count = count, .func_type = func, .m = &m, .given = UINT32_MAX};
    TtArg *made;
    uint32_t *order;
    if (!tb_args(f, &a, loc, &made, &order)) return false;
    out->args = made;
    out->arg_count = count;
    return part_confs(f, func, hashable, loc, out);
}

static bool part(TbFn *f, const TqKeyPathPart *p, SrcLoc loc, TtKeyPathPart *out) {
    out->type = p->type;
    if (!part_type(f, p->type, loc)) return false;
    switch (p->kind) {
        case TQ_KP_MEMBER: return part_ref(f, &p->ref, loc, out);
        case TQ_KP_SUBSCRIPT:
            return part_ref(f, &p->ref, loc, out) && part_args(f, p->args, p->arg_count, p->hashable, loc, out);
        case TQ_KP_CHAIN: out->kind = TT_KP_CHAIN; return true;
        case TQ_KP_FORCE: out->kind = TT_KP_FORCE; return true;
        case TQ_KP_WRAP: out->kind = TT_KP_WRAP; return true;
        case TQ_KP_TUPLE:
            out->kind = TT_KP_TUPLE;
            out->index = p->index;
            return true;
        case TQ_KP_SELF: break;
    }
    return tb_refuse(f, BUG, KEYPATHS, loc, "a part of a key path has no kind");
}

/* ---- Literals ---- */

static const Ty *plain_keypath(TbFn *f, const Ty *root, const Ty *value) {
    const Dcl *d = dcl_known(f->cx, DCL_K_KEY_PATH);
    const Ty *args[2] = {root, value};
    return d ? ty_nominal(f->cx, d, args, 2) : NULL;
}

static TtExpr *keypath_node(TbFn *f, const Ty *type, const Ty *root, const Ty *value, const TtKeyPathPart *parts,
                            uint32_t count, SrcLoc loc) {
    TtKeyPath *k = ONE_NEW(f->cx->arena, TtKeyPath);
    *k = (TtKeyPath){.root = root, .value = value, .parts = parts, .part_count = count};
    TtExpr *e = tb_node(f, TT_E_KEYPATH, type, loc);
    e->as.keypath = k;
    return e;
}

static TtExpr *literal(TbFn *f, const TqKeyPath *k, const Ty *type, SrcLoc loc) {
    TtKeyPathPart *parts = ONE_NEW_N(f->cx->arena, TtKeyPathPart, k->part_count + 1u);
    uint32_t count = 0;
    for (uint32_t i = 0; i < k->part_count; i++) {
        if (k->parts[i].kind == TQ_KP_SELF) continue;
        if (!part(f, &k->parts[i], loc, &parts[count++])) return NULL;
    }
    return keypath_node(f, type, k->root, k->value, parts, count, loc);
}

/* ---- A key path as a function ---- */

static TtExpr *apply(TbFn *f, TtExpr *base, TtExpr *path, const Ty *type, SrcLoc loc) {
    TtExpr *e = tb_node(f, TT_E_APPLY_KEYPATH, type, loc);
    e->as.binary.lhs = base;
    e->as.binary.rhs = path;
    return e;
}

/* Key path as a function in a place expecting inout, variadic, or isolated parameter conventions: match the parameter's
 * passing mode and type directly on the implicit closure so regular function conversion only adjusts effects and subtyping. */
static const Ty *keypath_func_type(TbFn *f, const AstExpr *e, const Ty *func) {
    const Ty *want = f->tq->want(f->tq->ctx, e);
    while (ty_known(want) && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    if (!ty_known(want) || want->kind != TY_FUNC || want->as.func.param_count != 1) return func;
    const TyParam *q = &want->as.func.params[0];
    if (q->own != TY_OWN_INOUT && !q->variadic && !q->isolated) return func;
    TyFunc adapted = func->as.func;
    TyParam p = adapted.params[0];
    p.type = q->type;
    p.own = q->own;
    p.variadic = q->variadic;
    p.isolated = q->isolated;
    adapted.params = &p;
    if (p.isolated) adapted.iso = TY_ISO_PARAM;
    return ty_func(f->cx, &adapted);
}

/* `{ [$kp$ = \.a] in $0[keyPath: $kp$] }` */
static TtExpr *as_function(TbFn *f, const TqKeyPath *k, const Ty *func, TtExpr *path, SrcLoc loc) {
    TbFn g;
    if (func->as.func.param_count != 1) {
        tb_refuse(f, UNSUPPORTED, KEYPATHS, loc, "a key path stands for an unusual function");
        return NULL;
    }
    const TyParam *p = &func->as.func.params[0];
    const DclIso iso = p->isolated ? (DclIso){.kind = DCL_ISO_PARAM, .param = 0} : f->body->iso;
    if (!tb_implicit_open_keypath(&g, f, func, iso, "$kp$", path, loc)) return NULL;
    const Ty *param_ty = p->type;
    if (p->variadic) {
        const Dcl *array = dcl_known(f->cx, DCL_K_ARRAY);
        param_ty = array ? ty_nominal(f->cx, array, &p->type, 1) : NULL;
        if (!param_ty) return tb_implicit_close(&g, f, NULL);
    }
    TtExpr *given = tb_implicit_var(&g, g.body->params[0], param_ty, loc);
    if (p->own == TY_OWN_INOUT) {
        given->lvalue = true;
        given = tb_load(&g, NULL, given);
    }
    TtExpr *base = given ? tb_convert(&g, given, k->root, false) : NULL;
    TtExpr *held = tb_implicit_var(&g, g.body->captures[0].inner, path->ty, loc);
    TtExpr *value = base ? apply(&g, base, held, k->value, loc) : NULL;
    return tb_implicit_close(&g, f, value ? tb_convert(&g, value, func->as.func.result, false) : NULL);
}

TtExpr *tb_keypath(TbFn *f, const AstExpr *e) {
    const TqKeyPath *k = f->tq->key_path(f->tq->ctx, e);
    if (!k || !ty_known(k->root) || !ty_known(k->value) || !ty_known(k->type)) {
        tb_refuse(f, UNKNOWN, KEYPATHS, e->loc, "the type of a key path is not known");
        return NULL;
    }
    const Ty *func = f->tq->type(f->tq->ctx, e);
    if (!k->as_function) return literal(f, k, ty_known(func) ? func : k->type, e->loc);     /* the place may want less */
    const Ty *type = k->type->kind == TY_FUNC ? plain_keypath(f, k->root, k->value) : k->type;
    if (!ty_known(func) || func->kind != TY_FUNC || !type) {
        tb_refuse(f, UNKNOWN, KEYPATHS, e->loc, "the type of a function made from a key path is not known");
        return NULL;
    }
    func = keypath_func_type(f, e, func);
    TtExpr *path = literal(f, k, type, e->loc);
    return path ? as_function(f, k, func, path, e->loc) : NULL;
}

/* ---- x[keyPath: p] ---- */

typedef enum Access { READS = 0, WRITES_PLACE, WRITES_OBJECT } Access;

static bool access_of(TbFn *f, const Ty *path, Access *out) {
    const Dcl *d = path->kind == TY_NOMINAL ? path->as.nominal.decl : NULL;
    *out = dcl_is_known(f->cx, d, DCL_K_REFERENCE_WRITABLE_KEY_PATH) ? WRITES_OBJECT
         : dcl_is_known(f->cx, d, DCL_K_WRITABLE_KEY_PATH) ? WRITES_PLACE : READS;
    return *out || dcl_is_known(f->cx, d, DCL_K_KEY_PATH) || dcl_is_known(f->cx, d, DCL_K_PARTIAL_KEY_PATH)
        || dcl_is_known(f->cx, d, DCL_K_ANY_KEY_PATH);
}

TtExpr *tb_apply_keypath(TbFn *f, const AstExpr *e, bool *is_one) {
    const AstExpr *written = e->as.call.callee;
    *is_one = e->as.call.arg_count == 1 && sv_eq_cstr(e->as.call.args[0].label, "keyPath") && e->as.call.args[0].value
        && !f->tq->call(f->tq->ctx, e);
    if (!*is_one) return NULL;
    TtExpr *base = tb_border(f, tb_core(written), tb_link(f, written));
    TtExpr *path = base ? tb_value_any(f, e->as.call.args[0].value) : NULL;
    Access access;
    const Ty *cls = !path || path->ty->kind == TY_NOMINAL ? NULL : path->ty->kind == TY_EXIST ? path->ty->as.exist.superclass
                                                               : ty_superclass(f->cx, path->ty, tb_sig(f));
    if (cls) path = tb_convert(f, path, cls, false);
    if (!path) return NULL;
    /* Around `x?[keyPath: p]` the whole chain is an Optional, this part is not. */
    const bool knows = path->ty->kind == TY_NOMINAL && path->ty->as.nominal.arg_count == 2;
    const Ty *type = knows ? path->ty->as.nominal.args[1] : f->tq->type(f->tq->ctx, e);
    if (!ty_known(type) || !access_of(f, path->ty, &access)) {
        tb_refuse(f, UNKNOWN, KEYPATHS, e->loc, "it is not known what a key path gives");
        return NULL;
    }
    const Ty *root = path->ty->as.nominal.arg_count ? path->ty->as.nominal.args[0] : NULL;
    bool stays = access == WRITES_PLACE && base->lvalue && (!root || base->ty == root);
    if (!stays) base = tb_read(f, tb_core(written), base);
    if (base && root) base = base->ty == root ? base : tb_convert(f, base, root, false);
    if (!base) return NULL;
    TtExpr *n = apply(f, base, path, type, e->loc);
    n->lvalue = stays || access == WRITES_OBJECT;
    return n;
}

/* ---- Builtin.name(...) ---- */

static TtExpr *builtin_argument(TbFn *f, const AstExpr *x, const Ty *want) {
    if (x->kind != EXPR_INOUT) return tb_convert(f, tb_value(f, x), want, false);
    const Ty *type = f->tq->type(f->tq->ctx, x->as.unary.inner);
    if (ty_known(type)) return tb_inout(f, x, type);
    tb_refuse(f, UNKNOWN, CLIENT_BODIES, x->loc, "the type of a Builtin argument is not known");
    return NULL;
}

/* A type that `subs` has, written as a type or as the name of a parameter `type: T.Type`: no code passes it. */
static bool only_names_type(TbFn *f, const AstExpr *x, const Substs *subs) {
    if (tb_is_type_expr(f, x)) return true;
    const Ty *t = subs && tb_core(x)->kind == EXPR_IDENT ? f->tq->type(f->tq->ctx, x) : NULL;
    for (uint32_t i = 0; ty_is(t, TY_METATYPE) && i < subs->sig->param_count; i++) {
        if (subs->types[i] == t->as.inner) return true;
    }
    return false;
}

TtExpr *tb_builtin(TbFn *f, const AstExpr *e, const TqCall *call) {
    const Ty *type = f->tq->type(f->tq->ctx, e);
    if (!ty_known(type) || !call->builtin.len || !ty_is(call->func_type, TY_FUNC)) {
        tb_refuse(f, UNKNOWN, CLIENT_BODIES, e->loc, "name or type of a Builtin call is not known");
        return NULL;
    }
    TtExpr **args = ONE_NEW_N(f->cx->arena, TtExpr *, call->arg_count + 1u);
    uint32_t count = 0;
    for (uint32_t i = 0; i < call->arg_count; i++) {
        const TqArg *a = &call->args[i];
        const Ty *want = call->func_type->as.func.params[i].type;
        if (a->kind == TQ_ARG_DEFAULT && ty_wrapped(f->cx, want)) {     /* left out: nil */
            args[count++] = tb_node(f, TT_E_NIL, want, e->loc);
            continue;
        }
        if (a->kind != TQ_ARG_VALUE || a->count != 1) {
            tb_refuse(f, UNSUPPORTED, CLIENT_BODIES, e->loc, "a Builtin call has an unusual argument");
            return NULL;
        }
        if (only_names_type(f, a->exprs[0], call->builtin_subs)) continue;
        args[count] = builtin_argument(f, a->exprs[0], want);
        if (!args[count++]) return NULL;
    }
    TtExpr *n = tb_node(f, TT_E_BUILTIN, type, e->loc);
    n->as.builtin.name = call->builtin;
    n->as.builtin.subs = call->builtin_subs;
    n->as.builtin.args = args;
    n->as.builtin.arg_count = count;
    return n;
}
