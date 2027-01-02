/* ck_conform.c: conformances whose type lacks something that the protocol asks for, or hides it. What satisfies a
 * requirement is said by dcl_witness.c; this reports what that has proven. */
#include "ck.h"
#include "dcl_in.h"
#include "dcl_lists.h"
#include "rec_objc.h"
#include "sdk_image.h"

#include <string.h>

#define NAME(d) (int)(d)->name.len, (d)->name.ptr

static bool in_module(const Dcl *d) { return d->file != UINT32_MAX && !dcl_from_image(d); }

/* Stock points at the witness if it stands where the conformance is stated, else there. */
static SrcLoc place(OneCx *cx, const DclConf *conf, const Dcl *witness) {
    return ck_loc(cx, witness->parent == conf->where && ck_is_written(cx, witness) ? witness : conf->where);
}

static const char *word_of(const Dcl *d) {
    return d->kind == DCL_FUNC ? "method" : d->kind == DCL_VAR || d->kind == DCL_CASE ? "property" : d->kind == DCL_SUBSCRIPT ? "subscript" : "initializer";
}

/* The least access around `d` and its own; private at the top of a file is fileprivate. */
static DclAccess seen_by(const Dcl *d) {
    DclAccess least = DCL_PUBLIC;
    for (; d && d->kind != DCL_MODULE && (in_module(d) || dcl_built_here(d)); d = d->parent) {
        if (d->kind == DCL_EXTENSION) continue;
        DclAccess own = dcl_formal_access(d);
        if (own == DCL_PRIVATE) own = DCL_FILEPRIVATE;
        if (own < least) least = own;
    }
    return least;
}

typedef enum SelfCheck { SELF_OK = 0, SELF_NEEDS_DYNAMIC, SELF_NON_SUBTYPE } SelfCheck;

static SelfCheck check_self_pair(OneCx *cx, const Ty *want, const Ty *have, bool nested) {
    if (!ty_known(want) || !ty_known(have)) return SELF_OK;
    if (ty_is(want, TY_PARAM) && want->as.param.depth == 0) {
        if (ty_is(have, TY_NOMINAL)) return nested ? SELF_NON_SUBTYPE : SELF_NEEDS_DYNAMIC;
        return SELF_OK;
    }
    const Ty *w_opt = ty_wrapped(cx, want), *h_opt = ty_wrapped(cx, have);
    if (w_opt && h_opt) return check_self_pair(cx, w_opt, h_opt, nested);
    if (want->kind == TY_NOMINAL && have->kind == TY_NOMINAL &&
        want->as.nominal.decl == have->as.nominal.decl &&
        want->as.nominal.arg_count == have->as.nominal.arg_count) {
        for (uint32_t i = 0; i < want->as.nominal.arg_count; i++) {
            const SelfCheck r = check_self_pair(cx, want->as.nominal.args[i], have->as.nominal.args[i], true);
            if (r != SELF_OK) return r;
        }
    } else if (want->kind == TY_TUPLE && have->kind == TY_TUPLE && want->as.tuple.count == have->as.tuple.count) {
        for (uint32_t i = 0; i < want->as.tuple.count; i++) {
            const SelfCheck r = check_self_pair(cx, want->as.tuple.elems[i].type, have->as.tuple.elems[i].type, true);
            if (r != SELF_OK) return r;
        }
    }
    return SELF_OK;
}

/* `func f() -> Self`, `var me: Self`, `func maybe() -> Self?`, `func all() -> [Self]` on a non-final class. */
static SelfCheck check_dynamic_self(OneCx *cx, const DclConf *conf, const Dcl *req, const Dcl *w) {
    if (conf->type->kind != DCL_CLASS || (conf->type->flags & DCL_F_FINAL) || !dcl_class_around(w)) return SELF_OK;
    const Ty *want = dcl_type(cx, req), *have = dcl_type(cx, w);
    if (req->kind == DCL_VAR) return check_self_pair(cx, want, have, false);
    if ((req->kind == DCL_FUNC || req->kind == DCL_SUBSCRIPT) && ty_is(want, TY_FUNC) && ty_is(have, TY_FUNC))
        return check_self_pair(cx, want->as.func.result, have->as.func.result, false);
    return SELF_OK;
}

static DclAccess import_cap(OneCx *cx, const DclConf *conf, const Dcl *d) {
    if (!one_feature(cx->options, "InternalImportsByDefault") || !in_module(conf->where)) return DCL_PUBLIC;
    const DclFile *file = dcl_rec(conf->where)->in;
    const DclMod *mod = dcl_rec(d)->mod;
    if (!file || !mod || mod == file->mod) return DCL_PUBLIC;
    bool saw = false;
    DclAccess best = DCL_PRIVATE;
    for (uint32_t i = 0; i < file->imports.count; i++) {
        const DclImport *imp = &file->imports.items[i];
        if (imp->mod != mod) continue;
        if (!saw || imp->access > best) {
            best = imp->access;
            saw = true;
        }
    }
    if (!saw) return DCL_PUBLIC;
    return best == DCL_PRIVATE ? DCL_FILEPRIVATE : best;
}

static void check_witness_access(OneCx *cx, const DclConf *conf, const Dcl *req, const Dcl *w) {
    const Dcl *type = conf->type;
    if (w->kind == DCL_CASE || w->parent->kind == DCL_PROTOCOL) return;
    if (req->flags & DCL_F_OPTIONAL && dcl_has_attr(dcl_attrs(w), "@nonobjc")) return;            /* it is none */
    DclAccess of_type = seen_by(type), of_proto = seen_by(conf->proto);
    const DclAccess type_cap = import_cap(cx, conf, type), proto_cap = import_cap(cx, conf, conf->proto);
    if (type_cap < of_type) of_type = type_cap;
    if (proto_cap < of_proto) of_proto = proto_cap;
    const DclAccess needed = of_type < of_proto ? of_type : of_proto;
    /* A global operator's private scope is the file. A private member still has type scope. */
    const DclAccess has = w->parent->kind == DCL_MODULE ? w->access : dcl_formal_access(w);
    const uint64_t mods = dcl_mods(w);
    DclAccess set = mods & MOD_PRIVATE_SET ? DCL_PRIVATE : mods & MOD_FILEPRIV_SET ? DCL_FILEPRIVATE : mods & MOD_INTERNAL_SET ? DCL_INTERNAL
                  : mods & MOD_PACKAGE_SET ? DCL_PACKAGE : has;
    DclStorage storage;
    if (!dl_is_storage(req) || !dcl_storage(cx, req, &storage) || !storage.settable) set = has;
    const bool setter = has >= needed;
    if (setter && set >= needed) return;
    if (of_type < of_proto)
        (void)ck_error(cx, place(cx, conf, w), "witness_not_accessible_type",
                       "%s%s '%s' must be as accessible as its enclosing type because it matches a requirement in protocol '%.*s'", setter ? "setter for " : "",
                       word_of(w), ck_name(cx, w), NAME(conf->proto));
    else
        (void)ck_error(cx, place(cx, conf, w), "witness_not_accessible_proto",
                       "%s%s '%s' must be declared %s because it matches a requirement in %s protocol '%.*s'", setter ? "setter for " : "", word_of(w),
                       ck_name(cx, w), ck_access_name(needed), ck_access_name(of_proto), NAME(conf->proto));
}

static bool func_actor_matches(OneCx *cx, const Ty *want, const Ty *have, bool can_erase) {
    if (!ty_known(want) || !ty_known(have)) return true;
    const Ty *w_opt = ty_wrapped(cx, want), *h_opt = ty_wrapped(cx, have);
    if (w_opt && h_opt) return func_actor_matches(cx, w_opt, h_opt, can_erase);
    /* A witness can carry the requirement's actor inside a callback, including an optional payload. */
    if (can_erase && ty_is(want, TY_FUNC) && ty_is(have, TY_FUNC) && have->as.func.iso == TY_ISO_ERASED) return true;
    if (w_opt) want = w_opt;
    if (h_opt) have = h_opt;
    if (want->kind != TY_FUNC || have->kind != TY_FUNC) return true;
    const Ty *wa = want->as.func.iso == TY_ISO_GLOBAL_ACTOR ? want->as.func.global_actor : NULL;
    const Ty *ha = have->as.func.iso == TY_ISO_GLOBAL_ACTOR ? have->as.func.global_actor : NULL;
    return wa == ha;
}

static bool keeps_func_actor(OneCx *cx, const Dcl *req, const Ty *own, const Ty *wanted) {
    if (req->kind == DCL_VAR) return func_actor_matches(cx, wanted, own, false);
    if (!ty_is(own, TY_FUNC) || !ty_is(wanted, TY_FUNC) || own->as.func.param_count != wanted->as.func.param_count) return true;
    for (uint32_t i = 0; i < own->as.func.param_count; i++) {
        const TyParam *param = &own->as.func.params[i];
        const bool can_erase = param->own != TY_OWN_INOUT && !param->variadic;
        if (!func_actor_matches(cx, wanted->as.func.params[i].type, param->type, can_erase)) return false;
    }
    return func_actor_matches(cx, wanted->as.func.result, own->as.func.result, false);
}

static void check_witness(OneCx *cx, const DclConf *conf, const Dcl *req, const Dcl *w) {
    if (!in_module(w) || w->flags & DCL_F_IMPLICIT || !w->ast) return;
    const Dcl *type = conf->type;
    if (dcl_says_unavailable(cx, w) && !dcl_says_unavailable(cx, type) && !dcl_says_unavailable(cx, conf->where)) {
        (void)ck_error(cx, place(cx, conf, w), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'", NAME(type), NAME(conf->proto));
        return;
    }
    if ((conf->proto->flags & DCL_F_OBJC) && !(req->flags & DCL_F_OPTIONAL) && dcl_has_attr(dcl_attrs(w), "@nonobjc")) {
        (void)ck_error(cx, place(cx, conf, w), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'", NAME(type), NAME(conf->proto));
        return;
    }
    if ((in_module(req) || cx->options->language_mode >= 6) && !keeps_func_actor(cx, req, dcl_type(cx, w), dcl_type(cx, req))) {
        (void)ck_error(cx, ck_loc(cx, conf->where), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'", NAME(type), NAME(conf->proto));
        return;
    }
    if (((conf->proto->flags & DCL_F_OBJC) || (req->flags & DCL_F_OBJC)) && (req->flags & DCL_F_THROWS) && !(w->flags & DCL_F_THROWS)) {
        (void)ck_error(cx, place(cx, conf, w), "satisfy_throws_objc", "satisfying a throwing '@objc' method with a non-throwing method is not supported");
        return;
    }
    if (cx->options->language_mode >= 6 && req->kind == DCL_FUNC && in_module(req) && !ck_keeps_sendable(cx, dcl_type(cx, w), dcl_type(cx, req)))
        (void)ck_error(cx, place(cx, conf, w), "witness_not_as_sendable", "sendability of function types in %s '%s' does not match requirement in protocol '%.*s'",
                       w->flags & DCL_F_STATIC ? "static method" : "instance method", ck_name(cx, w), NAME(conf->proto));
    const SelfCheck self_res = check_dynamic_self(cx, conf, req, w);
    if (self_res == SELF_NEEDS_DYNAMIC)
        (void)ck_error(cx, place(cx, conf, w), "witness_requires_dynamic_self", "%s '%s' in non-final class '%.*s' must return 'Self' to conform to protocol '%.*s'",
                       word_of(w), ck_name(cx, w), NAME(type), NAME(conf->proto));
    else if (self_res == SELF_NON_SUBTYPE)
        (void)ck_error(cx, place(cx, conf, w), "witness_self_non_subtype", "protocol '%.*s' requirement '%s' cannot be satisfied by a non-final class ('%.*s') because it uses 'Self' in a non-parameter, non-result type position",
                       NAME(conf->proto), ck_name(cx, req), NAME(type));
    if (w->kind == DCL_INIT && type->kind == DCL_CLASS && !(type->flags & DCL_F_FINAL) && !(w->flags & DCL_F_REQUIRED) && w->parent->kind != DCL_PROTOCOL &&
        dcl_class_around(w))
        (void)ck_error(cx, place(cx, conf, w), "witness_initializer_not_required",
                       "initializer requirement '%s' can only be satisfied by a 'required' initializer in%s non-final class '%.*s'", ck_name(cx, req),
                       w->parent == conf->where ? "" : " the definition of", NAME(type));
    check_witness_access(cx, conf, req, w);
}

/* Even when a protocol extension provides a default, an unavailable member of the conforming type matching the
 * requirement makes the conformance invalid, and an internal default cannot satisfy a public conformance. */
static bool check_default_witness(OneCx *cx, const DclConf *conf, const Dcl *req, const Dcl *w) {
    const Dcl *type = conf->type;
    if (!dcl_says_unavailable(cx, type) && !dcl_says_unavailable(cx, conf->where)) {
        DclList found;
        if (dcl_lookup(cx, type, req->name, &found)) {
            for (uint32_t i = 0; i < found.count; i++) {
                const Dcl *m = found.items[i];
                bool known = true;
                if (!in_module(m) || (m->flags & DCL_F_IMPLICIT) || !m->ast || !dcl_says_unavailable(cx, m)) continue;
                if (dl_same_name(cx, m, req, &known) && known) {
                    (void)ck_error(cx, place(cx, conf, m), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'", NAME(type), NAME(conf->proto));
                    return false;
                }
            }
        }
    }
    if (in_module(w) && !(w->flags & DCL_F_IMPLICIT) && w->ast && w->parent && w->parent->kind == DCL_EXTENSION)
        check_witness_access(cx, conf, req, w);
    return true;
}

static const char *member_selector(OneCx *cx, const Dcl *d) {
    if (d->kind == DCL_FUNC || d->kind == DCL_INIT) return objc_selector(cx, d);
    if (d->kind == DCL_VAR) {
        const Dcl *get = dcl_accessor(cx, d, DCL_GET);
        return get ? objc_selector(cx, get) : NULL;
    }
    return NULL;
}

static bool witnesses_other_objc_proto(OneCx *cx, const DclConf *conf, const Dcl *m) {
    const DclConf *const *all;
    uint32_t count;
    if (!dcl_conformances(cx, conf->type, &all, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *other = all[i];
        DclList reqs;
        if (other == conf || !(other->proto->flags & DCL_F_OBJC) || !dcl_lookup(cx, other->proto, m->name, &reqs)) continue;
        for (uint32_t k = 0; k < reqs.count; k++) {
            DclWitness w;
            if (reqs.items[k]->parent == other->proto && dcl_witness(cx, other, reqs.items[k], &w) && w.decl == m) return true;
        }
    }
    return false;
}

static bool witnesses_other_form(OneCx *cx, const DclConf *conf, const Dcl *req, const char *req_sel, const Dcl *m,
                                 const DclList *reqs) {
    if (req->kind != DCL_FUNC || m->kind != DCL_FUNC) return false;
    const struct SdkForeign *rf = dcl_foreign(cx, req);
    const char *rsel = rf ? rf->selector : req_sel;
    for (uint32_t i = 0; i < reqs->count; i++) {
        const Dcl *other = reqs->items[i];
        if (other == req || other->parent != conf->proto || other->kind != DCL_FUNC) continue;
        if (!((other->flags ^ req->flags) & DCL_F_ASYNC)) continue;
        const struct SdkForeign *of = dcl_foreign(cx, other);
        const char *osel = of ? of->selector : member_selector(cx, other);
        if (!osel || strcmp(rsel, osel) != 0) continue;
        DclWitness w;
        if (dcl_witness(cx, conf, other, &w) && w.decl == m) return true;
    }
    return false;
}

/* An `@objc` member of a class whose selector matches an unsatisfied `@objc optional` requirement conflicts with it
 * when it has a different Swift name or already witnesses a requirement of another `@objc` protocol. */
static void check_objc_optional_conflict_in(OneCx *cx, const DclConf *conf, const Dcl *req, const char *req_sel,
                                            const Dcl *body_owner, const DclList *reqs) {
    const DclBody *b = dcl_rec(body_owner)->body;
    if (!b) return;
    for (uint32_t i = 0; i < b->members.count; i++) {
        const Dcl *m = b->members.items[i];
        if (!ck_is_written(cx, m) || (m->kind != DCL_FUNC && m->kind != DCL_INIT && m->kind != DCL_VAR)) continue;
        if ((m->flags ^ req->flags) & DCL_F_STATIC) continue;
        const bool other_witness = witnesses_other_objc_proto(cx, conf, m);
        if (!(m->flags & DCL_F_OBJC) && !other_witness) continue;
        const char *m_sel = member_selector(cx, m);
        if (!m_sel || strcmp(m_sel, req_sel) != 0) continue;
        if (witnesses_other_form(cx, conf, req, req_sel, m, reqs)) continue;
        bool known = true;
        const bool same_swift = dl_same_name(cx, m, req, &known);
        if (!known) continue;
        if (!same_swift || other_witness)
            (void)ck_error(cx, ck_loc(cx, m), "objc_optional_requirement_conflict",
                           "Objective-C method '%s' provided by %s '%s' conflicts with optional requirement %s '%s' in protocol '%.*s'",
                           req_sel, word_of(m), ck_name(cx, m), word_of(req), ck_name(cx, req), NAME(conf->proto));
    }
}

static void check_objc_optional_conflict(OneCx *cx, const DclConf *conf, const Dcl *req, const DclList *reqs) {
    if (conf->type->kind != DCL_CLASS || !(conf->proto->flags & DCL_F_OBJC) || !(req->flags & DCL_F_OPTIONAL)) return;
    const char *req_sel = member_selector(cx, req);
    if (!req_sel) return;
    check_objc_optional_conflict_in(cx, conf, req, req_sel, conf->type, reqs);
    const DclBody *b = dcl_rec(conf->type)->body;
    for (uint32_t i = 0; b && i < b->extensions.count; i++) {
        if (b->extensions.items[i]->file == cx->file)
            check_objc_optional_conflict_in(cx, conf, req, req_sel, b->extensions.items[i], reqs);
    }
}

static bool is_requirement(const Dcl *d) {
    return d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_ASSOC || dl_is_storage(d);
}

/* `protocol P: C` is only for C and its subclasses. */
static bool lacks_superclass(OneCx *cx, const DclConf *conf) {
    const DclVec *protocols;
    const Ty *superclass;
    if (conf->type->kind != DCL_CLASS || !dcl_heritage(cx, conf->proto, &protocols, &superclass) || !superclass) return false;
    const Dcl *want = ty_decl(superclass);
    for (const Dcl *c = conf->type; c; c = ty_decl(superclass)) {
        if (!want || c == want || !dcl_heritage(cx, c, &protocols, &superclass)) return false;
        if (!superclass) return true;
    }
    return false;
}

/* A method of a header with a completion handler is there twice, once as an async function, and one witness is enough for
 * both. True if the other form of `req` has one, or may have. */
static bool other_form_is_met(OneCx *cx, const DclConf *conf, const Dcl *req, const DclList *reqs) {
    const struct SdkForeign *f = dcl_foreign(cx, req);
    if (!f || req->kind != DCL_FUNC) return false;
    for (uint32_t i = 0; i < reqs->count; i++) {
        const Dcl *other = reqs->items[i], *relabelled;
        const struct SdkForeign *g = other != req && other->kind == DCL_FUNC && (other->flags ^ req->flags) & DCL_F_ASYNC ? dcl_foreign(cx, other) : NULL;
        if (!g || strcmp(f->selector, g->selector)) continue;
        DclWitness w;
        if (dcl_witness(cx, conf, other, &w) ? w.decl != NULL : !dcl_lacks_witness(cx, conf, other, &relabelled)) return true;
    }
    return false;
}

static bool refusal_on_decl(const OneRefusal *r, const Dcl *d) {
    if (!d || !d->ast || !r->loc.line) return false;
    if (r->loc.offset >= d->ast->loc.offset && r->loc.offset <= d->loc.offset) return true;
    const AstDecl *a = d->ast;
    for (uint32_t i = 0; i < a->attrs.count; i++) {
        if (a->attrs.items[i].loc.offset == r->loc.offset) return true;
    }
    if (dcl_is_type(d) || d->kind == DCL_EXTENSION) {
        for (uint32_t i = 0; i < a->as.type_decl.member_count; i++) {
            const AstDecl *m = a->as.type_decl.members[i];
            if (m && m->loc.offset == r->loc.offset) return true;
        }
    }
    return false;
}

/* The compiler would write the members, and could not tell whether it may: a type in it is not known,
 * or an attached/freestanding macro on the type or extension could not be expanded here. */
static bool may_be_derived(OneCx *cx, const DclConf *conf) {
    static const DclKnown derived[] = {DCL_K_EQUATABLE, DCL_K_HASHABLE, DCL_K_COMPARABLE, DCL_K_ENCODABLE, DCL_K_DECODABLE,
                                       DCL_K_CASE_ITERABLE, DCL_K_RAW_REPRESENTABLE, DCL_K_CODING_KEY};
    const Dcl *t = conf->type;
    bool one = false;
    for (size_t i = 0; i < sizeof derived / sizeof *derived; i++) one |= dcl_is_known(cx, conf->proto, derived[i]);
    if (!t->ast || !in_module(t)) return false;
    const OneRefusals *lists[] = {&cx->refusals, &cx->module->files[t->file].refusals};
    for (uint32_t l = t->file == cx->file ? 0 : 1; l < 2; l++)
        for (uint32_t i = 0; i < lists[l]->count; i++) {
            const OneRefusal *r = &lists[l]->items[i];
            if (r->stage != ONE_DESUGAR || r->why == ONE_WHY_SOURCE || !r->loc.line) continue;
            const bool derived_cap = one && (r->cap == ONE_CAP_DERIVED || r->cap == ONE_CAP_CODABLE);
            const bool macro_cap = r->cap == ONE_CAP_MACROS || r->cap == ONE_CAP_OBSERVATION;
            if (!derived_cap && !macro_cap) continue;
            if (refusal_on_decl(r, t) || (conf->where != t && refusal_on_decl(r, conf->where))) return true;
        }
    return false;
}

static void put_assoc_name(OneText *out, const Ty *t) {
    if (t->kind != TY_ASSOC) {
        one_text(out, "Self");
        return;
    }
    put_assoc_name(out, t->as.assoc.base);
    one_text(out, ".%.*s", NAME(t->as.assoc.assoc));
}

/* A subclass inherits the same witness, but Self changes. Substituting dynamic Self keeps occurrences in
 * e.g. [Self] distinct from those that only qualify another associated type. */
static bool requires_fixed_self(OneCx *cx, const DclConf *conf, const DlPut *put, const GenReq *r) {
    if (cx->options->language_mode < 6 || conf->type->kind != DCL_CLASS || (conf->type->flags & DCL_F_FINAL)) return false;
    const bool left = ty_is(r->subject, TY_ASSOC);
    const Ty *self = ty_dynamic_self(cx, put->types[0]);
    DlPut dynamic = *put;
    dynamic.types = &self;
    const Ty *must = dl_put(&dynamic, left ? r->type : r->subject);
    if (!ty_known(must) || !(must->flags & TY_HAS_SELF)) return false;
    OneText name = {.arena = cx->arena};
    put_assoc_name(&name, left ? r->subject : r->type);
    (void)ck_error(cx, ck_loc(cx, conf->where), "non_final_class_cannot_conform_to_self_same_type",
                   "non-final class '%.*s' cannot safely conform to protocol '%.*s', which requires that '%s' is exactly equal to '%s'",
                   NAME(conf->type), NAME(conf->proto), name.items, ck_type_text(cx, must));
    return true;
}

/* What the protocol asks of its associated types, under the constraints of the conforming extension. */
static bool rejects_requirement(OneCx *cx, const DclConf *conf) {
    const GenReq *reqs;
    const GenSig *sig;
    uint32_t count;
    const Ty *self = dl_conf_self(cx, conf);
    if (!ty_known(self) || !dcl_sig(cx, conf->proto, &sig) || !sig || sig->param_count != 1 || !dcl_proto_reqs(cx, conf->proto, &reqs, &count)) return false;
    const DlPut put = dl_put_into(cx, sig, &self, conf->sig);
    for (uint32_t i = 0; i < count; i++) {
        const GenReq *r = &reqs[i];
        /* A separately stated parent conformance must hold throughout this
         * extension, even when none of its associated types are mentioned. */
        const bool inherited = r->kind == GEN_CONFORMS && ty_is(r->subject, TY_PARAM) && r->proto != conf->proto;
        if (!inherited && !ty_is(r->subject, TY_ASSOC) && !(r->kind == GEN_SAME_TYPE && ty_is(r->type, TY_ASSOC))) continue;
        if (r->proto && (r->proto->flags & DCL_F_MARKER)) continue;
        if (r->kind == GEN_SAME_TYPE && requires_fixed_self(cx, conf, &put, r)) return true;
        if (dl_meets(&put, r) == TY_NO) {
            (void)ck_error(cx, ck_loc(cx, conf->where), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'",
                           NAME(conf->type), NAME(conf->proto));
            return true;
        }
    }
    return false;
}

/* The compiler writes these members only in the file of the type. */
static bool is_too_far(OneCx *cx, const DclConf *conf) {
    static const DclKnown protocols[] = {DCL_K_EQUATABLE, DCL_K_HASHABLE, DCL_K_COMPARABLE, DCL_K_ENCODABLE, DCL_K_DECODABLE, DCL_K_CASE_ITERABLE};
    static const char *const members[] = {"==", "hash", "<", "encode", "init", "allCases"};
    const Dcl *type = conf->type;
    if (conf->where->kind != DCL_EXTENSION || !in_module(type) || conf->where->file == type->file || conf->implied) return false;
    for (size_t i = 0; i < sizeof protocols / sizeof *protocols; i++) {
        DclList found;
        if (!dcl_is_known(cx, conf->proto, protocols[i])) continue;
        if (!dcl_lookup(cx, type, sv_from_cstr(members[i]), &found)) return false;
        /* One that somebody wrote may be the answer, also an operator that stands outside. */
        for (uint32_t k = 0; k < found.count; k++)
            if (found.items[k]->ast && !(found.items[k]->flags & DCL_F_IMPLICIT) && ck_is_written_in(cx, found.items[k])) return false;
        return conf->derived;
    }
    return false;
}

/* One error says that something is missing; the notes of stock say what. */
static void check_conformance(OneCx *cx, const DclConf *conf) {
    DclList reqs;
    if (lacks_superclass(cx, conf)) {
        (void)ck_error(cx, ck_loc(cx, conf->where), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'", NAME(conf->type), NAME(conf->proto));
        return;
    }
    if (is_too_far(cx, conf)) {
        (void)ck_error(cx, ck_loc(cx, conf->where), "cannot_synthesize_in_crossfile_extension",
                       "extension outside of file declaring %s '%.*s' prevents automatic synthesis of requirements of protocol '%.*s'",
                       conf->type->kind == DCL_ENUM ? "enum" : conf->type->kind == DCL_CLASS ? "class" : "struct", NAME(conf->type), NAME(conf->proto));
        return;
    }
    if (!dcl_members(cx, conf->proto, &reqs)) return;
    if (!conf->derived && rejects_requirement(cx, conf)) return;
    for (uint32_t i = 0; i < reqs.count; i++) {
        const Dcl *req = reqs.items[i], *relabelled = NULL;
        DclWitness w;
        if (req->parent != conf->proto || !is_requirement(req) || dcl_says_unavailable(cx, req)) continue;
        if (dcl_witness(cx, conf, req, &w)) {
            if (w.decl && req->kind != DCL_ASSOC) {
                if (w.is_default) {
                    if (!check_default_witness(cx, conf, req, w.decl)) return;
                } else {
                    check_witness(cx, conf, req, w.decl);
                }
            } else if (!w.decl && (req->flags & DCL_F_OPTIONAL)) {
                check_objc_optional_conflict(cx, conf, req, &reqs);
            }
            continue;
        }
        if (conf->derived || !dcl_lacks_witness(cx, conf, req, &relabelled) || other_form_is_met(cx, conf, req, &reqs) || may_be_derived(cx, conf)) continue;
        if (relabelled)
            (void)ck_error(cx, place(cx, conf, relabelled), "witness_argument_name_mismatch",
                           "%s '%s' has different argument labels from those required by protocol '%.*s' ('%s')", word_of(relabelled),
                           ck_name(cx, relabelled), NAME(conf->proto), ck_name(cx, req));
        else
            (void)ck_error(cx, ck_loc(cx, conf->where), "type_does_not_conform", "type '%.*s' does not conform to protocol '%.*s'", NAME(conf->type),
                           NAME(conf->proto));
        if (!relabelled) return;
    }
}

/* An extension can restore the default Copyable or Escapable bounds of a parameter.
 * That changes the signature for lookup, but does not add a requirement that
 * prevents the extension from implying a parent conformance. */
static bool adds_requirements(OneCx *cx, const DclConf *c) {
    const GenSig *own, *sig = c->sig;
    if (!sig || !dcl_sig(cx, c->type, &own) || !own || sig->req_count != own->req_count) return true;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *a = &own->reqs[i], *b = &sig->reqs[i];
        if (a->kind != b->kind || a->subject != b->subject || a->proto != b->proto || a->type != b->type)
            return true;
    }
    return false;
}

void ck_check_conformances(OneCx *cx, const Dcl *type) {
    const DclConf *const *all;
    uint32_t count;
    if (type->kind == DCL_PROTOCOL || !dcl_conformances(cx, type, &all, &count)) return;
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *c = all[i];
        if (c->where->file != cx->file || c->unavailable || !ck_is_written(cx, c->where)) continue;
        const bool marker = c->proto->flags & DCL_F_MARKER;
        /* A conditional extension must spell out inherited conformances that
         * the type does not already have. Sendability joins this check in mode 6. */
        if (c->conditional && c->implied && c->where->kind == DCL_EXTENSION &&
            (!marker || (cx->options->language_mode >= 6 && dcl_is_known(cx, c->proto, DCL_K_SENDABLE))) &&
            adds_requirements(cx, c)) {
            (void)ck_error(cx, ck_loc(cx, c->where), "conditional_conformances_cannot_imply_conformances",
                           "conditional conformance of '%.*s' does not imply conformance to inherited protocol '%.*s'",
                           NAME(type), NAME(c->proto));
            continue;
        }
        if (!marker) check_conformance(cx, c);
    }
}
