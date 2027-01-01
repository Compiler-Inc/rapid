/*
 * ty_conf.c: which types conform to which protocols, and what a conformance says about associated types.
 */
#include "ty_table.h"

/* ---- One kind of type at a time ---- */

static bool is_copyable_proto(OneCx *cx, const Dcl *p) { return dcl_is_known(cx, p, DCL_K_COPYABLE); }
static bool is_escapable_proto(OneCx *cx, const Dcl *p) { return dcl_is_known(cx, p, DCL_K_ESCAPABLE); }
bool ty_is_marker(OneCx *cx, const Dcl *p) {
    return (p->flags & DCL_F_MARKER) || is_copyable_proto(cx, p) || is_escapable_proto(cx, p);
}

static TyAnswer answer(OneCx *cx, bool yes, ConfKind kind, const Ty *t, const Dcl *proto, const Conf **out) {
    if (!yes) return TY_NO;
    *out = ty_simple_conf(cx, kind, t, proto);
    return TY_YES;
}
static TyAnswer marker(OneCx *cx, bool yes, const Ty *t, const Dcl *proto, const Conf **out) {
    return answer(cx, yes, CONF_MARKER, t, proto, out);
}

/* `t` conforms because the class `base->type` does. */
static TyAnswer inherited(OneCx *cx, const Ty *t, const Conf *base, const Conf **out) {
    Conf c = {.kind = CONF_INHERITED, .type = t, .proto = base->proto, .base = base};
    *out = base->kind == CONF_MARKER ? ty_simple_conf(cx, CONF_MARKER, t, base->proto) : ty_intern_conf(cx, &c);
    return TY_YES;
}

/* A superclass that conforms goes first: then no witness table is passed for the parameter. */
static TyAnswer dependent(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    TyMachine *m;
    const Ty *own;
    if (!ty_home(cx, t, env, &m, &own)) return TY_CANNOT_TELL;
    if (is_copyable_proto(cx, proto) || is_escapable_proto(cx, proto))
        return marker(cx, ty_machine_copyable(cx, m, own, is_escapable_proto(cx, proto)), t, proto, out);
    TyProto *p = ty_proto_now(cx, proto);
    if (!p) return TY_CANNOT_TELL;
    const Ty *super = ty_machine_superclass(cx, m, own);
    if (super) {
        const Conf *base;
        super = ty_from_home(cx, t, super, env);
        TyAnswer a = ty_conforms_in(cx, super, proto, env, &base);
        if (a == TY_YES) return inherited(cx, t, base, out);
        if (a == TY_CANNOT_TELL) return a;
    }
    return answer(cx, ty_machine_conforms(cx, m, own, p), ty_is_marker(cx, proto) ? CONF_MARKER : CONF_ABSTRACT, t, proto,
                  out);
}

TyAnswer ty_stated(OneCx *cx, const Ty *t, const Dcl *proto, const DclConf **out, const Ty **cls, TyMachine *env) {
    for (*cls = t; *cls; *cls = ty_superclass_in(cx, *cls, env)) {
        if (!ty_is(*cls, TY_NOMINAL) || !dcl_find_conformance(cx, (*cls)->as.nominal.decl, proto, out))
            return TY_CANNOT_TELL;
        if (*out) return (*out)->unavailable ? TY_NO : TY_YES;
    }
    return TY_NO;
}

static bool is_subclass(OneCx *cx, const Ty *t, const Ty *cls, TyMachine *env) {
    for (; t && ty_known(t); t = ty_superclass_in(cx, t, env))
        if (t == cls) return true;
    return false;
}

static TyAnswer yes_no(bool yes) { return yes ? TY_YES : TY_NO; }

/* Whether the arguments of a type meet a condition of an extension. */
static TyAnswer condition(OneCx *cx, const GenReq *r, const GenSig *sig, const Ty *const *args, TyMachine *env) {
    const Ty *t = ty_subst_types_in(cx, r->subject, sig, args, env);
    const Ty *other = r->type ? ty_subst_types_in(cx, r->type, sig, args, env) : NULL;
    const Conf *unused;
    if (!ty_known(t) || (other && !ty_known(other))) return TY_CANNOT_TELL;
    switch (r->kind) {
    case GEN_CONFORMS: return ty_conforms_in(cx, t, r->proto, env, &unused);
    case GEN_SAME_TYPE: return yes_no(ty_reduce_in(cx, t, env) == ty_reduce_in(cx, other, env));
    case GEN_SUPERCLASS: return yes_no(is_subclass(cx, t, other, env));
    case GEN_ANY_OBJECT: return yes_no(ty_is_class_in(cx, t, env));
    case GEN_SAME_SHAPE: case GEN_INVERSE: break;
    }
    return TY_YES;
}

/* A parameter of the type that may be noncopyable, but not where the conformance is stated. */
static TyAnswer copyable_args(OneCx *cx, const DclConf *c, const Ty *t, TyMachine *env) {
    const GenSig *own;
    if (!dcl_sig(cx, t->as.nominal.decl, &own) || !own || own->param_count != c->sig->param_count) return TY_CANNOT_TELL;
    for (uint32_t i = 0; i < own->param_count; i++) {
        const GenParam *from = &own->params[i], *to = &c->sig->params[i];
        const Dcl *needed[2] = {
            from->not_copyable && !to->not_copyable ? dcl_known(cx, DCL_K_COPYABLE) : NULL,
            from->not_escapable && !to->not_escapable ? dcl_known(cx, DCL_K_ESCAPABLE) : NULL,
        };
        for (int k = 0; k < 2; k++) {
            const Conf *unused;
            TyAnswer a = needed[k] ? ty_conforms_in(cx, t->as.nominal.args[i], needed[k], env, &unused) : TY_YES;
            if (a != TY_YES) return a;
        }
    }
    return TY_YES;
}

static TyAnswer conditions(OneCx *cx, const DclConf *c, const Ty *t, TyMachine *env) {
    if (!c->sig) return TY_YES;
    if (c->sig->param_count != t->as.nominal.arg_count) return TY_CANNOT_TELL;
    TyAnswer all = c->conditional ? copyable_args(cx, c, t, env) : TY_YES;
    for (uint32_t i = 0; c->conditional && i < c->sig->req_count && all != TY_NO; i++) {
        TyAnswer a = condition(cx, &c->sig->reqs[i], c->sig, t->as.nominal.args, env);
        if (a != TY_YES) all = a;
    }
    return all;
}

/* Nobody states that a type is copyable; what is stated is under which condition a noncopyable one still is. */
static TyAnswer implied_marker(OneCx *cx, const Ty *t, const Dcl *proto, const Conf **out) {
    const Dcl *d = t->as.nominal.decl;
    bool reference = d->kind == DCL_CLASS || d->kind == DCL_ACTOR;
    if (is_copyable_proto(cx, proto)) return marker(cx, reference || !(d->flags & DCL_F_NONCOPYABLE), t, proto, out);
    if (is_escapable_proto(cx, proto)) return marker(cx, reference || !(d->flags & DCL_F_NONESCAPABLE), t, proto, out);
    return marker(cx, d->kind == DCL_ACTOR && dcl_is_known(cx, proto, DCL_K_SENDABLE), t, proto, out);
}

static TyAnswer nominal(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    const DclConf *stated = NULL;
    const Ty *cls;
    TyAnswer a = ty_stated(cx, t, proto, &stated, &cls, env);
    if (a == TY_NO && !stated && ty_is_marker(cx, proto)) return implied_marker(cx, t, proto, out);
    if (a == TY_YES) a = conditions(cx, stated, cls, env);
    if (a != TY_YES) return a;
    if (ty_is_marker(cx, proto)) return marker(cx, true, t, proto, out);
    Conf c = {.kind = CONF_CONCRETE, .type = cls, .proto = proto, .stated = stated};
    if (stated->sig && !(c.subs = ty_substs_in(cx, stated->sig, cls->as.nominal.args, env))) return TY_CANNOT_TELL;
    *out = ty_intern_conf(cx, &c);
    return cls == t ? TY_YES : inherited(cx, t, *out, out);
}

/* An @objc protocol without static requirements needs no witness table, so an existential of it conforms. */
static TyAnswer objc_self_conforms(OneCx *cx, const TyProto *p) {
    for (uint32_t i = 0; i <= p->bases.count; i++) {
        const Dcl *d = i ? p->bases.items[i - 1]->decl : p->decl;
        DclList members;
        if (d->flags & DCL_F_MARKER) continue;
        if (!(d->flags & DCL_F_OBJC)) return TY_NO;
        if (!dcl_members(cx, d, &members)) return TY_CANNOT_TELL;
        for (uint32_t k = 0; k < members.count; k++)
            if (members.items[k]->kind == DCL_INIT || (members.items[k]->flags & DCL_F_STATIC)) return TY_NO;
    }
    return TY_YES;
}

static TyAnswer existential(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    if (is_copyable_proto(cx, proto)) return marker(cx, !(t->as.exist.inverses & TY_NOT_COPYABLE), t, proto, out);
    if (is_escapable_proto(cx, proto)) return marker(cx, !(t->as.exist.inverses & TY_NOT_ESCAPABLE), t, proto, out);
    TyProto *p = ty_proto_now(cx, proto);
    if (!p) return TY_CANNOT_TELL;
    TyAnswer a = TY_NO;
    if (t->as.exist.superclass) {
        const Conf *base;
        a = ty_conforms_in(cx, t->as.exist.superclass, proto, env, &base);
        if (a == TY_YES) return inherited(cx, t, base, out);
    }
    bool has = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count && !has; i++) {
        const TyProto *q = ty_proto_now(cx, t->as.exist.protos[i]);
        if (!q) return TY_CANNOT_TELL;
        has = ty_proto_inherits(q, p);
    }
    if (!has) return a;
    if (ty_is_marker(cx, proto)) return marker(cx, true, t, proto, out);
    if (dcl_is_known(cx, proto, DCL_K_ERROR))
        a = t->as.exist.proto_count == 1 && t->as.exist.protos[0] == proto ? TY_YES : TY_CANNOT_TELL;
    else a = objc_self_conforms(cx, p);
    return a == TY_YES ? answer(cx, true, CONF_SELF, t, proto, out) : a;
}

/* Of tuples and functions: only what follows from the parts. */
static TyAnswer tuple(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    if (!ty_is_marker(cx, proto)) return TY_NO;
    TyAnswer all = TY_YES;
    const Conf *unused;
    for (uint32_t i = 0; i < t->as.tuple.count && all != TY_NO; i++) {
        TyAnswer a = ty_conforms_in(cx, t->as.tuple.elems[i].type, proto, env, &unused);
        if (a != TY_YES) all = a;
    }
    return all == TY_YES ? marker(cx, true, t, proto, out) : all;
}

static TyAnswer function(OneCx *cx, const Ty *t, const Dcl *proto, const Conf **out) {
    if (!ty_is_marker(cx, proto)) return TY_NO;
    bool plain = t->as.func.rep == TY_REP_THIN || t->as.func.rep == TY_REP_C;
    if (dcl_is_known(cx, proto, DCL_K_BITWISE_COPYABLE)) return marker(cx, plain, t, proto, out);
    if (is_copyable_proto(cx, proto) || is_escapable_proto(cx, proto) || t->as.func.sendable)
        return marker(cx, true, t, proto, out);
    return plain ? TY_CANNOT_TELL : TY_NO;
}

static TyAnswer metatype(OneCx *cx, const Ty *t, const Dcl *proto, const Conf **out) {
    if (!ty_is_marker(cx, proto)) return TY_NO;
    if (is_copyable_proto(cx, proto) || is_escapable_proto(cx, proto) ||
        dcl_is_known(cx, proto, DCL_K_BITWISE_COPYABLE))
        return marker(cx, true, t, proto, out);
    return ty_is(t->as.inner, TY_NOMINAL) ? marker(cx, true, t, proto, out) : TY_CANNOT_TELL;
}

static TyAnswer pack(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    uint32_t n = t->as.pack.count;
    const Conf **elems = ONE_NEW_N(cx->scratch, const Conf *, n + 1);
    for (uint32_t i = 0; i < n; i++) {
        TyAnswer a = ty_conforms_in(cx, t->as.pack.elems[i], proto, env, &elems[i]);
        if (a != TY_YES) return a;
    }
    Conf c = {.kind = CONF_PACK, .type = t, .proto = proto, .elems = elems, .elem_count = n};
    *out = ty_is_marker(cx, proto) ? ty_simple_conf(cx, CONF_MARKER, t, proto) : ty_intern_conf(cx, &c);
    return TY_YES;
}

static TyAnswer look_up(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    const Conf *base;
    switch (t->kind) {
    case TY_PARAM: case TY_ASSOC: case TY_OPENED: case TY_OPAQUE: case TY_PACK_ELEMENT:
        return dependent(cx, t, proto, env, out);
    case TY_NOMINAL: return nominal(cx, t, proto, env, out);
    case TY_EXIST: return existential(cx, t, proto, env, out);
    case TY_TUPLE: return tuple(cx, t, proto, env, out);
    case TY_FUNC: return function(cx, t, proto, out);
    case TY_METATYPE: case TY_EXIST_META: return metatype(cx, t, proto, out);
    case TY_PACK: return pack(cx, t, proto, env, out);
    case TY_PACK_EXPANSION: return ty_conforms_in(cx, t->as.inner, proto, env, out);
    case TY_SELF: {
        TyAnswer a = ty_conforms_in(cx, t->as.inner, proto, env, &base);
        return a == TY_YES ? inherited(cx, t, base, out) : a;
    }
    case TY_BUILTIN: case TY_LFUNC:
        if (is_copyable_proto(cx, proto) || is_escapable_proto(cx, proto)) return marker(cx, true, t, proto, out);
        return ty_is_marker(cx, proto) ? TY_CANNOT_TELL : TY_NO;
    case TY_UNKNOWN: case TY_REF: case TY_BLOCK_STORAGE: return TY_CANNOT_TELL;
    case TY_INTEGER: case TY_ERROR_BOX: case TY_KIND_COUNT: break;
    }
    return TY_NO;
}

/* ---- With memory ---- */

typedef struct Known { const Ty *t; const Dcl *proto; const GenSig *sig; TyAnswer answer; const Conf *conf; } Known;

static const Known *find_known(const TyMap *map, uint64_t h, const Ty *t, const Dcl *proto, const GenSig *sig) {
    uint32_t at = 0;
    for (const Known *k; (k = ty_map_next(map, h, &at)); )
        if (k->t == t && k->proto == proto && k->sig == sig) return k;
    return NULL;
}

TyAnswer ty_conforms_in(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out) {
    const Conf *found = NULL;
    if (!t || !proto || !ty_known(t)) return TY_CANNOT_TELL;
    t = ty_reduce_in(cx, t, env);
    if (!ty_known(t)) return TY_CANNOT_TELL;
    const GenSig *sig = env ? env->sig : NULL;
    TyMap *map = &ty_table(cx)->conformances;
    uint64_t h = ty_mix_ptr(ty_mix_ptr(ty_mix_ptr(9, t), proto), sig);
    bool finished = !env || sig;
    const Known *k = finished ? find_known(map, h, t, proto, sig) : NULL;
    TyAnswer a = k ? k->answer : look_up(cx, t, proto, env, &found);
    if (k) found = k->conf;
    /* While the module is opened, extensions are still added: a "no" may change. */
    if (!k && finished && (a == TY_YES || (a == TY_NO && !cx->module->opening))) {
        Known *n = ONE_NEW(ty_table(cx)->arena, Known);
        *n = (Known){t, proto, sig, a, found};
        ty_map_add(ty_table(cx)->arena, map, h, n);
    }
    if (a == TY_YES && out) *out = found;
    return a;
}

TyAnswer ty_conforms(OneCx *cx, const Ty *t, const Dcl *proto, const GenSig *sig, const Conf **out) {
    return ty_conforms_in(cx, t, proto, ty_machine(sig), out);
}

/* ---- Associated types ---- */

static const Ty *stated_witness(OneCx *cx, const Conf *c, const Dcl *assoc, TyMachine *env) {
    DclWitness w = {0};
    if (!dcl_witness(cx, c->stated, assoc, &w) || !w.decl) return ty_unknown(cx);
    const Ty *t = dcl_type(cx, w.decl);
    if (!t || !ty_known(t)) return ty_unknown(cx);
    if (w.subs) t = ty_subst_in(cx, t, w.subs, ty_machine(c->stated->sig));
    return ty_reduce_in(cx, ty_subst_in(cx, t, c->subs, env), env);
}

static const Ty *pack_witness(OneCx *cx, const Conf *c, const Dcl *assoc, TyMachine *env) {
    const Ty **types = ONE_NEW_N(cx->scratch, const Ty *, c->elem_count + 1);
    for (uint32_t i = 0; i < c->elem_count; i++) {
        types[i] = ty_witness_type_in(cx, c->elems[i], assoc, env);
        if (c->type->as.pack.elems[i]->kind == TY_PACK_EXPANSION) types[i] = ty_pack_expansion(cx, types[i]);
    }
    return ty_pack(cx, types, c->elem_count);
}

const Ty *ty_witness_type_in(OneCx *cx, const Conf *c, const Dcl *assoc, TyMachine *env) {
    if (!c || !assoc) return ty_unknown(cx);
    switch (c->kind) {
    case CONF_ABSTRACT: return ty_reduce_in(cx, ty_assoc_raw(cx, c->type, assoc), env);
    case CONF_INHERITED: return ty_witness_type_in(cx, c->base, assoc, env);
    case CONF_PACK: return pack_witness(cx, c, assoc, env);
    case CONF_CONCRETE: {
        const Conf *of = c;
        if (assoc->parent != c->proto && ty_conforms_in(cx, c->type, assoc->parent, env, &of) != TY_YES)
            return ty_unknown(cx);
        return of->kind == CONF_CONCRETE ? stated_witness(cx, of, assoc, env) : ty_witness_type_in(cx, of, assoc, env);
    }
    case CONF_SELF: case CONF_BUILTIN: case CONF_MARKER: break;
    }
    return ty_unknown(cx);
}

const Ty *ty_witness_type(OneCx *cx, const Conf *c, const Dcl *assoc, const GenSig *in) {
    return ty_witness_type_in(cx, c, assoc, ty_machine(in));
}

const Ty *ty_assoc_in(OneCx *cx, const Ty *base, const Dcl *assoc, TyMachine *env) {
    const Conf *c;
    if (!base || !assoc || !ty_known(base)) return ty_unknown(cx);
    if (ty_is_param_like(base)) return ty_reduce_in(cx, ty_assoc_raw(cx, base, assoc), env);
    if (ty_conforms_in(cx, base, assoc->parent, env, &c) != TY_YES) return ty_unknown(cx);
    return ty_witness_type_in(cx, c, assoc, env);
}

const Ty *ty_assoc(OneCx *cx, const Ty *base, const Dcl *assoc, const GenSig *in) {
    return ty_assoc_in(cx, base, assoc, ty_machine(in));
}

/* ---- Conformances that are part of another one ---- */

/* The substitutions for the conformance to an inherited protocol follow from those for the inheriting one: what the
 * first one needs, the second one demands as well. */
static const Substs *base_substs(OneCx *cx, const Conf *c, const GenSig *sig) {
    const Conf **confs = ONE_NEW_N(cx->scratch, const Conf *, sig->conf_count + 1);
    uint32_t n = 0;
    if (!c->subs || sig->param_count != c->subs->sig->param_count) return NULL;
    if (sig == c->subs->sig) return c->subs;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const Conf *inside;
        if (sig->reqs[i].kind != GEN_CONFORMS) continue;
        if (ty_conforms(cx, sig->reqs[i].subject, sig->reqs[i].proto, c->subs->sig, &inside) != TY_YES) return NULL;
        if (!(confs[n++] = ty_subst_conf(cx, inside, c->subs, NULL))) return NULL;
    }
    return ty_substs_with(cx, sig, c->subs->types, confs);
}

static const Conf *concrete_base(OneCx *cx, const Conf *c, const Dcl *base_proto, const GenSig *in) {
    const DclConf *stated = NULL;
    if (!dcl_find_conformance(cx, c->type->as.nominal.decl, base_proto, &stated)) return NULL;
    if (!stated) {
        /* The superclass conforms under the bounds of its specialized arguments. */
        const Conf *found;
        return ty_conforms(cx, c->type, base_proto, in, &found) == TY_YES ? found : NULL;
    }
    Conf b = {.kind = CONF_CONCRETE, .type = c->type, .proto = base_proto, .stated = stated};
    if (stated->sig && !(b.subs = base_substs(cx, c, stated->sig))) return NULL;
    return ty_intern_conf(cx, &b);
}

static const Conf *base_in_scope(OneCx *cx, const Conf *c, const Dcl *base_proto, const GenSig *in) {
    const TyProto *p = ty_proto_now(cx, c->proto), *base = ty_proto_now(cx, base_proto);
    if (c->proto == base_proto) return c;
    if (!p || !base || !ty_proto_inherits(p, base)) return NULL;
    if (ty_is_marker(cx, base_proto)) return ty_simple_conf(cx, CONF_MARKER, c->type, base_proto);
    Conf n = {.kind = c->kind, .type = c->type, .proto = base_proto, .elem_count = c->elem_count};
    switch (c->kind) {
    case CONF_ABSTRACT: case CONF_SELF: case CONF_BUILTIN: case CONF_MARKER: break;
    case CONF_CONCRETE: return concrete_base(cx, c, base_proto, in);
    case CONF_INHERITED:
        if (!(n.base = base_in_scope(cx, c->base, base_proto, in))) return NULL;
        break;
    case CONF_PACK: {
        const Conf **elems = ONE_NEW_N(cx->scratch, const Conf *, c->elem_count + 1);
        for (uint32_t i = 0; i < c->elem_count; i++)
            if (!(elems[i] = base_in_scope(cx, c->elems[i], base_proto, in))) return NULL;
        n.elems = elems;
        break;
    }
    }
    return ty_intern_conf(cx, &n);
}

const Conf *ty_base_conf(OneCx *cx, const Conf *c, const Dcl *base_proto) {
    return base_in_scope(cx, c, base_proto, NULL);
}

/* `subject` is in terms of $0_0, which stands for the conforming type. */
static const Ty *subject_type(OneCx *cx, const Conf *c, const Ty *subject, TyMachine *env) {
    if (subject->kind == TY_PARAM) return c->type;
    if (subject->kind != TY_ASSOC) return ty_unknown(cx);
    if (subject->as.assoc.base->kind == TY_PARAM) return ty_witness_type_in(cx, c, subject->as.assoc.assoc, env);
    return ty_assoc_in(cx, subject_type(cx, c, subject->as.assoc.base, env), subject->as.assoc.assoc, env);
}

const Conf *ty_witness_conf(OneCx *cx, const Conf *c, const Ty *subject, const Dcl *proto, const GenSig *in) {
    const Conf *found;
    if (subject->kind == TY_PARAM) return base_in_scope(cx, c, proto, in);
    const Ty *t = subject_type(cx, c, subject, ty_machine(in));
    return ty_conforms(cx, t, proto, in, &found) == TY_YES ? found : NULL;
}
