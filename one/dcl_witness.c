/*
 * dcl_witness.c: what satisfies a requirement of a protocol for a type.
 *
 * Functions, inits and properties: every member that fits is a candidate, whether it stands in the type, a superclass or
 * an extension of any protocol that the type conforms to; for operators the global ones too. A member of the type wins
 * over an extension of a protocol, the more specialized over the more general, and at last the one whose effects are
 * exactly those asked for. If that leaves more than one, or some candidate cannot be judged, the answer is "not known".
 * Before all this, those that need a newer system than the requirement are out, unless nothing else fits.
 *
 * Associated types: a member type or typealias, the argument in `struct S: P<Int>`, the raw type of an enum, what members
 * of the type say, what a same-type requirement says, an alias in an extension of a protocol, what a fitting member of such
 * an extension says or asks for, a generic parameter of that name, the default; in this order.
 */
#include "dcl_image.h"
#include "dcl_lists.h"
#include "dcl_in.h"
#include "module_rank.h"

#include <string.h>

typedef struct Found {
    const Dcl *decl;
    const GenSig *sig;              /* of `decl` */
    const Ty **types;               /* for the parameters of `sig`, seen from the thunk */
    const Ty *self;                 /* what `sig` calls the type around it; NULL: global */
    uint32_t outer;                 /* parameters of `sig` that belong to what is around the declaration */
    uint32_t level;                 /* 0: the type; more: that many classes up */
    bool in_protocol;
    uint32_t relaxed;               /* differences allowed when matching the requirement */
    bool extra_sendability;         /* a marker required only by this candidate */
    bool late;                      /* some system has the requirement and not the candidate */
} Found;

typedef struct Look {
    OneCx *cx;
    const DclConf *conf;
    const Dcl *req;                 /* function, init, property or subscript */
    const Ty *self;
    const GenSig *sig;              /* of the thunk */
    const Ty *type;                 /* of the requirement, under `sig` */
    uint32_t system;                /* wherever the requirement can be used; UINT32_MAX: that is not asked */
    ONE_VEC(Found) found;
    DlMap hidden;                   /* members of superclasses that are overridden further down */
    bool open;                      /* something that may be a candidate could not be judged */
    bool open_proto;                /* only something in a protocol extension could not be judged */
    bool open_global;               /* only a generic global operator could not be judged */
    bool open_outside;              /* only operators of other modules could not be looked at */
    bool only_public;               /* for a default that other modules rely on */
} Look;

/* ---- Finding members ---- */

typedef struct Source { const Dcl *owner; const Ty *self; uint32_t level; bool in_protocol; } Source;
typedef ONE_VEC(Source) Sources;

/* The type and its superclasses. */
static bool class_sources(OneCx *cx, const Ty *self, const GenSig *sig, Sources *out) {
    uint32_t level = 0;
    if (!ty_known(self) || !ty_decl(self) || !dl_is_rooted(cx, ty_decl(self))) return false;
    for (const Ty *t = self; t; t = ty_superclass(cx, t, sig)) {
        if (!ty_known(t) || !ty_decl(t)) return false;
        *ONE_PUSH(cx->arena, out) = (Source){ty_decl(t), t, level++, false};
    }
    return true;
}

static bool protocol_sources(OneCx *cx, const DclConf *conf, const Ty *self, Sources *out) {
    DclList stated, closure;
    DlOnce all = {0};
    const bool known = dl_all_protocols(cx, conf->type, &stated);
    if (!dl_closure(cx, conf->proto, &closure)) return false;
    for (uint32_t i = 0; i < closure.count; i++) dl_add_once(cx->arena, &all, closure.items[i]);
    for (uint32_t i = 0; i < stated.count; i++) dl_add_once(cx->arena, &all, stated.items[i]);
    for (uint32_t i = 0; i < all.list.count; i++) *ONE_PUSH(cx->arena, out) = (Source){all.list.items[i], self, 0, true};
    return known;
}

/* For a conformance of a library only what that library imports can be a witness. */
static bool is_out_of_reach(OneCx *cx, const DclConf *conf, const Dcl *m) {
    if (!conf->where->image) return false;
    const SdkForeign *f = conf->where == conf->type ? dcl_foreign(cx, conf->type) : NULL;
    if (f && f->kind == SDK_FOREIGN_CF_CLASS && m->image &&
        dcl_rec(m)->mod && sv_eq_cstr(dcl_rec(m)->mod->name, "CoreFoundation")) return false;
    /* Who states a conformance has the module of the protocol. An Objective-C library does not import it, importing does. */
    return !m->image || (dcl_rec(m)->mod != dcl_rec(conf->proto)->mod && !dcl_image_sees(cx, conf->where, m));
}

/* May a witness for `conf` be `m`? A private member of another file cannot. */
static bool in_sight(const DclConf *conf, const Dcl *m) {
    if (m->flags & DCL_F_UNAVAILABLE) return conf->unavailable || (conf->type->flags & DCL_F_UNAVAILABLE);
    if (m->access >= DCL_PACKAGE) return true;
    if (m->access == DCL_INTERNAL) return dcl_visible(m, dcl_rec(conf->where)->in);
    return !m->image && m->file == conf->where->file;
}

/* Kind, `static` and labels. A case without payload can stand for a static property, one with payload for a function. */
/* As written, the labels of `m` are not those of `req`: whatever its types are, which may not be known. */
static bool has_other_labels(const Dcl *req, const Dcl *m) {
    const AstParam *pr, *pm;
    uint32_t nr, nm;
    if (!dcl_param_list(req, &pr, &nr) || !dcl_param_list(m, &pm, &nm)) return false;
    if (nr != nm) return true;
    for (uint32_t i = 0; i < nr; i++) {
        if (!sv_eq(dcl_label(req, &pr[i]), dcl_label(m, &pm[i]))) return true;
    }
    return false;
}

static bool same_form(OneCx *cx, const Dcl *req, const Dcl *m, bool *known) {
    const DclParam *pr, *pm;
    uint32_t nr = 0, nm = 0;
    const bool wants_static = req->flags & DCL_F_STATIC;
    if (m->kind == DCL_CASE) {
        if (!wants_static || (req->kind != DCL_VAR && req->kind != DCL_FUNC)) return false;
    } else if (m->kind != req->kind) {
        return false;
    } else if (!dl_is_operator(req) && wants_static != ((m->flags & DCL_F_STATIC) != 0)) {
        return false;
    }
    if (req->kind == DCL_VAR && m->kind == DCL_VAR) return true;
    if (ast_fixity(req->ast) != ast_fixity(m->ast)) return false;
    if (has_other_labels(req, m)) return false;
    if ((req->kind != DCL_VAR && !dcl_params(cx, req, &pr, &nr)) || !dcl_params(cx, m, &pm, &nm)) {
        return *known = false;
    }
    if (nr != nm) return false;
    for (uint32_t i = 0; i < nr; i++) {
        if (!sv_eq(pr[i].label, pm[i].label)) return false;
    }
    return true;
}

static bool same_shape(OneCx *cx, const Dcl *req, const Dcl *m, bool *known) {
    return sv_eq(req->name, m->name) && same_form(cx, req, m, known);
}

/* ---- Own generic parameters of a candidate ---- */

/* Fills in the parameters of `sig` so that `pattern` becomes `t`. What does not match is found out afterwards. */
static void bind(const GenSig *sig, const Ty **types, const Ty *pattern, const Ty *t) {
    if (!pattern || !t) return;
    pattern = dl_without_self(pattern);
    t = dl_without_self(t);
    if (!(pattern->flags & (TY_HAS_PARAM | TY_HAS_PACK))) return;
    if (pattern->kind == TY_PARAM) {
        const uint32_t at = dl_param_index(sig, pattern->as.param.depth, pattern->as.param.index);
        if (at != UINT32_MAX && !types[at]) types[at] = t;
        return;
    }
    if (pattern->kind != t->kind) return;
    switch (pattern->kind) {
    case TY_NOMINAL:
        if (pattern->as.nominal.decl != t->as.nominal.decl) return;
        for (uint32_t i = 0; i < pattern->as.nominal.arg_count && i < t->as.nominal.arg_count; i++) {
            bind(sig, types, pattern->as.nominal.args[i], t->as.nominal.args[i]);
        }
        return;
    case TY_TUPLE:
        for (uint32_t i = 0; i < pattern->as.tuple.count && i < t->as.tuple.count; i++) {
            bind(sig, types, pattern->as.tuple.elems[i].type, t->as.tuple.elems[i].type);
        }
        return;
    case TY_FUNC:
        for (uint32_t i = 0; i < pattern->as.func.param_count && i < t->as.func.param_count; i++) {
            bind(sig, types, pattern->as.func.params[i].type, t->as.func.params[i].type);
        }
        bind(sig, types, pattern->as.func.result, t->as.func.result);
        bind(sig, types, pattern->as.func.thrown, t->as.func.thrown);
        return;
    case TY_EXIST:
        if (pattern->as.exist.proto_count != t->as.exist.proto_count ||
            pattern->as.exist.req_count != t->as.exist.req_count) return;
        for (uint32_t i = 0; i < pattern->as.exist.proto_count; i++) {
            if (pattern->as.exist.protos[i] != t->as.exist.protos[i]) return;
        }
        bind(sig, types, pattern->as.exist.superclass, t->as.exist.superclass);
        for (uint32_t i = 0; i < pattern->as.exist.req_count; i++) {
            bind(sig, types, pattern->as.exist.reqs[i].type, t->as.exist.reqs[i].type);
        }
        return;
    case TY_PACK:
        for (uint32_t i = 0; i < pattern->as.pack.count && i < t->as.pack.count; i++) {
            bind(sig, types, pattern->as.pack.elems[i], t->as.pack.elems[i]);
        }
        return;
    case TY_METATYPE:
    case TY_EXIST_META:
    case TY_PACK_EXPANSION: bind(sig, types, pattern->as.inner, t->as.inner); return;
    case TY_REF: bind(sig, types, pattern->as.ref.type, t->as.ref.type); return;
    default: return;
    }
}

/* ---- Does a type satisfy the requirement? ---- */

static bool same_type(OneCx *cx, const Ty *want, const Ty *have, bool imported);

/* Sendable, escaping and actors of a function type may differ. */
static bool same_func(OneCx *cx, const TyFunc *want, const TyFunc *have, bool imported) {
    if (want->param_count != have->param_count || want->async != have->async || want->rep != have->rep) return false;
    if (want->thrown != have->thrown || !same_type(cx, want->result, have->result, imported)) return false;
    for (uint32_t i = 0; i < want->param_count; i++) {
        const TyParam *a = &want->params[i], *b = &have->params[i];
        if (a->variadic != b->variadic || (a->own == TY_OWN_INOUT) != (b->own == TY_OWN_INOUT)) return false;
        if (!same_type(cx, a->type, b->type, imported)) return false;
    }
    return true;
}

/* `imported`: a header may not say whether a pointer can be nil. */
static bool same_type(OneCx *cx, const Ty *want, const Ty *have, bool imported) {
    want = dl_without_self(want);
    have = dl_without_self(have);
    if (want == have) return true;
    if (want->kind == TY_FUNC && have->kind == TY_FUNC) return same_func(cx, &want->as.func, &have->as.func, imported);
    if (imported) {
        const Ty *w = ty_wrapped(cx, want), *h = ty_wrapped(cx, have);
        if ((w != NULL) != (h != NULL)) return same_type(cx, w ? w : want, h ? h : have, imported);
    }
    if (want->kind != have->kind) return false;
    if (want->kind == TY_NOMINAL && want->as.nominal.decl == have->as.nominal.decl) {
        if (want->as.nominal.arg_count != have->as.nominal.arg_count) return false;
        for (uint32_t i = 0; i < want->as.nominal.arg_count; i++) {
            if (!same_type(cx, want->as.nominal.args[i], have->as.nominal.args[i], false)) return false;
        }
        return want->as.nominal.arg_count > 0;
    }
    if (want->kind == TY_TUPLE && want->as.tuple.count == have->as.tuple.count) {
        for (uint32_t i = 0; i < want->as.tuple.count; i++) {
            if (!sv_eq(want->as.tuple.elems[i].label, have->as.tuple.elems[i].label)) return false;
            if (!same_type(cx, want->as.tuple.elems[i].type, have->as.tuple.elems[i].type, imported)) return false;
        }
        return true;
    }
    return false;
}

static bool fits_thrown(OneCx *cx, const Ty *want, const Ty *have, uint32_t *relaxed) {
    if (want == have) return true;
    if (!want) return false;
    *relaxed += 1;
    if (!have) return true;
    return want->kind == TY_EXIST && want->as.exist.proto_count == 1 &&
           dcl_is_known(cx, want->as.exist.protos[0], DCL_K_ERROR);
}

/* For `@objc` protocols, optionality/IUO adjustments match Swift's getTypesToCompare.
 * variance: 0 = invariant (property), +1 = covariant (result), -1 = contravariant (param). */
static bool objc_fits_type(OneCx *cx, const Ty *want, bool want_iuo, const Ty *have, bool have_iuo, int variance,
                           bool foreign) {
    if (foreign) return same_type(cx, want, have, true);
    if (same_type(cx, want, have, false)) return true;
    const Ty *w = ty_wrapped(cx, want), *h = ty_wrapped(cx, have);
    if (want_iuo) return same_type(cx, w ? w : want, h ? h : have, false);
    if (w && h) return same_type(cx, w, h, false);
    if (w && !h) return variance > 0 && same_type(cx, w, have, false);
    if (!w && h) return (have_iuo || variance < 0) && same_type(cx, want, h, false);
    return false;
}

static bool fits_func(const Look *l, const Dcl *m, const TyFunc *want, const TyFunc *have, uint32_t *relaxed) {
    const bool foreign = dcl_foreign(l->cx, l->req) != NULL;
    const bool objc = foreign || (l->req->flags & DCL_F_OBJC) != 0;
    const DclParam *pr = NULL, *pm = NULL;
    uint32_t nr = 0, nm = 0;
    if (want->param_count != have->param_count || (have->async && !want->async)) return false;
    if (want->async != have->async) *relaxed += 1;
    if (!fits_thrown(l->cx, want->thrown, have->thrown, relaxed)) return false;
    if (objc && !foreign) {
        (void)dcl_params(l->cx, l->req, &pr, &nr);
        (void)dcl_params(l->cx, m, &pm, &nm);
    }
    for (uint32_t i = 0; i < want->param_count; i++) {
        const TyParam *a = &want->params[i], *b = &have->params[i];
        if (a->variadic != b->variadic) return false;
        if ((a->own == TY_OWN_INOUT) != (b->own == TY_OWN_INOUT)) return false;
        if (objc) {
            const bool want_iuo = pr && i < nr && pr[i].decl && (pr[i].decl->flags & DCL_F_IUO) != 0;
            const bool have_iuo = pm && i < nm && pm[i].decl && (pm[i].decl->flags & DCL_F_IUO) != 0;
            if (!objc_fits_type(l->cx, a->type, want_iuo, b->type, have_iuo, -1, foreign)) return false;
        } else if (!same_type(l->cx, a->type, b->type, false)) {
            return false;
        }
    }
    if (m->kind != DCL_INIT) {
        return objc ? objc_fits_type(l->cx, want->result, (l->req->flags & DCL_F_IUO) != 0,
                                     have->result, (m->flags & DCL_F_IUO) != 0, 1, foreign)
                    : same_type(l->cx, want->result, have->result, false);
    }
    const bool iuo_init = (m->flags & DCL_F_IUO) && !(l->req->flags & DCL_F_OBJC);
    if ((m->flags & DCL_F_FAILABLE) && !iuo_init && !(l->req->flags & DCL_F_FAILABLE)) return false;
    if ((m->flags ^ l->req->flags) & DCL_F_FAILABLE) *relaxed += 1;
    return true;
}

static uint32_t getter_effects(OneCx *cx, const Dcl *storage) {
    const Dcl *g = dcl_accessor(cx, storage, DCL_GET);
    return g ? g->flags & (DCL_F_ASYNC | DCL_F_THROWS) : 0;
}

static bool fits_storage(Look *l, const Dcl *m, uint32_t *relaxed) {
    DclStorage want, have;
    if (m->kind == DCL_CASE) return true;
    if (!dcl_storage(l->cx, l->req, &want) || !dcl_storage(l->cx, m, &have)) {
        l->open = true;
        return false;
    }
    if (want.settable && !have.settable) return false;
    const bool by_value = !dl_is_class(l->conf->type);
    if (by_value && have.get_mutating && !want.get_mutating) return false;
    if (by_value && want.settable && want.set_nonmutating && !have.set_nonmutating) return false;
    const uint32_t asked = getter_effects(l->cx, l->req), has = getter_effects(l->cx, m);
    if (has & ~asked) return false;
    if (has != asked) *relaxed += 1;
    return true;
}

/* `have`: the type of `m` seen from the thunk. */
static bool fits(Look *l, const Dcl *m, const Ty *have, uint32_t *relaxed) {
    const Ty *want = l->type;
    if ((m->flags & DCL_F_MUTATING) && !(l->req->flags & DCL_F_MUTATING) && !dl_is_class(l->conf->type)) return false;
    if (dl_is_storage(l->req) && !fits_storage(l, m, relaxed)) return false;
    if (l->req->kind == DCL_VAR) {
        const Ty *value = m->kind == DCL_CASE && have->kind == TY_FUNC ? have->as.func.result : have;
        const bool foreign = dcl_foreign(l->cx, l->req) != NULL;
        const bool objc = foreign || (l->req->flags & DCL_F_OBJC) != 0;
        return objc ? objc_fits_type(l->cx, want, (l->req->flags & DCL_F_IUO) != 0,
                                     value, (m->flags & DCL_F_IUO) != 0, 0, foreign)
                    : same_type(l->cx, want, value, false);
    }
    return want->kind == TY_FUNC && have->kind == TY_FUNC && fits_func(l, m, &want->as.func, &have->as.func, relaxed);
}

/* ---- Which systems have it ---- */

/* The oldest system that has `d`, going by what is written at it and around it. 0: nothing is. */
static uint32_t system_of(OneCx *cx, const Dcl *d) {
    uint32_t most = 0;
    for (; d && d->kind != DCL_MODULE; d = d->parent) {
        const uint32_t own = dcl_from_image(d) ? dcl_introduced(cx, d) : dcl_written_system(cx, d);
        if (own > most) most = own;
    }
    return most;
}

/* A call through the protocol needs the protocol, the requirement and the conformance. Libraries were checked when they
 * were built, and nobody calls through a conformance that is unavailable. */
static uint32_t system_of_calls(OneCx *cx, const DclConf *conf, const Dcl *req) {
    if (conf->where->image || conf->unavailable || !cx->options->min_os) return UINT32_MAX;
    const uint32_t all[] = {cx->options->min_os, system_of(cx, conf->where), system_of(cx, req)};
    uint32_t most = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) most = all[i] > most ? all[i] : most;
    return most;
}

/* If only late ones fit they stay, so that the best of them can be named. */
static void drop_late(Look *l) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < l->found.count; i++) kept += !l->found.items[i].late;
    if (!kept) return;
    kept = 0;
    for (uint32_t i = 0; i < l->found.count; i++) {
        if (!l->found.items[i].late) l->found.items[kept++] = l->found.items[i];
    }
    l->found.count = kept;
}

/* Structural pre-check before substitution: a candidate whose rigid nominal/tuple/function structure cannot match
 * `want` cannot fit regardless of whether an inner dependent type or constraint can be judged. */
static bool may_fit_type(OneCx *cx, const Ty *want, const Ty *pattern) {
    if (!want || !pattern) return true;
    if (want->kind == TY_SELF || pattern->kind == TY_SELF) return true;
    if (!ty_known(want) || !ty_known(pattern)) return true;
    if (pattern->kind == TY_PARAM || pattern->kind == TY_ASSOC || pattern->kind == TY_OPAQUE ||
        pattern->kind == TY_EXIST || want->kind == TY_PARAM || want->kind == TY_ASSOC ||
        want->kind == TY_OPAQUE || want->kind == TY_EXIST) return true;
    const Ty *w = ty_wrapped(cx, want), *p = ty_wrapped(cx, pattern);
    if (w && !p) return may_fit_type(cx, w, pattern);
    if (p && !w) return may_fit_type(cx, want, p);
    if (want->kind != pattern->kind) return false;
    if (want->kind == TY_NOMINAL) {
        if (want->as.nominal.decl != pattern->as.nominal.decl) {
            return dl_is_class(want->as.nominal.decl) && dl_is_class(pattern->as.nominal.decl);
        }
        if (want->as.nominal.arg_count != pattern->as.nominal.arg_count) return false;
        for (uint32_t i = 0; i < want->as.nominal.arg_count; i++) {
            if (!may_fit_type(cx, want->as.nominal.args[i], pattern->as.nominal.args[i])) return false;
        }
        return true;
    }
    if (want->kind == TY_TUPLE) {
        if (want->as.tuple.count != pattern->as.tuple.count) return false;
        for (uint32_t i = 0; i < want->as.tuple.count; i++) {
            if (!sv_eq(want->as.tuple.elems[i].label, pattern->as.tuple.elems[i].label)) return false;
            if (!may_fit_type(cx, want->as.tuple.elems[i].type, pattern->as.tuple.elems[i].type)) return false;
        }
        return true;
    }
    if (want->kind == TY_FUNC) {
        const TyFunc *wf = &want->as.func, *pf = &pattern->as.func;
        if (wf->param_count != pf->param_count) return false;
        for (uint32_t i = 0; i < wf->param_count; i++) {
            if (wf->params[i].variadic != pf->params[i].variadic ||
                (wf->params[i].own == TY_OWN_INOUT) != (pf->params[i].own == TY_OWN_INOUT)) return false;
            if (!may_fit_type(cx, wf->params[i].type, pf->params[i].type)) return false;
        }
        return may_fit_type(cx, wf->result, pf->result);
    }
    return true;
}

static bool may_fit(const Look *l, const Dcl *m, const Ty *raw) {
    if (!raw || !ty_known(raw) || !ty_known(l->type)) return true;
    if ((m->flags & DCL_F_MUTATING) && !(l->req->flags & DCL_F_MUTATING) && !dl_is_class(l->conf->type)) return false;
    if (l->req->kind == DCL_VAR) {
        const Ty *value = m->kind == DCL_CASE && raw->kind == TY_FUNC ? raw->as.func.result : raw;
        return may_fit_type(l->cx, l->type, value);
    }
    if (l->type->kind != TY_FUNC || raw->kind != TY_FUNC) return false;
    const TyFunc *w = &l->type->as.func, *p = &raw->as.func;
    if (w->param_count != p->param_count || (p->async && !w->async)) return false;
    for (uint32_t i = 0; i < w->param_count; i++) {
        if (w->params[i].variadic != p->params[i].variadic ||
            (w->params[i].own == TY_OWN_INOUT) != (p->params[i].own == TY_OWN_INOUT)) return false;
        if (!may_fit_type(l->cx, w->params[i].type, p->params[i].type)) return false;
    }
    return m->kind == DCL_INIT || may_fit_type(l->cx, w->result, p->result);
}

static void mark_open(Look *l, const Source *from) {
    if (from && from->in_protocol) l->open_proto = true;
    else l->open = true;
}

static void mark_open_candidate(Look *l, const Source *from, const Dcl *m, const GenSig *sig) {
    if (!from && ((sig && sig->param_count > 0) ||
                  (m->ast && m->ast->kind == DECL_FUNC && m->ast->as.func_decl.generics.param_count > 0))) {
        l->open_global = true;
        return;
    }
    mark_open(l, from);
}

static TyAnswer witness_meets_all(OneCx *cx, const DlPut *p, const GenSig *sig, uint32_t outer, uint32_t *relaxed) {
    TyAnswer all = TY_YES;
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        const TyAnswer one = dl_meets(p, r);
        /* A witness may add a sendability marker on its own generic parameter. */
        if (one == TY_NO && r->kind == GEN_CONFORMS && ty_is(r->subject, TY_PARAM) &&
            (dcl_is_known(cx, r->proto, DCL_K_SENDABLE) || dcl_is_known(cx, r->proto, DCL_K_SENDABLE_METATYPE))) {
            const uint32_t k = dl_param_index(sig, r->subject->as.param.depth, r->subject->as.param.index);
            if (k >= outer && k < sig->param_count) {
                *relaxed += 1;
                continue;
            }
        }
        if (one == TY_NO) return TY_NO;
        if (one == TY_CANNOT_TELL) all = one;
    }
    return all;
}

/* ---- Judging one candidate ---- */

static void judge(Look *l, const Dcl *m, const Source *from) {
    OneCx *cx = l->cx;
    for (uint32_t i = 0; i < l->found.count; i++) {
        if (l->found.items[i].decl == m) return;
    }
    Found f = {.decl = m, .self = from ? from->self : NULL, .level = from ? from->level : 0,
               .in_protocol = from && from->in_protocol};
    if (!dcl_sig(cx, m, &f.sig)) {
        mark_open_candidate(l, from, m, NULL);
        return;
    }
    const Ty *type = dcl_type(cx, m);
    if (!may_fit(l, m, type)) return;
    const uint32_t params = f.sig ? f.sig->param_count : 0;
    f.types = ONE_NEW_N(cx->arena, const Ty *, params + 1u);
    if (f.in_protocol) {
        f.outer = 1;
        f.types[0] = f.self;
    } else if (f.self) {
        f.outer = f.self->as.nominal.arg_count < params ? f.self->as.nominal.arg_count : params;
        for (uint32_t i = 0; i < f.outer; i++) f.types[i] = f.self->as.nominal.args[i];
    }
    if (f.sig) {
        bind(f.sig, f.types, type, l->type);
        /* Propagate same-type requirements like `where S.Element == E` to bind remaining parameters. */
        for (bool progress = true; progress;) {
            progress = false;
            for (uint32_t i = 0; i < f.sig->req_count; i++) {
                const GenReq *r = &f.sig->reqs[i];
                if (r->kind != GEN_SAME_TYPE) continue;
                DlPut partial = dl_put_into(cx, f.sig, f.types, l->sig);
                if (f.level || (from && !from->in_protocol)) partial.self = l->self;
                const Ty *lhs = dl_put(&partial, r->subject), *rhs = dl_put(&partial, r->type);
                uint32_t before = 0, after = 0;
                for (uint32_t k = 0; k < params; k++) before += f.types[k] != NULL;
                if (lhs && !rhs) bind(f.sig, f.types, r->type, lhs);
                else if (rhs && !lhs) bind(f.sig, f.types, r->subject, rhs);
                for (uint32_t k = 0; k < params; k++) after += f.types[k] != NULL;
                progress |= after > before;
            }
        }
    }
    for (uint32_t i = 0; i < params; i++) {
        if (!f.types[i]) return;
    }
    DlPut put = dl_put_into(cx, f.sig, f.types, l->sig);
    if (f.level || (from && !from->in_protocol)) put.self = l->self;
    const TyAnswer holds = witness_meets_all(cx, &put, f.sig, f.outer, &f.relaxed);
    f.extra_sendability = f.relaxed != 0;
    const Ty *have = holds == TY_YES ? dl_put(&put, type) : NULL;
    if (holds == TY_NO) return;
    if (!have) {
        mark_open_candidate(l, from, m, f.sig);
        return;
    }
    if (!fits(l, m, have, &f.relaxed)) return;
    /* Matching two expansions binds their element patterns. The call to
     * the witness passes the whole pack, including its shape and tables. */
    for (uint32_t i = f.outer; i < params; i++) {
        const Ty *t = f.types[i];
        if (!f.sig->params[i].is_pack || !ty_is(t, TY_PARAM) || !t->as.param.is_pack) continue;
        const Ty *expansion = ty_pack_expansion(cx, t);
        f.types[i] = ty_pack(cx, &expansion, 1);
    }
    f.late = l->system != UINT32_MAX && system_of(cx, m) > l->system;
    *ONE_PUSH(cx->arena, &l->found) = f;
}

/* Classes come before their superclasses. An overridden member is out even if the one that overrides it does not fit. */
static bool is_hidden(Look *l, const Dcl *m, bool *known) {
    const Dcl *base = NULL;
    if ((m->flags & DCL_F_OVERRIDE) && m->parent->kind != DCL_PROTOCOL) *known &= dcl_overridden(l->cx, m, &base);
    if (base) *dl_map_at(l->cx->arena, &l->hidden, base) = 1;
    return *dl_map_at(l->cx->arena, &l->hidden, m) != 0;
}

/* When a conformance is declared in an SDK module that is only transitively imported, its extension members are hidden
 * from normal scoped lookup; read them straight from the conformance declaration instead. */
static bool where_members_named(OneCx *cx, const DclConf *conf, StrView name, DclList *out) {
    if (!dcl_from_image(conf->where)) return false;
    DclList local;
    if (!dcl_members(cx, conf->where, &local)) return false;
    DlVec hits = {0};
    for (uint32_t i = 0; i < local.count; i++)
        if (sv_eq(local.items[i]->name, name)) *ONE_PUSH(cx->arena, &hits) = local.items[i];
    if (!hits.count) return false;
    *out = (DclList){hits.items, hits.count};
    return true;
}

static bool judge_named(Look *l, const Source *s, StrView name) {
    DclList found;
    const bool known_all = dcl_lookup(l->cx, s->owner, name, &found);
    if (!known_all && !(s->owner == l->conf->type && l->conf->where)) return false;
    if (!found.count && s->owner == l->conf->type) (void)where_members_named(l->cx, l->conf, name, &found);
    const uint32_t before = l->found.count;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *m = found.items[i];
        if (!known_all && m->parent != l->conf->where) continue;
        bool known = true;
        if (s->in_protocol && (!m->parent || m->parent->kind != DCL_EXTENSION)) continue;       /* a requirement */
        if (l->only_public && m->access < DCL_PUBLIC) continue;
        if (is_out_of_reach(l->cx, l->conf, m)) continue;
        if (same_form(l->cx, l->req, m, &known) && !is_hidden(l, m, &known) && in_sight(l->conf, m)) judge(l, m, s);
        if (!known) mark_open(l, s);
    }
    return known_all || l->found.count > before;
}

/* The operators that the compiler derives have names of their own. */
static bool judge_source(Look *l, const Source *s) {
    static const struct { DclKnown proto; const char *req, *name; } derived[] = {
        {DCL_K_EQUATABLE, "==", "__derived_struct_equals"},
        {DCL_K_EQUATABLE, "==", "__derived_enum_equals"},
        {DCL_K_COMPARABLE, "<", "__derived_enum_less_than"},
    };
    bool known = judge_named(l, s, l->req->name);
    if (s->in_protocol || !dl_is_operator(l->req)) return known;
    for (size_t i = 0; i < sizeof derived / sizeof derived[0]; i++) {
        if (!sv_eq_cstr(l->req->name, derived[i].req) || !dcl_is_known(l->cx, l->conf->proto, derived[i].proto)) continue;
        known &= judge_named(l, s, sv_from_cstr(derived[i].name));
    }
    return known;
}

/* True: `want` is not what is written, whatever the names in it mean. */
static bool is_other_type(OneCx *cx, const AstType *written, const Ty *want) {
    written = dcl_plain_type(written);
    want = dl_without_self(want);
    if (!written || !ty_known(want) || want->kind == TY_ASSOC || want->kind == TY_OPAQUE ||
        want->kind == TY_PARAM || want->kind == TY_EXIST || want->kind == TY_SELF) return false;
    if (written->kind == TYPE_METATYPE) return want->kind != TY_METATYPE && want->kind != TY_EXIST_META;
    if (written->kind == TYPE_ARRAY) {
        return want->kind != TY_NOMINAL || !dcl_is_known(cx, want->as.nominal.decl, DCL_K_ARRAY);
    }
    if (written->kind == TYPE_DICT) {
        return want->kind != TY_NOMINAL || !dcl_is_known(cx, want->as.nominal.decl, DCL_K_DICTIONARY);
    }
    if (written->kind == TYPE_TUPLE) {
        return want->kind != TY_TUPLE || want->as.tuple.count != written->as.tuple.elem_count;
    }
    if (written->kind == TYPE_FUNC) return want->kind != TY_FUNC;
    if (written->kind != TYPE_OPTIONAL) return false;
    const Ty *wrapped = ty_wrapped(cx, want);
    return !wrapped || is_other_type(cx, written->as.unary.inner, wrapped);
}

/* A function with a type that we do not have can still be known not to fit. */
static bool takes_other_types(const Look *l, const Dcl *m) {
    if (!m->ast || m->ast->kind != DECL_FUNC || l->type->kind != TY_FUNC || ty_known(dcl_type(l->cx, m))) return false;
    const uint32_t count = l->type->as.func.param_count;
    if (m->ast->as.func_decl.param_count != count) return true;
    for (uint32_t i = 0; i < count; i++) {
        if (is_other_type(l->cx, m->ast->as.func_decl.params[i].type, l->type->as.func.params[i].type)) return true;
    }
    return false;
}

/* Operators outside types, across this module, its imports and the standard library. */
static void judge_globals(Look *l) {
    const DclRec *where = dcl_rec(l->conf->where);
    DclVec found = {0};
    l->open_outside = !dcl_lookup_top_operators(l->cx, where->in, l->req->name, &found);
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        bool known = true;
        if ((l->only_public && d->access < DCL_PUBLIC) || is_out_of_reach(l->cx, l->conf, d)) continue;
        if (d->kind != DCL_FUNC || takes_other_types(l, d)) continue;
        if (same_shape(l->cx, l->req, d, &known) && in_sight(l->conf, d)) judge(l, d, NULL);
        if (!known) mark_open_candidate(l, NULL, d, NULL);
    }
}

/* ---- Choosing ---- */

/* Do both take the same things? What they give back and which effects they have is not looked at. */
static bool takes_the_same(OneCx *cx, const Ty *a, const Ty *b) {
    if (a->kind != TY_FUNC || b->kind != TY_FUNC) return same_type(cx, a, b, false);
    if (a->as.func.param_count != b->as.func.param_count) return false;
    for (uint32_t i = 0; i < a->as.func.param_count; i++) {
        if (!same_type(cx, a->as.func.params[i].type, b->as.func.params[i].type, false)) return false;
    }
    return true;
}

/* Like `bind`, also noting when an unbound parameter sits inside a dependent or unknown type rather than a
 * structural mismatch (e.g. `Box<T>` against `U`), so `as_special` can return TY_NO instead of TY_CANNOT_TELL. */
static void bind_special(const GenSig *sig, const Ty **types, const Ty *pattern, const Ty *t, bool *unsure) {
    if (!pattern || !t) return;
    pattern = dl_without_self(pattern);
    t = dl_without_self(t);
    if (!ty_known(pattern) || !ty_known(t)) { *unsure = true; return; }
    if (!(pattern->flags & (TY_HAS_PARAM | TY_HAS_PACK))) return;
    if (pattern->kind == TY_PARAM) {
        const uint32_t at = dl_param_index(sig, pattern->as.param.depth, pattern->as.param.index);
        if (at != UINT32_MAX && !types[at]) types[at] = t;
        return;
    }
    if (pattern->kind == TY_ASSOC || pattern->kind == TY_OPAQUE) {
        *unsure = true;
        return;
    }
    if (pattern->kind != t->kind) {
        if (pattern->kind == TY_EXIST) *unsure = true;
        return;
    }
    switch (pattern->kind) {
    case TY_EXIST:
        if (pattern->as.exist.proto_count != t->as.exist.proto_count ||
            pattern->as.exist.req_count != t->as.exist.req_count) {
            *unsure = true;
            return;
        }
        for (uint32_t i = 0; i < pattern->as.exist.proto_count; i++) {
            if (pattern->as.exist.protos[i] != t->as.exist.protos[i]) {
                *unsure = true;
                return;
            }
        }
        bind_special(sig, types, pattern->as.exist.superclass, t->as.exist.superclass, unsure);
        for (uint32_t i = 0; i < pattern->as.exist.req_count; i++) {
            bind_special(sig, types, pattern->as.exist.reqs[i].type, t->as.exist.reqs[i].type, unsure);
        }
        return;
    case TY_PACK:
        for (uint32_t i = 0; i < pattern->as.pack.count && i < t->as.pack.count; i++) {
            bind_special(sig, types, pattern->as.pack.elems[i], t->as.pack.elems[i], unsure);
        }
        return;
    case TY_NOMINAL:
        if (pattern->as.nominal.decl != t->as.nominal.decl) return;
        for (uint32_t i = 0; i < pattern->as.nominal.arg_count && i < t->as.nominal.arg_count; i++) {
            bind_special(sig, types, pattern->as.nominal.args[i], t->as.nominal.args[i], unsure);
        }
        return;
    case TY_TUPLE:
        for (uint32_t i = 0; i < pattern->as.tuple.count && i < t->as.tuple.count; i++) {
            bind_special(sig, types, pattern->as.tuple.elems[i].type, t->as.tuple.elems[i].type, unsure);
        }
        return;
    case TY_FUNC:
        for (uint32_t i = 0; i < pattern->as.func.param_count && i < t->as.func.param_count; i++) {
            bind_special(sig, types, pattern->as.func.params[i].type, t->as.func.params[i].type, unsure);
        }
        bind_special(sig, types, pattern->as.func.result, t->as.func.result, unsure);
        bind_special(sig, types, pattern->as.func.thrown, t->as.func.thrown, unsure);
        return;
    case TY_METATYPE:
    case TY_PACK_EXPANSION: bind_special(sig, types, pattern->as.inner, t->as.inner, unsure); return;
    default: *unsure = true; return;
    }
}

/* Can the declaration `a` be used wherever `b` can, going by types and conditions? */
static TyAnswer as_special(OneCx *cx, const Found *a, const Found *b) {
    const uint32_t count = b->sig ? b->sig->param_count : 0;
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, count + 1u);
    const Ty *type_a = dcl_type(cx, a->decl), *type_b_raw = dcl_type(cx, b->decl);
    if (!ty_known(type_a) || !ty_known(type_b_raw)) return TY_CANNOT_TELL;
    type_a = ty_reduce(cx, type_a, a->sig);
    if (!ty_known(type_a)) return TY_CANNOT_TELL;
    bool unsure = false;
    if (count && a->self && b->self) {              /* the type around `a` as `a` itself calls it */
        const Ty *self = a->in_protocol ? ty_param(cx, 0, 0, false) : dl_without_self(dcl_type(cx, ty_decl(a->self)));
        if (b->in_protocol) types[0] = self;
        else if (a->in_protocol) return TY_NO;
        else bind_special(b->sig, types, dl_without_self(dcl_type(cx, ty_decl(b->self))), self, &unsure);
    }
    if (b->sig) bind_special(b->sig, types, type_b_raw, type_a, &unsure);
    for (uint32_t i = 0; i < count; i++) {
        if (!types[i]) return unsure ? TY_CANNOT_TELL : TY_NO;
    }
    const DlPut put = dl_put_into(cx, b->sig, types, a->sig);
    TyAnswer holds = dl_meets_all(&put, b->sig);
    /* Implicit Copyable/Escapable bounds live on GenParam flags rather than GenSig.reqs. */
    for (uint32_t i = 0; holds != TY_NO && b->sig && i < b->sig->param_count; i++) {
        const GenParam *p = &b->sig->params[i];
        if (p->is_pack || p->is_value) continue;
        const Dcl *needed[2] = {
            !p->not_copyable ? dcl_known(cx, DCL_K_COPYABLE) : NULL,
            !p->not_escapable ? dcl_known(cx, DCL_K_ESCAPABLE) : NULL,
        };
        for (int k = 0; k < 2 && holds != TY_NO; k++) {
            if (!needed[k]) continue;
            const TyAnswer one = ty_conforms(cx, types[i], needed[k], a->sig, NULL);
            if (one == TY_NO) holds = TY_NO;
            else if (one == TY_CANNOT_TELL) holds = TY_CANNOT_TELL;
        }
    }
    if (holds != TY_YES || a->decl->kind != b->decl->kind || a->level != b->level) return holds;
    const Ty *type_b = dl_put(&put, type_b_raw);
    if (!type_b) return TY_CANNOT_TELL;
    type_b = ty_reduce(cx, type_b, a->sig);
    if (!ty_known(type_b)) return TY_CANNOT_TELL;
    return takes_the_same(cx, type_a, type_b) ? TY_YES : TY_NO;
}

static bool is_generic_itself(const Found *f) {
    return (f->sig ? f->sig->param_count : 0) > f->outer;
}

/* 1: `a` stands in an extension of a protocol that inherits the one of `b`, whatever the two extensions ask for. */
static int compare_protocols(OneCx *cx, const Dcl *a, const Dcl *b, bool *known) {
    const Dcl *pa = dcl_nominal(cx, a), *pb = dcl_nominal(cx, b);
    if (!pa || !pb || pa == pb) return 0;
    if (dcl_refines(cx, pa, pb, known)) return 1;
    return dcl_refines(cx, pb, pa, known) ? -1 : 0;
}

/* Does the Self of protocol extension `ext_a` satisfy all requirements of protocol extension `ext_b`? */
static TyAnswer proto_ext_as_special(OneCx *cx, const Dcl *ext_a, const Dcl *ext_b) {
    const GenSig *sig_a = NULL, *sig_b = NULL;
    if (!ext_a || !ext_b || !dcl_sig(cx, ext_a, &sig_a) || !dcl_sig(cx, ext_b, &sig_b)) return TY_CANNOT_TELL;
    if (!sig_a || !sig_b || !sig_a->param_count || !sig_b->param_count) return TY_CANNOT_TELL;
    const Ty *self = ty_param(cx, 0, 0, false);
    const DlPut put = dl_put_into(cx, sig_b, &self, sig_a);
    return dl_meets_all(&put, sig_b);
}

/* 1: `a` is the better one, -1: `b`, 0: neither is, or it cannot be told. */
static int compare_found(OneCx *cx, const Found *a, const Found *b) {
    const bool generic_a = is_generic_itself(a), generic_b = is_generic_itself(b);
    if (generic_a != generic_b) return generic_a ? -1 : 1;      /* before all else, even for a default of the protocol */
    if (a->in_protocol != b->in_protocol) return b->in_protocol ? 1 : -1;
    if (a->level != b->level) return a->level < b->level ? 1 : -1;
    /* An extra marker would otherwise make the less exact overload look more specialized. */
    if (a->extra_sendability != b->extra_sendability) return a->extra_sendability ? -1 : 1;
    if (a->in_protocol && b->in_protocol) {
        bool known = true;
        const int refined = compare_protocols(cx, a->decl, b->decl, &known);
        if (refined || !known) return refined;
        const TyAnswer ea = proto_ext_as_special(cx, a->decl->parent, b->decl->parent);
        const TyAnswer eb = proto_ext_as_special(cx, b->decl->parent, a->decl->parent);
        if (ea != TY_CANNOT_TELL && eb != TY_CANNOT_TELL && ea != eb) return ea == TY_YES ? 1 : -1;
    }
    const TyAnswer ab = as_special(cx, a, b), ba = as_special(cx, b, a);
    if (ab == TY_CANNOT_TELL || ba == TY_CANNOT_TELL) return 0;
    if (ab != ba) return ab == TY_YES ? 1 : -1;
    if (ab == TY_NO) return 0;
    if (a->relaxed != b->relaxed) return a->relaxed < b->relaxed ? 1 : -1;
    if (!a->decl->image != !b->decl->image) return (a->decl->image == 0) - (b->decl->image == 0); /* this module hides the others */
    const unsigned ra = module_rank(dcl_rec(a->decl)->mod->name), rb = module_rank(dcl_rec(b->decl)->mod->name);
    return (ra > rb) - (ra < rb);
}

static const Found *choose(const Look *l) {
    for (uint32_t i = 0; i < l->found.count; i++) {
        bool best = true;
        for (uint32_t k = 0; best && k < l->found.count; k++) {
            best = k == i || compare_found(l->cx, &l->found.items[i], &l->found.items[k]) > 0;
        }
        if (best) return &l->found.items[i];
    }
    return NULL;
}

/* No other candidate can win over a member of the type that fits exactly and is not generic itself. */
static bool is_certain(const Found *f) {
    return f->self && !f->in_protocol && !f->level && !f->relaxed && !f->late &&
           f->outer == (f->sig ? f->sig->param_count : 0) && f->decl->parent->kind != DCL_EXTENSION;
}

static bool takes_type(OneCx *cx, const Dcl *func, const Dcl *type) {
    const Ty *t = dcl_type(cx, func);
    for (uint32_t i = 0; ty_is(t, TY_FUNC) && i < t->as.func.param_count; i++) {
        if (ty_decl(t->as.func.params[i].type) == type) return true;
    }
    return false;
}

/* A non-generic member of the type or a superclass beats every protocol extension candidate. */
static bool beats_proto(const Found *f) {
    return !f->in_protocol && !is_generic_itself(f) && !f->late;
}

/* An exact, non-generic, same-module member of the type beats every generic global operator. */
static bool beats_global(const Found *f) {
    return f->self && !f->in_protocol && !f->level && !f->relaxed && !f->late &&
           !is_generic_itself(f) && !f->decl->image;
}

/* An operator of another module loses to one without parameters of its own, unless it is written for these very types;
 * and it cannot name a type of this module. */
static bool beats_outside(const Look *l, const Found *f) {
    if (f->late) return false;
    if (is_generic_itself(f)) return !l->conf->type->image && takes_type(l->cx, f->decl, l->conf->type);
    return !l->conf->type->image || (!f->in_protocol && !f->relaxed);
}

/* `name(label:_:)`, as a declaration is named in full. */
static bool add_full_name(OneCx *cx, const Dcl *d, OneText *out) {
    const DclParam *params;
    uint32_t count;
    one_text_sv(out, d->name);
    if (d->kind == DCL_VAR || d->kind == DCL_ASSOC) return true;
    if (!dcl_params(cx, d, &params, &count)) return false;
    one_text(out, "(");
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].label.len) one_text_sv(out, params[i].label);
        else one_text(out, "_");
        one_text(out, ":");
    }
    one_text(out, ")");
    return true;
}

/* ---- @_implements(P, name) ---- */

static StrView trimmed(StrView s) {
    while (s.len && s.ptr[0] == ' ') s = (StrView){s.ptr + 1, s.len - 1u};
    while (s.len && s.ptr[s.len - 1u] == ' ') s.len--;
    return s;
}

static bool implements(OneCx *cx, const Dcl *m, const Dcl *req) {
    const AstAttr *a = NULL;
    for (uint32_t i = 0; m->ast && i < m->ast->attrs.count; i++) {
        if (sv_eq_cstr(m->ast->attrs.items[i].name, "@_implements")) a = &m->ast->attrs.items[i];
    }
    StrView args = a ? a->raw_args : (StrView){0};
    if (args.len >= 2 && args.ptr[0] == '(') args = (StrView){args.ptr + 1, args.len - 2u};
    const char *comma = args.len ? memchr(args.ptr, ',', args.len) : NULL;
    if (!comma) return false;
    const uint32_t at = (uint32_t)(comma - args.ptr);
    StrView proto = trimmed((StrView){args.ptr, at});
    const StrView name = trimmed((StrView){comma + 1, args.len - at - 1u});
    for (uint32_t i = proto.len; i > 0; i--) {                      /* the last part of `M.P` or `M::P` */
        if (proto.ptr[i - 1u] != '.' && proto.ptr[i - 1u] != ':') continue;
        proto = (StrView){proto.ptr + i, proto.len - i};
        break;
    }
    OneText full = {.arena = cx->arena};
    return add_full_name(cx, req, &full) && sv_eq(proto, req->parent->name) && sv_eq(name, (StrView){full.items, full.count});
}

/* Type witnesses can be needed to form a generic signature before value members are entered.
 * Keep that list separate so a later value lookup still sees all the marked members. */
static bool marked_members(OneCx *cx, const Dcl *type, bool types_only, DclList *out) {
    DlCell *c = dl_cell(cx, type, types_only ? DL_IMPLEMENTS_TYPES : DL_IMPLEMENTS);
    if (dl_open(cx, c)) {
        DlVec places = {0}, marked = {0};
        DclList list;
        bool known = dcl_extensions(cx, type, &list);
        if (!type->image) *ONE_PUSH(cx->arena, &places) = type;
        for (uint32_t i = 0; i < list.count; i++) *ONE_PUSH(cx->arena, &places) = list.items[i];
        for (uint32_t i = 0; known && i < places.count; i++) {
            known = types_only ? dcl_member_types(cx, places.items[i], &list) : dcl_members(cx, places.items[i], &list);
            for (uint32_t k = 0; known && k < list.count; k++) {
                if (dl_has_attr(list.items[k], "@_implements")) *ONE_PUSH(dl_arena(cx), &marked) = list.items[k];
            }
        }
        dl_close(cx, c, known, marked.items, marked.count);
    }
    *out = (DclList){c->items, c->count};
    return c->state == DL_KNOWN;
}

/* ---- Functions, inits and properties ---- */

static bool start_look(Look *l) {
    OneCx *cx = l->cx;
    const GenSig *of_proto, *of_req;
    const Ty *const *types;
    if (!l->self) l->self = dl_conf_self(cx, l->conf);
    l->system = system_of_calls(cx, l->conf, l->req);
    if (!l->self || !dcl_sig(cx, l->conf->proto, &of_proto) || !dcl_sig(cx, l->req, &of_req)) return false;
    if (!dl_extend_sig(cx, l->conf->sig, of_req, of_proto, &l->self, 1, &l->sig, &types)) return false;
    const DlPut put = dl_put_into(cx, of_req, types, l->sig);
    l->type = dl_put(&put, dcl_type(cx, l->req));
    return l->type != NULL;
}

static bool answer_with(const Look *l, const Found *f, DclWitness *out) {
    *out = (DclWitness){.decl = f->decl, .sig = l->sig, .is_default = f->in_protocol};
    if (f->sig) out->subs = ty_substs(l->cx, f->sig, f->types, l->sig);
    return !f->sig || out->subs;
}

/* As a witness is found for a type of which no more is known than that it conforms. */
static bool look_for_default(OneCx *cx, const Dcl *req, bool *out, DclWitness *witness) {
    DclConf self = {.type = req->parent, .proto = req->parent, .where = req->parent};
    Look l = {.cx = cx, .conf = &self, .req = req, .self = ty_param(cx, 0, 0, false), .only_public = true};
    DclList closure;
    *out = false;
    if (!dcl_sig(cx, self.proto, &self.sig) || !start_look(&l) || !dl_closure(cx, self.proto, &closure)) return false;
    for (uint32_t i = 0; i < closure.count; i++) {
        const Source s = {closure.items[i], l.self, 0, true};
        l.open_proto |= !judge_named(&l, &s, req->name);
    }
    if (dl_is_operator(req)) judge_globals(&l);
    drop_late(&l);
    const Found *f = choose(&l);
    *out = f && !f->late;
    return !l.open && !l.open_proto && (*out || !l.open_outside) && (!witness || !*out || answer_with(&l, f, witness));
}

bool dl_has_default(OneCx *cx, const Dcl *req, bool *out) {
    return look_for_default(cx, req, out, NULL);
}

/* Importing gave it to a C type. No library has it: each module that needs it chooses the witnesses again. */
static bool is_from_header(OneCx *cx, const DclConf *conf) {
    return conf->where == conf->type && dcl_foreign(cx, conf->type);
}

/* As the stock compiler words it. */
static bool say_late(const Look *l) {
    OneCx *cx = l->cx;
    const uint32_t v = l->system, minor = v >> 8 & 255, patch = v & 255;
    OneText name = {.arena = cx->arena};
    const char *part = minor || patch || v == cx->options->min_os ? one_printf(cx->arena, ".%u", minor) : "";
    if (patch) part = one_printf(cx->arena, "%s.%u", part, patch);
    if (dl_is_operator(l->req)) one_text_sv(&name, l->req->name);
    else if (!add_full_name(cx, l->req, &name)) return dcl_unknown(cx, l->req, "what satisfies it needs a newer system");
    return dcl_unknown(cx, l->req, "protocol '%.*s' requires '%.*s' to be available in %s %u%s and newer",
                       (int)l->req->parent->name.len, l->req->parent->name.ptr, (int)name.count, name.items,
                       dcl_system_name(cx), v >> 16, part);
}

/* What the types and protocols around a conformance offer. */
static const Found *look_around(Look *l) {
    Sources sources = {0};
    l->open = !class_sources(l->cx, l->self, l->conf->sig, &sources);
    l->open_proto |= !protocol_sources(l->cx, l->conf, l->self, &sources);
    for (uint32_t i = 0; i < sources.count; i++) {
        if (!judge_source(l, &sources.items[i])) mark_open(l, &sources.items[i]);
    }
    if (dl_is_operator(l->req)) judge_globals(l);
    drop_late(l);
    return choose(l);
}

/* A transported type is subject to the serialization protocols at the point of use. Ask the
 * ordinary witness matcher with those requirements, without changing the protocol's ABI. */
const Dcl *dcl_bounded_witness(OneCx *cx, const DclConf *conf, const Dcl *req, const Ty *bounds) {
    Look l = {.cx = cx, .conf = conf, .req = req};
    if (!start_look(&l)) return NULL;
    if (!bounds) {
        const Found *plain = look_around(&l);
        return plain && !plain->late ? plain->decl : NULL;
    }
    if (!ty_is(bounds, TY_EXIST) || !bounds->as.exist.proto_count || bounds->as.exist.superclass ||
        bounds->as.exist.req_count) return NULL;
    const GenSig *sig = l.sig;
    if (!sig || sig->depth_count <= (conf->sig ? conf->sig->depth_count : 0)) return NULL;
    const uint32_t depth = sig->depth_count - 1;
    if (!sig->depth_counts[depth]) return NULL;
    const Ty *param = ty_param(cx, depth, sig->depth_counts[depth] - 1, false);
    const uint32_t count = sig->req_count + bounds->as.exist.proto_count;
    GenReq *all = ONE_NEW_N(cx->arena, GenReq, count);
    if (sig->req_count) memcpy(all, sig->reqs, sig->req_count * sizeof(*all));
    for (uint32_t i = 0; i < bounds->as.exist.proto_count; i++) {
        all[sig->req_count + i] = (GenReq){.kind = GEN_CONFORMS, .subject = param, .proto = bounds->as.exist.protos[i]};
    }
    l.sig = ty_sig(cx, sig->depth_counts, sig->depth_count, sig->params, all, count);
    const Found *f = l.sig ? look_around(&l) : NULL;
    return f && !f->late ? f->decl : NULL;
}

/* *late: the only member that fits, if that needs a newer system than the requirement. */
static bool find_value(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out, const Dcl **late) {
    Look l = {.cx = cx, .conf = conf, .req = req};
    if (!start_look(&l)) return dcl_unknown(cx, req, "its type is not known for the conforming type");
    if (!conf->where->image) {
        DclList marked;
        if (!marked_members(cx, conf->type, false, &marked)) {
            return dcl_unknown(cx, req, "not all members of the type are known: %s", dcl_why(cx, conf->type));
        }
        for (uint32_t i = 0; i < marked.count; i++) {
            const Source own = {conf->type, l.self, 0, false};
            if (implements(cx, marked.items[i], req)) judge(&l, marked.items[i], &own);
        }
        drop_late(&l);
        if (l.found.count == 1 && l.found.items[0].late) {
            *late = l.found.items[0].decl;
            return say_late(&l);
        }
        if (l.found.count) return l.found.count == 1 && answer_with(&l, &l.found.items[0], out);
    }
    const Found *f = look_around(&l);
    if (!f && !l.found.count && !l.open && !l.open_proto && (req->flags & DCL_F_OPTIONAL)) {
        *out = (DclWitness){0};
        return true;
    }
    if (!f || (l.open && !is_certain(f)) || (l.open_proto && !beats_proto(f)) ||
        (l.open_global && !beats_global(f)) || (l.open_outside && !beats_outside(&l, f))) {
        const char *what = (l.open || l.open_proto || l.open_global) ? "one of them cannot be judged" : l.open_outside ? "other modules may have more" : "none is the best";
        return dcl_unknown(cx, req, "which member satisfies %.*s.%.*s of type %s is not known: %u fit, %s",
                           (int)req->parent->name.len, req->parent->name.ptr, (int)req->name.len, req->name.ptr, ty_str(cx, l.type), l.found.count,
                           what);
    }
    if (f->late) {
        *late = f->decl;
        return say_late(&l);
    }
    if (f->in_protocol && dcl_from_image(conf->where) && !is_from_header(cx, conf))
        return dcl_unknown(cx, req, "its module chose the default for it");
    return answer_with(&l, f, out);
}

/* Members that would fit if their labels were those of the requirement. */
static void judge_relabelled(Look *l, const Source *s) {
    DclList found;
    if (s->in_protocol || dl_is_operator(l->req) || (l->req->kind != DCL_FUNC && l->req->kind != DCL_INIT && l->req->kind != DCL_SUBSCRIPT)) return;
    if (!dcl_lookup(l->cx, s->owner, l->req->name, &found)) return;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *m = found.items[i];
        if (m->kind == l->req->kind && !((m->flags ^ l->req->flags) & DCL_F_STATIC) && has_other_labels(l->req, m) && in_sight(l->conf, m)) judge(l, m, s);
    }
}

/* Through the property. The coroutine and the getter stand in for each other. */
static bool select_accessor(OneCx *cx, const Dcl *req, DclWitness *out) {
    if (!out->decl || out->decl->kind == DCL_CASE) return true;
    const Dcl *a = dcl_accessor(cx, out->decl, req->acc);
    if (!a && (req->acc == DCL_READ || req->acc == DCL_BORROW)) a = dcl_accessor(cx, out->decl, DCL_GET);
    if (!a && (req->acc == DCL_GET || req->acc == DCL_READ)) a = dcl_accessor(cx, out->decl, DCL_BORROW);
    if (!a && req->acc == DCL_GET) a = dcl_accessor(cx, out->decl, DCL_READ);
    out->decl = a;
    return a || dcl_unknown(cx, req, "the property that satisfies it has no such accessor");
}

static bool find_accessor(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out) {
    if (!dcl_witness(cx, conf, req->parent, out)) return dcl_unknown(cx, req, "%s", dcl_why(cx, req->parent));
    return select_accessor(cx, req, out);
}

bool dcl_default_witness(OneCx *cx, const Dcl *req, DclWitness *out) {
    bool found;
    *out = (DclWitness){0};
    if (!look_for_default(cx, dl_storage_of(req), &found, out) || !found) return false;
    return req->kind != DCL_ACCESSOR || select_accessor(cx, req, out);
}

/* ---- Associated types ---- */

typedef struct Type {
    const Dcl *decl;                /* that states it, NULL: nobody does */
    const Ty *type;                 /* under the signature of the conformance */
    const Substs *subs;
} Type;

typedef struct Assoc {
    OneCx *cx;
    const DclConf *conf;
    const Dcl *assoc;
    const Ty *self;
    Sources classes, protocols;
    bool open;
    bool stated;                    /* by a declaration, or by an argument in the clause of the conformance */
    bool unsure;                    /* a member that may say what it is has a type that is not known */
    bool none;                      /* every place was looked at, and nothing says what it is */
    bool diagnosing;                /* check an earlier failure only when asked why this one failed */
    Type answer;
} Assoc;

/* A type in terms of the parameters of the protocol, for the conforming type. */
static const Ty *for_self(const Assoc *a, const GenSig *sig, const Ty *t) {
    const DlPut put = dl_put_into(a->cx, sig, &a->self, a->conf->sig);
    return dl_put(&put, t);
}

static bool is_assoc_of_self(const Ty *t, StrView name) {
    return t->kind == TY_ASSOC && t->as.assoc.base->kind == TY_PARAM && !t->as.assoc.base->as.param.depth &&
           sv_eq(t->as.assoc.assoc->name, name);
}

static bool names_a_type(const Dcl *d) {
    return d->kind == DCL_TYPEALIAS || dcl_is_type(d);
}

/* The member types and aliases of one source among `found`. */
static bool take_types(Assoc *a, const Source *s, DclList found, bool include_inferred) {
    OneCx *cx = a->cx;
    const Ty *seen = NULL;
    int seen_rank = -1;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        const GenSig *sig, *around;
        if (!names_a_type(d) || !in_sight(a->conf, d)) continue;
        /* A cached implicit alias can belong to a later conformance. Look up
         * these aliases in declaration order, independent of query order. */
        if (!include_inferred && d->kind == DCL_TYPEALIAS && (d->flags & DCL_F_IMPLICIT) && !d->ast && !d->image) continue;
        if (!dcl_sig(cx, d, &sig) || !dcl_sig(cx, d->parent, &around)) return false;
        if (sig != around) continue;                                /* generic itself */
        const int rank = d->parent == a->conf->where ? 2
                       : dcl_rec(d)->in == dcl_rec(a->conf->where)->in ? 1 : 0;
        if (rank < seen_rank) continue;
        const Ty *const *args = s->in_protocol ? &s->self : s->self->as.nominal.args;
        const DlPut put = dl_put_into(cx, sig, args, a->conf->sig);
        const TyAnswer holds = dl_meets_all(&put, sig);
        if (holds == TY_NO) continue;
        const Ty *t = holds == TY_YES ? dl_put(&put, dcl_type(cx, d)) : NULL;
        if (!t || (rank == seen_rank && seen && seen != t)) return false;
        if (rank == seen_rank && seen) continue;
        seen = t;
        seen_rank = rank;
        a->answer = (Type){.decl = d, .type = t};
        if (sig && !(a->answer.subs = ty_substs(cx, sig, args, a->conf->sig))) return false;
    }
    return true;
}

static bool take_stated(Assoc *a, const Source *s) {
    DclList found;
    const bool known = dcl_lookup(a->cx, s->owner, a->assoc->name, &found);
    if (!known) {
        DlVec local = {0};
        if (s->owner == a->conf->type && a->conf->where) {
            for (uint32_t i = 0; i < found.count; i++) {
                if (found.items[i]->parent == a->conf->where) *ONE_PUSH(a->cx->scratch, &local) = found.items[i];
            }
        }
        return local.count && take_types(a, s, (DclList){local.items, local.count}, false) && a->answer.type;
    }
    if (!found.count && s->owner == a->conf->type) (void)where_members_named(a->cx, a->conf, a->assoc->name, &found);
    return take_types(a, s, found, false);
}

/* `@_implements(P, A) typealias X = T`. An interface writes one, by the name `__P_A`, for each type that a conformance
 * has and that no member of the type names. */
static bool take_marked(Assoc *a) {
    OneCx *cx = a->cx;
    const Dcl *proto = a->assoc->parent;
    const Source own = {a->conf->type, a->self, 0, false};
    DclList all;
    DlVec fit = {0};
    if (dcl_from_image(a->conf->where)) {
        OneText name = {.arena = cx->arena};
        one_text(&name, "__%.*s_%.*s", (int)proto->name.len, proto->name.ptr, (int)a->assoc->name.len, a->assoc->name.ptr);
        const StrView want = {name.items, name.count};
        if (!dcl_lookup(cx, a->conf->type, want, &all)) return false;
        if (!all.count) (void)where_members_named(cx, a->conf, want, &all);
    } else if (!marked_members(cx, a->conf->type, true, &all)) {
        return false;
    }
    for (uint32_t i = 0; i < all.count; i++) {
        if (names_a_type(all.items[i]) && implements(cx, all.items[i], a->assoc)) *ONE_PUSH(cx->arena, &fit) = all.items[i];
    }
    return take_types(a, &own, (DclList){fit.items, fit.count}, false);
}

bool dcl_has_raw_type(OneCx *cx, const Dcl *type, bool *out) {
    const DlHeritage *h = type->kind == DCL_ENUM ? dl_heritage(cx, type) : NULL;
    *out = h && h->first_type;
    return h || type->kind != DCL_ENUM;
}

bool dcl_raw_type(OneCx *cx, const Dcl *type, const Ty **out) {
    const DlHeritage *h = type->kind == DCL_ENUM ? dl_heritage(cx, type) : NULL;
    *out = h ? h->first_type : NULL;
    return h || type->kind != DCL_ENUM;
}

/* What the clause of `place` says of the wanted type: `struct S: P<Int>`. *type stays NULL if nothing. With `other` only
 * what is said of an associated type that merely has the same name. */
static bool argument_in(const Assoc *a, const Dcl *place, const Ty *self, const Dcl *other, const Ty **type) {
    OneCx *cx = a->cx;
    const DlHeritage *h = place->image ? NULL : dl_heritage(cx, place);
    if (!h) return place->image != 0;
    for (uint32_t i = 0; i < h->reqs.count; i++) {
        const GenReq *r = &h->reqs.items[i];
        const GenSig *sig;
        if (r->kind != GEN_SAME_TYPE || !is_assoc_of_self(r->subject, a->assoc->name)) continue;
        if (r->subject->as.assoc.assoc == other) continue;
        if (!dcl_sig(cx, place, &sig)) return false;
        const DlPut put = dl_put_into(cx, sig, self->as.nominal.args, a->conf->sig);
        const TyAnswer holds = dl_meets_all(&put, sig);
        if (holds == TY_NO) continue;
        const Ty *t = holds == TY_YES ? dl_put(&put, r->type) : NULL;
        if (!t || (*type && *type != t)) return false;
        *type = t;
    }
    return true;
}

/* Only the clause that states the conformance counts, whichever of its protocols has the argument. It goes before what
 * members say, and against what is stated it is a mistake. */
static bool take_argument(Assoc *a) {
    const Ty *said = NULL;
    if (!argument_in(a, a->conf->where, a->self, NULL, &said)) return false;
    if (said && a->answer.type && a->answer.type != said) return false;
    if (said) a->answer.type = said;
    a->stated = said || (a->answer.decl && (a->answer.decl->ast || a->answer.decl->image));
    return true;
}

/* An argument in another clause of the type, for a protocol that has nothing to do with this one but an associated type of
 * the same name: whether the stock compiler takes it depends on the order in which it looks at the files. */
static bool is_certain_type(const Assoc *a) {
    bool known;
    if (a->stated || a->conf->where->image) return true;
    const Dcl *root = dl_assoc_named(a->cx, a->conf->proto, a->assoc->name, &known);
    if (!root) return false;
    for (uint32_t i = 0; i < a->classes.count; i++) {
        const Source *s = &a->classes.items[i];
        DclList places;
        if (!dcl_extensions(a->cx, s->owner, &places)) return false;
        for (uint32_t k = 0; k <= places.count; k++) {
            const Dcl *place = k ? places.items[k - 1] : s->owner;
            const Ty *said = NULL;
            if (place == a->conf->where) continue;
            if (!argument_in(a, place, s->self, root, &said)) return false;
            if (said && (said != a->answer.type || place->file != a->conf->where->file)) return false;
        }
    }
    return true;
}

/* An enum with a raw type is converted from and to that type, whatever else has the name. */
static bool take_raw_type(Assoc *a) {
    const Dcl *type = a->conf->type;
    if (type->kind != DCL_ENUM || !type->ast || !dcl_is_known(a->cx, a->conf->proto, DCL_K_RAW_REPRESENTABLE)) return true;
    const DlHeritage *h = dl_heritage(a->cx, type);
    if (h && h->first_type) a->answer.type = h->first_type;
    return h != NULL;
}

static bool take_generic_param(Assoc *a) {
    const GenSig *sig;
    if (!dcl_sig(a->cx, a->conf->type, &sig)) return false;
    for (uint32_t depth = 0, at = 0; sig && depth < sig->depth_count; depth++) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; i++, at++) {
            if (at >= a->self->as.nominal.arg_count) return true;
            if (sv_eq(dcl_generic_name(a->cx, a->conf->type, depth, i), a->assoc->name)) {
                a->answer.type = a->self->as.nominal.args[at];
            }
        }
    }
    return true;
}

static bool mentions(const Ty *t, StrView name) {
    if (!t || !(t->flags & TY_HAS_ASSOC)) return false;
    if (t->kind == TY_ASSOC) return is_assoc_of_self(t, name) || mentions(t->as.assoc.base, name);
    switch (t->kind) {
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) {
            if (mentions(t->as.nominal.args[i], name)) return true;
        }
        return false;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            if (mentions(t->as.tuple.elems[i].type, name)) return true;
        }
        return false;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++) {
            if (mentions(t->as.func.params[i].type, name)) return true;
        }
        return mentions(t->as.func.result, name) || mentions(t->as.func.thrown, name);
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) {
            if (mentions(t->as.pack.elems[i], name)) return true;
        }
        return false;
    case TY_METATYPE:
    case TY_PACK_EXPANSION: return mentions(t->as.inner, name);
    default: return true;                                           /* cannot be looked into */
    }
}

/* ---- What the members of the type say ---- */

/* Compares the type of a requirement with that of a member; *bound is what the wanted associated type stands for. */
static bool read_off(const Assoc *a, const Ty *want, const Ty *have, const Ty **bound) {
    if (!want || !have) return want == have;
    want = dl_without_self(want);
    have = dl_without_self(have);
    if (is_assoc_of_self(want, a->assoc->name)) {
        if (*bound && *bound != have) return false;
        *bound = have;
        return true;
    }
    if (want->kind == TY_PARAM) return want->as.param.depth || have == a->self;
    if (want->kind == TY_ASSOC) {
        const Ty *known = want->as.assoc.base->kind == TY_PARAM && !want->as.assoc.base->as.param.depth
                              ? ty_assoc(a->cx, a->self, want->as.assoc.assoc, a->conf->sig) : NULL;
        return !known || !ty_known(known) || known->kind == TY_ASSOC || known == have;
    }
    if (!(want->flags & (TY_HAS_ASSOC | TY_HAS_PARAM))) return same_type(a->cx, want, have, false);
    if (want->kind != have->kind) return false;
    switch (want->kind) {
    case TY_NOMINAL:
        if (want->as.nominal.decl != have->as.nominal.decl) return false;
        for (uint32_t i = 0; i < want->as.nominal.arg_count; i++) {
            if (!read_off(a, want->as.nominal.args[i], have->as.nominal.args[i], bound)) return false;
        }
        return true;
    case TY_TUPLE:
        if (want->as.tuple.count != have->as.tuple.count) return false;
        for (uint32_t i = 0; i < want->as.tuple.count; i++) {
            if (!read_off(a, want->as.tuple.elems[i].type, have->as.tuple.elems[i].type, bound)) return false;
        }
        return true;
    case TY_FUNC:
        if (want->as.func.param_count != have->as.func.param_count) return false;
        for (uint32_t i = 0; i < want->as.func.param_count; i++) {
            if (!read_off(a, want->as.func.params[i].type, have->as.func.params[i].type, bound)) return false;
        }
        if (want->as.func.thrown && is_assoc_of_self(want->as.func.thrown, a->assoc->name)) {
            const Dcl *never = dcl_known(a->cx, DCL_K_NEVER);
            const Ty *thrown = have->as.func.thrown ? have->as.func.thrown : never ? ty_nominal(a->cx, never, NULL, 0) : NULL;
            if (!thrown || (*bound && *bound != thrown)) return false;
            *bound = thrown;
        }
        return read_off(a, want->as.func.result, have->as.func.result, bound);
    case TY_EXIST:
        if (want->as.exist.proto_count != have->as.exist.proto_count ||
            want->as.exist.req_count != have->as.exist.req_count) return false;
        for (uint32_t i = 0; i < want->as.exist.proto_count; i++) {
            if (want->as.exist.protos[i] != have->as.exist.protos[i]) return false;
        }
        if (!read_off(a, want->as.exist.superclass, have->as.exist.superclass, bound)) return false;
        for (uint32_t i = 0; i < want->as.exist.req_count; i++) {
            if (!read_off(a, want->as.exist.reqs[i].type, have->as.exist.reqs[i].type, bound)) return false;
        }
        return true;
    case TY_PACK:
        if (want->as.pack.count != have->as.pack.count) return false;
        for (uint32_t i = 0; i < want->as.pack.count; i++) {
            if (!read_off(a, want->as.pack.elems[i], have->as.pack.elems[i], bound)) return false;
        }
        return true;
    case TY_METATYPE:
    case TY_PACK_EXPANSION: return read_off(a, want->as.inner, have->as.inner, bound);
    default: return true;
    }
}

typedef ONE_VEC(const Ty *) Types;

static void add_type(OneCx *cx, Types *v, const Ty *t) {
    for (uint32_t i = 0; i < v->count; i++) {
        if (v->items[i] == t) return;
    }
    *ONE_PUSH(cx->arena, v) = t;
}

static const Ty *with_candidate(const Assoc *a, const DlPut *put, const Ty *candidate, const Ty *t) {
    if (!t) return NULL;
    if (is_assoc_of_self(t, a->assoc->name)) return candidate;
    if (t->kind == TY_ASSOC && is_assoc_of_self(t->as.assoc.base, a->assoc->name))
        return ty_assoc(a->cx, candidate, t->as.assoc.assoc, a->conf->sig);
    if (mentions(t, a->assoc->name)) return NULL;
    return dl_put(put, t);
}

static bool mentions_assoc_root(const Assoc *a, const Ty *t) {
    return t && (is_assoc_of_self(t, a->assoc->name) ||
                 (t->kind == TY_ASSOC && is_assoc_of_self(t->as.assoc.base, a->assoc->name)));
}

/* Check whether a candidate witness satisfies direct protocol requirements on Self.<Assoc>,
 * including same-type constraints rooted at Self.<Assoc> (e.g. Index == Indices.Element). */
static bool is_allowed(const Assoc *a, const Ty *t) {
    for (uint32_t i = 0; i < a->protocols.count; i++) {
        const Dcl *p = a->protocols.items[i].owner;
        const GenReq *reqs;
        const GenSig *sig;
        uint32_t count;
        if (!dcl_proto_reqs(a->cx, p, &reqs, &count)) continue;
        for (uint32_t k = 0; k < count; k++) {
            const Conf *c;
            if (reqs[k].kind == GEN_CONFORMS && is_assoc_of_self(reqs[k].subject, a->assoc->name) &&
                ty_conforms(a->cx, t, reqs[k].proto, a->conf->sig, &c) == TY_NO) {
                return false;
            }
        }
        if (!dcl_sig(a->cx, p, &sig) || !sig || sig->param_count != 1) continue;
        const DlPut put = dl_put_into(a->cx, sig, &a->self, a->conf->sig);
        for (uint32_t k = 0; k < count; k++) {
            const GenReq *r = &reqs[k];
            if (r->kind != GEN_SAME_TYPE || !r->subject || !r->type) continue;
            /* Only check constraints where both sides are rooted at Self.<Assoc>, so we never
             * prematurely resolve and cache a sibling associated type (e.g. AsyncSequence.Failure). */
            if (!mentions_assoc_root(a, r->subject) || !mentions_assoc_root(a, r->type)) continue;
            const Ty *lhs = with_candidate(a, &put, t, r->subject);
            const Ty *rhs = with_candidate(a, &put, t, r->type);
            if (!lhs || !rhs || !ty_known(lhs) || !ty_known(rhs)) continue;
            if (lhs->kind == TY_ASSOC || rhs->kind == TY_ASSOC ||
                lhs->kind == TY_PARAM || rhs->kind == TY_PARAM) continue;
            if (dl_without_self(lhs) != dl_without_self(rhs)) return false;
        }
    }
    return true;
}

static bool member_effects_fit(OneCx *cx, const DclConf *conf, const Dcl *req, const Dcl *m,
                               const Ty *want, const Ty *have) {
    if ((m->flags & DCL_F_MUTATING) && !(req->flags & DCL_F_MUTATING) && !dl_is_class(conf->type)) return false;
    if (req->kind == DCL_INIT) {
        const bool iuo_init = (m->flags & DCL_F_IUO) && !(req->flags & DCL_F_OBJC);
        if ((m->flags & DCL_F_FAILABLE) && !iuo_init && !(req->flags & DCL_F_FAILABLE)) return false;
    }
    if (dl_is_storage(req) && m->kind != DCL_CASE && (getter_effects(cx, m) & ~getter_effects(cx, req))) return false;
    if (want && have && want->kind == TY_FUNC && have->kind == TY_FUNC) {
        if (have->as.func.async && !want->as.func.async) return false;
        if (have->as.func.thrown && !want->as.func.thrown) return false;
    }
    return true;
}

static void read_member(Assoc *a, const Dcl *req, const Dcl *m, const Source *s, Types *out) {
    OneCx *cx = a->cx;
    const GenSig *sig;
    const Ty *bound = NULL;
    bool known = true;
    if (!same_shape(cx, req, m, &known) || !in_sight(a->conf, m) || !dcl_sig(cx, m, &sig)) {
        a->unsure |= !known;
        return;
    }
    const uint32_t outer = s->self->as.nominal.arg_count;
    const bool own_gen = sig && sig->param_count > outer;
    const Ty *const *args = s->self->as.nominal.args;
    uint32_t outer_depths = 0;
    if (own_gen) {
        const Ty **all = ONE_NEW_N(cx->arena, const Ty *, sig->param_count);
        for (uint32_t i = 0; i < outer; i++) all[i] = s->self->as.nominal.args[i];
        for (uint32_t d = 0, at = 0; d < sig->depth_count; d++) {
            if (at < outer) outer_depths = d + 1;
            for (uint32_t i = 0; i < sig->depth_counts[d]; i++, at++) {
                if (at >= outer) all[at] = ty_param(cx, d, i, sig->params[at].is_pack);
            }
        }
        args = all;
    }
    const DlPut put = dl_put_into(cx, sig, args, a->conf->sig);
    if (!own_gen) {
        if (dl_meets_all(&put, sig) != TY_YES) return;
    } else {
        for (uint32_t i = 0; i < sig->req_count; i++) {
            const GenReq *r = &sig->reqs[i];
            if (ty_has_param_from(r->subject, outer_depths) || ty_has_param_from(r->type, outer_depths)) continue;
            if (dl_meets(&put, r) != TY_YES) return;
        }
    }
    const Ty *want = dcl_type(cx, req);
    const Ty *have = dl_put(&put, dcl_type(cx, m));
    if (have && m->kind == DCL_CASE && req->kind == DCL_VAR && have->kind == TY_FUNC) have = have->as.func.result;
    const uint32_t conf_depths = a->conf->sig ? a->conf->sig->depth_count : 0;
    if (have && member_effects_fit(cx, a->conf, req, m, want, have) && read_off(a, want, have, &bound) && bound &&
        (!own_gen || !ty_has_param_from(bound, conf_depths)) && is_allowed(a, bound)) add_type(cx, out, bound);
}

/* What answers it can say what an associated type is. Measured: what answers an operator never does. */
static bool tells_types(const Dcl *req) {
    return (req->kind == DCL_FUNC && !dl_is_operator(req)) || req->kind == DCL_INIT || dl_is_storage(req);
}

/* A requirement on an inherited type can infer its witness only where the
 * conformance that owns that type is being checked. Another extension may
 * apply to a smaller (or disjoint) set of specializations. */
static bool same_clause(Assoc *a, const Dcl *proto) {
    if (!proto || proto->kind != DCL_PROTOCOL) return false;
    if (proto == a->conf->proto) return true;
    const DclConf *other;
    if (!dcl_find_conformance(a->cx, a->conf->type, proto, &other)) {
        a->open = true;
        return false;
    }
    if (!other) return false;
    if (other->where == a->conf->where) return true;
    /* An unconditional redundant conformance to an inherited protocol must not
     * keep the refining conformance from reading inherited requirements. */
    if (!a->conf->conditional && !other->conditional) {
        bool known = true;
        if (dcl_refines(a->cx, a->conf->proto, proto, &known) ||
            dcl_refines(a->cx, proto, a->conf->proto, &known)) return true;
        if (!known) a->open = true;
    }
    return false;
}

/* Conformance records start with the nominal declaration, even when an
 * extension precedes it in the source. Within a clause they are in order. */
static bool earlier_clause(const Dcl *at, const Dcl *here, bool passed) {
    if (at == here) return !passed;
    if (at->file != here->file) return at->file < here->file;
    return at->loc.offset < here->loc.offset;
}

/* An earlier conformance can already have supplied an implicit typealias.
 * Project its actual witness under the current constraints, never its rules. */
static bool take_earlier_witness(Assoc *a, const Source *s) {
    const DclConf *const *all;
    uint32_t count;
    if (!dcl_conformances(a->cx, s->owner, &all, &count)) return false;
    const Dcl *here = a->conf->where;
    bool passed = false;
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *other = all[i];
        const Dcl *at = other->where;
        passed |= other == a->conf;
        if (other->unavailable || at->image) continue;
        if (!s->level && !earlier_clause(at, here, passed)) continue;
        bool known = true;
        const Dcl *assoc = dl_assoc_named(a->cx, other->proto, a->assoc->name, &known);
        if (!known) return false;
        if (!assoc || assoc == a->assoc || assoc->parent != other->proto) continue;
        const Conf *c;
        const TyAnswer applies = ty_conforms(a->cx, s->self, other->proto, a->conf->sig, &c);
        if (applies == TY_CANNOT_TELL) return false;
        if (applies != TY_YES) continue;
        DclWitness witness;
        if (!dcl_witness(a->cx, other, assoc, &witness)) {
            if (at == here && !a->diagnosing) continue;
            const Dcl *unused;
            a->none = a->diagnosing && dcl_lacks_witness(a->cx, other, assoc, &unused);
            return false;
        }
        const Dcl *alias = witness.decl;
        if (!alias || alias->parent != at || alias->kind != DCL_TYPEALIAS || !(alias->flags & DCL_F_IMPLICIT) ||
            !sv_eq(alias->name, a->assoc->name)) continue;
        const Ty *seen = a->answer.type;
        if (!take_types(a, s, (DclList){&alias, 1}, true) || (seen && a->answer.type != seen)) return false;
    }
    return true;
}

/* Each requirement that mentions the type leaves some possibilities; together they have to leave one. */
static bool infer_from_members(Assoc *a) {
    OneCx *cx = a->cx;
    Types left = {0};
    for (uint32_t i = 0; i < a->protocols.count; i++) {
        DclList reqs;
        if (!dcl_members(cx, a->protocols.items[i].owner, &reqs)) return false;
        for (uint32_t k = 0; k < reqs.count; k++) {
            const Dcl *req = reqs.items[k];
            Types here = {0}, both = {0};
            if (!tells_types(req) || !mentions(dcl_type(cx, req), a->assoc->name)) continue;
            if (!same_clause(a, req->parent)) continue;
            bool known = true;
            if (dl_assoc_named(cx, req->parent, a->assoc->name, &known) != a->assoc) {
                if (!known) return false;
                continue;
            }
            for (uint32_t c = 0; c < a->classes.count && !here.count; c++) {
                DclList found;
                if (!dcl_lookup(cx, a->classes.items[c].owner, req->name, &found)) return false;
                for (uint32_t m = 0; m < found.count; m++) {
                    a->unsure |= !ty_known(dcl_type(cx, found.items[m]));
                    read_member(a, req, found.items[m], &a->classes.items[c], &here);
                }
            }
            for (uint32_t x = 0; x < here.count; x++) {
                bool in_left = !left.count;
                for (uint32_t y = 0; y < left.count; y++) in_left |= left.items[y] == here.items[x];
                if (in_left) *ONE_PUSH(cx->arena, &both) = here.items[x];
            }
            if (here.count && !both.count) return false;
            if (here.count) left = both;
        }
    }
    if (left.count == 1) a->answer.type = left.items[0];
    return left.count <= 1;
}

/* ---- What requirements and extensions of protocols say ---- */

static void take_same_type(Assoc *a) {
    for (uint32_t i = 0; i < a->protocols.count && !a->answer.type; i++) {
        const Dcl *p = a->protocols.items[i].owner;
        const GenReq *reqs;
        const GenSig *sig;
        uint32_t count;
        if (!dcl_proto_reqs(a->cx, p, &reqs, &count) || !dcl_sig(a->cx, p, &sig)) {
            a->open = true;
            continue;
        }
        for (uint32_t k = 0; k < count && !a->answer.type; k++) {
            if (reqs[k].kind != GEN_SAME_TYPE) continue;
            const bool left = is_assoc_of_self(reqs[k].subject, a->assoc->name);
            if (!left && !is_assoc_of_self(reqs[k].type, a->assoc->name)) continue;
            if (!same_clause(a, p)) continue;
            /* The conforming type itself is a valid witness, as in Output == Self. */
            a->answer.type = for_self(a, sig, left ? reqs[k].type : reqs[k].subject);
        }
    }
}

/* The type that the extension around `m` asks for, if everything else that it asks for holds. */
static const Ty *asked_by(Assoc *a, const GenSig *sig, const Ty *const *args, bool own_gen) {
    const Ty *asked = NULL;
    const DlPut put = dl_put_into(a->cx, sig, args, a->conf->sig);
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (own_gen && (ty_has_param_from(r->subject, 1) || ty_has_param_from(r->type, 1))) continue;
        const bool same = r->kind == GEN_SAME_TYPE;
        if (same && is_assoc_of_self(r->subject, a->assoc->name)) asked = dl_put(&put, r->type);
        else if (same && is_assoc_of_self(r->type, a->assoc->name)) asked = dl_put(&put, r->subject);
        else if (!mentions(r->subject, a->assoc->name) && !mentions(r->type, a->assoc->name)) {
            const TyAnswer ans = dl_meets(&put, r);
            if (ans == TY_CANNOT_TELL) {
                a->open = true;
                return NULL;
            }
            if (ans != TY_YES) return NULL;
        }
    }
    const uint32_t conf_depths = a->conf->sig ? a->conf->sig->depth_count : 0;
    return asked && (!own_gen || !ty_has_param_from(asked, conf_depths)) ? asked : NULL;
}

/* The type that `m` itself has where `req` names the wanted one. */
static const Ty *said_by(Assoc *a, const Dcl *req, const Dcl *m, const GenSig *sig, const Ty *const *args, bool own_gen) {
    const Ty *bound = NULL, *type = dcl_type(a->cx, m);
    if (!ty_known(type) || mentions(type, a->assoc->name)) return NULL;
    const DlPut put = dl_put_into(a->cx, sig, args, a->conf->sig);
    TyAnswer holds = TY_YES;
    if (!own_gen) {
        holds = dl_meets_all(&put, sig);
    } else {
        for (uint32_t i = 0; i < sig->req_count && holds == TY_YES; i++) {
            const GenReq *r = &sig->reqs[i];
            if (ty_has_param_from(r->subject, 1) || ty_has_param_from(r->type, 1)) continue;
            holds = dl_meets(&put, r);
        }
    }
    a->open |= holds == TY_CANNOT_TELL;
    const Ty *want = dcl_type(a->cx, req);
    const Ty *have = holds == TY_YES ? dl_put(&put, type) : NULL;
    const uint32_t conf_depths = a->conf->sig ? a->conf->sig->depth_count : 0;
    return have && member_effects_fit(a->cx, a->conf, req, m, want, have) && read_off(a, want, have, &bound) && bound &&
           (!own_gen || !ty_has_param_from(bound, conf_depths)) && is_allowed(a, bound) ? bound : NULL;
}

static bool infer_from_extensions(Assoc *a) {
    OneCx *cx = a->cx;
    ONE_VEC(Found) found = {0};
    Types types = {0};
    const bool was_open = a->open;
    for (uint32_t i = 0; i < a->protocols.count; i++) {
        DclList reqs, members;
        if (!dcl_members(cx, a->protocols.items[i].owner, &reqs)) return false;
        for (uint32_t k = 0; k < reqs.count; k++) {
            if (!tells_types(reqs.items[k]) || !mentions(dcl_type(cx, reqs.items[k]), a->assoc->name)) continue;
            for (uint32_t p = 0; p < a->protocols.count; p++) {
                if (!dcl_lookup(cx, a->protocols.items[p].owner, reqs.items[k]->name, &members)) return false;
                for (uint32_t m = 0; m < members.count; m++) {
                    const Dcl *d = members.items[m];
                    const GenSig *sig;
                    bool known = true;
                    if (!d->parent || d->parent->kind != DCL_EXTENSION || !in_sight(a->conf, d) ||
                        !same_shape(cx, reqs.items[k], d, &known)) continue;
                    if (!dcl_sig(cx, d, &sig) || !sig || !sig->param_count) continue;
                    const bool own_gen = sig->param_count > 1;
                    const Ty *const *args = &a->self;
                    if (own_gen) {
                        const Ty **all = ONE_NEW_N(cx->arena, const Ty *, sig->param_count);
                        all[0] = a->self;
                        for (uint32_t depth = 0, at = 0; depth < sig->depth_count; depth++) {
                            for (uint32_t j = 0; j < sig->depth_counts[depth]; j++, at++) {
                                if (at >= 1) all[at] = ty_param(cx, depth, j, sig->params[at].is_pack);
                            }
                        }
                        args = all;
                    }
                    const Ty *t = asked_by(a, sig, args, own_gen);
                    if (!t) t = said_by(a, reqs.items[k], d, sig, args, own_gen);
                    if (!t) continue;
                    *ONE_PUSH(cx->arena, &found) = (Found){.decl = d, .sig = sig, .self = a->self, .outer = 1,
                                                          .in_protocol = true};
                    *ONE_PUSH(cx->arena, &types) = t;
                }
            }
        }
    }
    if (!was_open && a->open) return false;
    for (uint32_t i = 0; i < found.count; i++) {
        bool best = true;
        for (uint32_t k = 0; best && k < found.count; k++) {
            best = types.items[k] == types.items[i] || compare_found(cx, &found.items[i], &found.items[k]) > 0;
        }
        if (best) a->answer.type = types.items[i];
        if (best) return true;
    }
    return !found.count;
}

/* The error type of `next(isolation:)` follows the effects of a plain `next()`. */
static bool take_error_of_next(Assoc *a) {
    OneCx *cx = a->cx;
    const Dcl *isolated = dcl_known(cx, DCL_K_ASYNC_NEXT_ISOLATED), *next = dcl_known(cx, DCL_K_ASYNC_NEXT);
    const Dcl *never = dcl_known(cx, DCL_K_NEVER);
    if (!isolated || !next || !never || a->conf->proto != next->parent) return true;
    const Ty *type = dcl_type(cx, isolated);
    if (!ty_is(type, TY_FUNC) || !type->as.func.thrown || !is_assoc_of_self(type->as.func.thrown, a->assoc->name)) return true;
    for (uint32_t c = 0; c < a->classes.count; c++) {
        DclList found;
        if (!dcl_lookup(cx, a->classes.items[c].owner, next->name, &found)) return false;
        for (uint32_t i = 0; i < found.count; i++) {
            bool known = true;
            const GenSig *sig;
            if (!same_shape(cx, next, found.items[i], &known) || !dcl_sig(cx, found.items[i], &sig)) continue;
            const DlPut put = dl_put_into(cx, sig, a->classes.items[c].self->as.nominal.args, a->conf->sig);
            const Ty *t = dl_put(&put, dcl_type(cx, found.items[i]));
            if (!ty_is(t, TY_FUNC)) return false;
            a->answer.type = t->as.func.thrown ? t->as.func.thrown : ty_nominal(cx, never, NULL, 0);
            return true;
        }
    }
    return true;
}

/* The default of the protocol that inherits all others with one. */
static bool take_default(Assoc *a) {
    OneCx *cx = a->cx;
    const Dcl *best = NULL;
    const GenSig *sig;
    DlVec with = {0};
    for (uint32_t i = 0; i < a->protocols.count; i++) {
        DclList found;
        const Dcl *p = a->protocols.items[i].owner;
        if (!dcl_lookup(cx, p, a->assoc->name, &found)) return false;
        for (uint32_t k = 0; k < found.count; k++) {
            const Dcl *d = found.items[k];
            if (d->kind == DCL_ASSOC && d->parent == p && d->ast && d->ast->as.alias_decl.aliased_type) {
                *ONE_PUSH(cx->arena, &with) = d;
            }
        }
    }
    for (uint32_t i = 0; i < with.count && !best; i++) {
        DclList closure;
        uint32_t covered = 0;
        if (!dl_closure(cx, with.items[i]->parent, &closure)) return false;
        for (uint32_t k = 0; k < with.count; k++) {
            for (uint32_t c = 0; c < closure.count; c++) covered += closure.items[c] == with.items[k]->parent;
        }
        if (covered == with.count) best = with.items[i];
    }
    if (!best) return !with.count;
    if (!dcl_sig(cx, best->parent, &sig)) return false;
    const Ty *t = dcl_resolve(cx, best->ast->as.alias_decl.aliased_type, best->parent);
    a->answer.type = ty_known(t) ? for_self(a, sig, t) : NULL;
    return a->answer.type != NULL;
}

/* ---- The order of the sources ---- */

/* Whether a sub-protocol that strictly refines the conformance's protocol
 * redeclares this associated type without introducing a requirement that
 * mentions it. In that case the sub-protocol's witness (or default) wins over
 * inferring the type from the base protocol's requirements. */
static bool refined_assoc_shadows_inference(Assoc *a) {
    OneCx *cx = a->cx;
    if (a->conf->where->image) return false;
    bool shadowed = false;
    for (uint32_t i = 0; i < a->protocols.count; i++) {
        const Dcl *p = a->protocols.items[i].owner;
        if (p == a->conf->proto) continue;
        bool known = true;
        if (!dcl_refines(cx, p, a->conf->proto, &known) || !known) continue;
        DclList found;
        if (!dcl_lookup(cx, p, a->assoc->name, &found)) return false;
        bool redeclared = false;
        for (uint32_t k = 0; k < found.count; k++) {
            const Dcl *d = found.items[k];
            if (d->kind == DCL_ASSOC && d->parent == p && d != a->assoc) redeclared = true;
        }
        if (!redeclared) continue;
        DclList reqs;
        if (!dcl_members(cx, p, &reqs)) return false;
        bool has_req = false;
        for (uint32_t k = 0; k < reqs.count && !has_req; k++) {
            const Dcl *req = reqs.items[k];
            if (req->parent == p && tells_types(req) && mentions(dcl_type(cx, req), a->assoc->name)) has_req = true;
        }
        if (has_req) return false;
        shadowed = true;
    }
    return shadowed;
}

static bool find_type(Assoc *a) {
    const bool from_image = dcl_from_image(a->conf->where);
    if (!from_image && !take_marked(a)) return false;
    for (uint32_t i = 0; i < a->classes.count && !a->answer.type; i++) {
        if (!take_stated(a, &a->classes.items[i])) return false;
    }
    if (!take_argument(a)) return false;
    if (!a->answer.type && !take_raw_type(a)) return false;
    if (a->answer.type) return true;
    if (from_image && !is_from_header(a->cx, a->conf))
        return take_marked(a) && (a->answer.type || take_generic_param(a));     /* an interface states every other */
    for (uint32_t i = 0; i < a->classes.count && !a->answer.type; i++) {
        if (!take_earlier_witness(a, &a->classes.items[i])) return a->none;
    }
    if (!a->answer.type) take_same_type(a);
    for (uint32_t i = 0; i < a->protocols.count && !a->answer.type; i++) {
        if (!take_stated(a, &a->protocols.items[i])) return false;
    }
    if (!a->answer.type && !refined_assoc_shadows_inference(a)) {
        if (!infer_from_members(a)) return false;
        if (!a->answer.type && !infer_from_extensions(a)) return false;
    }
    if (!a->answer.type && !take_error_of_next(a)) return false;
    if (!a->answer.type && !a->open && !take_generic_param(a)) return false;
    if (a->answer.type || a->open) return a->answer.type != NULL;
    if (!take_default(a)) return false;
    a->none = !a->answer.type && !a->unsure;
    return true;
}

static bool find_assoc(OneCx *cx, const DclConf *conf, const Dcl *assoc, DclWitness *out) {
    Assoc a = {.cx = cx, .conf = conf, .assoc = assoc, .self = dl_conf_self(cx, conf)};
    if (!a.self || !class_sources(cx, a.self, conf->sig, &a.classes)) return false;
    a.open = !protocol_sources(cx, conf, a.self, &a.protocols);
    if (!find_type(&a) || !a.answer.type || !is_certain_type(&a))
        return dcl_unknown(cx, assoc, "the type that it stands for is not known");
    *out = (DclWitness){.decl = a.answer.decl, .sig = conf->sig, .subs = a.answer.subs};
    if (out->decl) return true;
    const char *prefixed = dcl_prefixed_assoc_name(cx, assoc);
    const Dcl like = {.kind = DCL_TYPEALIAS, .access = conf->where->access,
                      .name = prefixed ? sv_from_cstr(prefixed) : assoc->name, .parent = conf->where,
                      .file = conf->where->file, .image = conf->where->image, .loc = conf->where->loc};
    out->decl = dcl_add_implicit(cx, &like, a.answer.type);
    if (conf->sig) out->subs = ty_substs_identity(cx, conf->sig);
    return out->decl && (!conf->sig || out->subs);
}

/* ---- The answer ---- */

/* Not cached: it is asked once, for a program that is wrong. */
bool dcl_lacks_witness(OneCx *cx, const DclConf *conf, const Dcl *req, const Dcl **relabelled) {
    *relabelled = NULL;
    if (req->kind == DCL_ASSOC) {
        Assoc a = {.cx = cx, .conf = conf, .assoc = req, .self = dl_conf_self(cx, conf), .diagnosing = true};
        if (!a.self || !class_sources(cx, a.self, conf->sig, &a.classes) || !protocol_sources(cx, conf, a.self, &a.protocols)) return false;
        return find_type(&a) && a.none;
    }
    Look l = {.cx = cx, .conf = conf, .req = req};
    Sources sources = {0};
    DclList marked;
    if (conf->where->image || (req->flags & DCL_F_OPTIONAL) || !start_look(&l) ||
        !marked_members(cx, conf->type, false, &marked) || marked.count) return false;
    if (!class_sources(cx, l.self, conf->sig, &sources) || !protocol_sources(cx, conf, l.self, &sources)) return false;
    for (uint32_t i = 0; i < sources.count; i++) {
        if (!judge_source(&l, &sources.items[i])) mark_open(&l, &sources.items[i]);
    }
    if (dl_is_operator(req)) judge_globals(&l);
    if (l.found.count || l.open || l.open_proto || l.open_outside) return false;
    for (uint32_t i = 0; i < sources.count; i++) judge_relabelled(&l, &sources.items[i]);
    if (l.found.count == 1) *relabelled = l.found.items[0].decl;
    return true;
}

bool dcl_witness(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out) {
    *out = (DclWitness){0};
    const Dcl *proto = dl_storage_of(req)->parent;
    if (!proto || proto->kind != DCL_PROTOCOL) return false;
    if (proto != conf->proto) {                                     /* of an inherited protocol */
        const DclConf *base;
        if (!dcl_find_conformance_raw(cx, conf->type, proto, &base) || !base) {
            return dcl_unknown(cx, req, "the conformance to an inherited protocol is not known: %s", dcl_why(cx, conf->type));
        }
        return dcl_witness(cx, base, req, out);
    }
    DlCell *c = dl_cell_of(cx, conf, req);
    if (dl_open(cx, c)) {
        DclWitness *w = ONE_NEW(dl_arena(cx), DclWitness);
        const Dcl *late;
        bool known;
        if (req->kind == DCL_ASSOC) known = find_assoc(cx, conf, req, w);
        else if (req->kind == DCL_ACCESSOR) known = find_accessor(cx, conf, req, w);
        else known = find_value(cx, conf, req, w, &late);
        dl_close(cx, c, known, w, 1);
    }
    if (c->state == DL_KNOWN) *out = *(const DclWitness *)c->items;
    return c->state == DL_KNOWN;
}

static bool library_default(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out, bool for_call) {
    const Dcl *of = dl_storage_of(req);
    if (of->kind == DCL_ASSOC || !of->parent || of->parent->kind != DCL_PROTOCOL || dcl_is_in_code(of->parent)) return false;
    if (of->parent != conf->proto) {
        const DclConf *base;
        return dcl_find_conformance(cx, conf->type, of->parent, &base) && base && base->proto == of->parent &&
               library_default(cx, base, req, out, for_call);
    }
    Look l = {.cx = cx, .conf = conf, .req = of};
    if (!dcl_from_image(conf->where) || !start_look(&l)) return false;
    const Found *f = look_around(&l);
    if (!f || l.open || l.open_proto || l.open_outside || !f->in_protocol || f->late) return false;
    if (for_call) {
        /* choose() requires a strict win against every candidate. Only
         * use a published body from the defining library and reject open
         * or relaxed matches even when a refinement looks more specific. */
        const Dcl *integer = dcl_known(cx, DCL_K_INT);
        const Dcl *home = integer ? dcl_module_of(integer) : NULL;
        if (!home || l.open_global || f->relaxed || conf->retroactive || conf->unchecked ||
            !(conf->type->flags & DCL_F_FROZEN) || (conf->type->flags & DCL_F_RESILIENT) ||
            dcl_module_of(conf->type) != home || dcl_module_of(conf->where) != home ||
            dcl_module_of(of->parent) != home ||
            !(f->decl->flags & (DCL_F_TRANSPARENT | DCL_F_INLINABLE))) return false;
        for (uint32_t i = 0; i < l.found.count; i++)
            if (!l.found.items[i].in_protocol || dcl_module_of(l.found.items[i].decl) != home)
                return false;
    } else if (l.found.count != 1) return false;
    if (!answer_with(&l, f, out)) return false;
    if (req->kind == DCL_ACCESSOR) out->decl = dcl_accessor(cx, out->decl, req->acc);
    return out->decl != NULL;
}

bool dcl_library_default(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out) {
    return library_default(cx, conf, req, out, false);
}

bool dcl_inline_default(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out) {
    return library_default(cx, conf, req, out, true);
}

/* An init or subscript starts with its attributes, which may be on another line. */
static SrcLoc named_at(const Dcl *d) {
    const AstParam *params;
    uint32_t count;
    if (d->kind == DCL_INIT && d->ast && d->ast->kind == DECL_INIT) return d->ast->as.func_decl.name.loc;
    if (d->kind == DCL_SUBSCRIPT && dcl_param_list(d, &params, &count) && count) return params[0].name.loc;
    return d->loc;
}

bool dcl_late_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, SrcLoc *at) {
    const Dcl *req = dl_storage_of(requirement), *late = NULL;
    DclWitness w;
    if (req->kind == DCL_ASSOC || req->parent != conf->proto || find_value(cx, conf, req, &w, &late) || !late) return false;
    *at = !late->image && late->file == conf->where->file ? named_at(late) : one_no_loc();
    return true;
}

static bool is_optional_objc_req(OneCx *cx, const Dcl *req) {
    if (req->flags & DCL_F_OPTIONAL) return true;
    const SdkForeign *f = dcl_foreign(cx, req);
    return f && (f->flags & SDK_FOREIGN_OPTIONAL_REQ);
}

bool dcl_matches_objc_req(OneCx *cx, const Dcl *cls, const Dcl *d, const Dcl *req, bool inherited) {
    if (!cls || !d || !req || cls->kind != DCL_CLASS || d->kind != req->kind) return false;
    if (inherited && !is_optional_objc_req(cx, req)) return false;
    bool known = true;
    if (!same_shape(cx, req, d, &known) || !known) return false;
    const GenSig *cls_sig = NULL, *proto_sig = NULL, *req_sig = NULL;
    if (!dcl_sig(cx, cls, &cls_sig) || (inherited && cls_sig)) return false;
    if (!dcl_sig(cx, req->parent, &proto_sig) || !dcl_sig(cx, req, &req_sig)) return false;
    const Ty *self = dcl_self_type(cx, cls);
    const Ty *want = dcl_type(cx, req), *have = dcl_type(cx, d);
    if (!self || !ty_known(want) || !ty_known(have)) return false;
    const GenSig *target_sig = NULL;
    const Ty *const *types = NULL;
    if (req_sig && !dl_extend_sig(cx, cls_sig, req_sig, proto_sig, &self, 1, &target_sig, &types)) return false;
    if (req_sig) {
        const DlPut put = dl_put_into(cx, req_sig, types, target_sig);
        want = dl_put(&put, want);
        if (!want || !ty_known(want)) return false;
    }
    const bool foreign = dcl_foreign(cx, req) != NULL;
    DclConf conf = {.type = cls, .proto = req->parent, .sig = cls_sig};
    Look l = {.cx = cx, .conf = &conf, .req = req, .self = self, .sig = target_sig, .type = want};
    uint32_t relaxed = 0;
    if (dl_is_storage(req) && !fits_storage(&l, d, &relaxed)) return false;
    if (req->kind == DCL_VAR) {
        return objc_fits_type(cx, want, (req->flags & DCL_F_IUO) != 0,
                              have, (d->flags & DCL_F_IUO) != 0, 0, foreign);
    }
    return want->kind == TY_FUNC && have->kind == TY_FUNC &&
           fits_func(&l, d, &want->as.func, &have->as.func, &relaxed);
}
