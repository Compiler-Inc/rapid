/* ck_override.c: the word `override`, what may be overridden, and by what. */
#include "ck.h"
#include "dcl_in.h"
#include "dcl_lists.h"

#include <string.h>

#define NAME(d) (int)(d)->name.len, (d)->name.ptr

static bool in_module(const Dcl *d) { return d->file != UINT32_MAX && !dcl_from_image(d); }

static const char *plain_word(const Dcl *d) {
    return d->kind == DCL_FUNC ? "method" : d->kind == DCL_VAR ? "property" : d->kind == DCL_SUBSCRIPT ? "subscript" : "initializer";
}

static const char *word_of(const Dcl *d) {
    const bool is_static = d->flags & DCL_F_STATIC;
    switch (d->kind) {
        case DCL_FUNC: return !is_static ? "instance method" : dcl_mods(d) & MOD_STATIC ? "static method" : "class method";
        case DCL_VAR: return !is_static ? "property" : dcl_mods(d) & MOD_STATIC ? "static property" : "class property";
        default: return plain_word(d);
    }
}

/* ---- The members above ---- */

/* A member of a superclass with the same kind and name. `fits`: whether `d` overrides it, as far as the types tell. */
typedef struct Above {
    const Dcl *d;
    const Ty *type;                 /* seen from the class of `d`; NULL: not known */
    bool labels;                    /* the same labels */
    bool unavailable;               /* the superclass member is marked unavailable */
    TyAnswer fits;
} Above;
typedef ONE_VEC(Above) AboveVec;

/* The type of `m`, a member of `cls` or of an extension of it. */
static const Ty *type_from_below(OneCx *cx, const Dcl *m, const Ty *cls) {
    const Ty *t = dcl_type(cx, m);
    const GenSig *of_cls, *own;
    if (!ty_known(t) || !cls->as.nominal.arg_count) return ty_known(t) ? t : NULL;
    if (!dcl_sig(cx, cls->as.nominal.decl, &of_cls) || !dcl_sig(cx, m, &own) || of_cls != own) return NULL;
    return dcl_put_args(cx, t, of_cls, cls->as.nominal.args);
}

/* Two types that no conversion joins. Everything but plain values may be a subtype. */
static bool is_plain_value(OneCx *cx, const Ty *t) {
    const Dcl *d = t->kind == TY_NOMINAL ? t->as.nominal.decl : NULL;
    return d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM) && !t->as.nominal.arg_count && !dcl_is_known(cx, d, DCL_K_OPTIONAL);
}

static TyAnswer stands_for(OneCx *cx, const Ty *sub, const Ty *super, const GenSig *sig);

static TyAnswer same(OneCx *cx, const Ty *a, const Ty *b) {
    if (!ty_known(a) || !ty_known(b)) return TY_CANNOT_TELL;
    if (a == b) return TY_YES;
    if (is_plain_value(cx, a) && is_plain_value(cx, b)) return TY_NO;
    if (a->kind == TY_NOMINAL && b->kind == TY_NOMINAL && a->as.nominal.decl == b->as.nominal.decl &&
        a->as.nominal.arg_count == b->as.nominal.arg_count && a->as.nominal.arg_count) {
        const Dcl *d = a->as.nominal.decl;
        if ((d->kind == DCL_STRUCT || d->kind == DCL_ENUM) && !dcl_is_known(cx, d, DCL_K_OPTIONAL)) {
            for (uint32_t i = 0; i < a->as.nominal.arg_count; i++) {
                if (stands_for(cx, a->as.nominal.args[i], b->as.nominal.args[i], NULL) == TY_NO) return TY_NO;
            }
        }
    }
    return TY_CANNOT_TELL;
}

static const Ty *without_sendable(OneCx *cx, const Ty *t) {
    if (!ty_is(t, TY_FUNC) || !t->as.func.sendable) return t;
    TyFunc f = t->as.func;
    f.sendable = false;
    return ty_func(cx, &f);
}

static TyAnswer both(TyAnswer a, TyAnswer b) {
    return a == TY_NO || b == TY_NO ? TY_NO : a == TY_YES && b == TY_YES ? TY_YES : TY_CANNOT_TELL;
}

static bool can_set(OneCx *cx, const Dcl *d, bool *known);

/* `sub` stands where `super` is wanted: the same, a subclass, or either of them in an Optional. */
static TyAnswer stands_for(OneCx *cx, const Ty *sub, const Ty *super, const GenSig *sig) {
    const TyAnswer equal = same(cx, sub, super);
    if (equal != TY_CANNOT_TELL || !ty_known(sub) || !ty_known(super)) return equal;
    sub = dl_without_self(sub);
    super = dl_without_self(super);
    const Ty *of_super = ty_wrapped(cx, super), *of_sub = ty_wrapped(cx, sub);
    if (of_super) return stands_for(cx, of_sub ? of_sub : sub, of_super, sig);
    if (of_sub) return TY_CANNOT_TELL;
    if (sub->kind == TY_TUPLE && super->kind == TY_TUPLE) {
        if (sub->as.tuple.count != super->as.tuple.count) return TY_NO;
        TyAnswer all = TY_YES;
        for (uint32_t i = 0; i < sub->as.tuple.count; i++) {
            const Ty *s = sub->as.tuple.elems[i].type, *t = super->as.tuple.elems[i].type;
            if (!s || !t || s->kind == TY_PACK_EXPANSION || t->kind == TY_PACK_EXPANSION) return TY_CANNOT_TELL;
            all = both(all, stands_for(cx, s, t, sig));
        }
        return all;
    }
    if ((sub->kind == TY_TUPLE && is_plain_value(cx, super)) || (super->kind == TY_TUPLE && is_plain_value(cx, sub))) return TY_NO;
    const Dcl *a = ty_decl(sub), *b = ty_decl(super);
    if (sub == super || without_sendable(cx, sub) == without_sendable(cx, super)) return TY_YES;     /* ck_keeps_sendable is a rule of its own */
    if (!a || !b) return TY_CANNOT_TELL;
    if (a->kind == DCL_CLASS && b->kind == DCL_CLASS) return dl_is_subclass(cx, sub, super, sig);
    return (a->kind == DCL_CLASS) != (b->kind == DCL_CLASS) && (is_plain_value(cx, sub) || is_plain_value(cx, super)) ? TY_NO : TY_CANNOT_TELL;
}

/* The parameters may take more and the result may be less; what is thrown is a rule of its own. */
static TyAnswer func_fits(OneCx *cx, const Dcl *d, const Ty *own, const Ty *base, const GenSig *sig) {
    if (!ty_is(own, TY_FUNC) || !ty_is(base, TY_FUNC)) return TY_CANNOT_TELL;
    const TyFunc *a = &own->as.func, *b = &base->as.func;
    if (a->param_count != b->param_count) return TY_NO;
    TyAnswer all = TY_YES;
    for (uint32_t i = 0; i < a->param_count; i++) {
        if ((a->params[i].own == TY_OWN_INOUT) != (b->params[i].own == TY_OWN_INOUT) || a->params[i].variadic != b->params[i].variadic) return TY_NO;
        if (a->params[i].own == TY_OWN_INOUT) all = both(all, same(cx, b->params[i].type, a->params[i].type));
        else all = both(all, stands_for(cx, b->params[i].type, a->params[i].type, sig));
    }
    if (d->kind == DCL_INIT) return all;
    all = both(all, stands_for(cx, a->result, b->result, sig));
    return d->kind == DCL_FUNC && a->async != b->async ? TY_NO : all;
}

static bool same_labels(OneCx *cx, const Dcl *a, const Dcl *b, bool *known) {
    if (a->kind == DCL_VAR) return true;
    return dl_same_name(cx, a, b, known);
}

static uint32_t param_count(OneCx *cx, const Dcl *d) {
    const DclParam *params;
    uint32_t n;
    return d->kind == DCL_VAR || !dcl_params(cx, d, &params, &n) ? 0 : n;
}

static bool same_own_generics(OneCx *cx, const Dcl *d, const Dcl *m, const Dcl *cls, const Dcl *owner, bool *known) {
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_SUBSCRIPT) return true;
    const GenSig *ds = NULL, *ms = NULL, *cs = NULL, *os = NULL;
    if (!dcl_sig(cx, d, &ds) || !dcl_sig(cx, m, &ms) || !dcl_sig(cx, cls, &cs) || !dcl_sig(cx, owner, &os)) {
        *known = false;
        return false;
    }
    const uint32_t cd = cs ? cs->depth_count : 0, od = os ? os->depth_count : 0;
    const uint32_t dd = ds ? ds->depth_count : 0, md = ms ? ms->depth_count : 0;
    if (dd < cd || md < od) return true;
    if (dd - cd != md - od) return false;
    if (dd == cd) return true;
    if (ds->depth_counts[cd] != ms->depth_counts[od]) return false;
    uint32_t db = 0, mb = 0;
    for (uint32_t i = 0; i < cd; i++) db += ds->depth_counts[i];
    for (uint32_t i = 0; i < od; i++) mb += ms->depth_counts[i];
    for (uint32_t i = 0; i < ds->depth_counts[cd]; i++) {
        const GenParam *a = &ds->params[db + i], *b = &ms->params[mb + i];
        if (a->is_pack != b->is_pack || a->is_value != b->is_value ||
            a->not_copyable != b->not_copyable || a->not_escapable != b->not_escapable) return false;
    }
    uint32_t da = 0, ma = 0;
    for (uint32_t i = 0; i < ds->req_count; i++)
        if (ds->reqs[i].subject && ds->reqs[i].subject->kind == TY_PARAM && ds->reqs[i].subject->as.param.depth >= cd) da++;
    for (uint32_t i = 0; i < ms->req_count; i++)
        if (ms->reqs[i].subject && ms->reqs[i].subject->kind == TY_PARAM && ms->reqs[i].subject->as.param.depth >= od) ma++;
    if (da != ma) return false;
    for (uint32_t i = 0; i < ds->req_count; i++) {
        const GenReq *a = &ds->reqs[i];
        if (!a->subject || a->subject->kind != TY_PARAM || a->subject->as.param.depth < cd) continue;
        bool matched = false;
        for (uint32_t j = 0; j < ms->req_count; j++) {
            const GenReq *b = &ms->reqs[j];
            if (!b->subject || b->subject->kind != TY_PARAM || b->subject->as.param.depth < od) continue;
            if (a->kind != b->kind ||
                a->subject->as.param.depth - cd != b->subject->as.param.depth - od ||
                a->subject->as.param.index != b->subject->as.param.index ||
                a->proto != b->proto) continue;
            if (a->kind == GEN_CONFORMS || a->kind == GEN_INVERSE || a->kind == GEN_ANY_OBJECT || a->type == b->type ||
                (a->type && b->type && a->type->kind == TY_PARAM && b->type->kind == TY_PARAM &&
                 a->type->as.param.depth >= cd && b->type->as.param.depth >= od &&
                 a->type->as.param.depth - cd == b->type->as.param.depth - od &&
                 a->type->as.param.index == b->type->as.param.index)) {
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    return true;
}

/* Collect matching members from one superclass or an `@objc` protocol adopted by a foreign superclass. */
static bool add_above_owner(OneCx *cx, const Dcl *d, const Ty *of_d, const GenSig *own, const Dcl *cls, const Dcl *owner,
                            const Ty *super_ty, bool only_convenience, AboveVec *out) {
    DclList found;
    if (!dcl_lookup(cx, owner, d->name, &found)) return false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *m = found.items[i];
        if (only_convenience && !(m->flags & DCL_F_CONVENIENCE)) continue;
        if (m->kind != d->kind || ((m->flags ^ d->flags) & DCL_F_STATIC) || !dcl_visible(m, dcl_rec(d)->in) || !ck_sees(cx, m, d, d->file)) continue;
        const bool unavail = (m->flags & DCL_F_UNAVAILABLE) != 0 || dcl_says_unavailable(cx, m);
        if (unavail && !(d->flags & DCL_F_OVERRIDE)) continue;
        bool known = true;
        const Ty *m_ty = owner->kind == DCL_PROTOCOL ? ty_of_member(cx, super_ty, m, own) : type_from_below(cx, m, super_ty);
        if (!ty_known(m_ty)) m_ty = NULL;
        Above a = {.d = m, .type = m_ty, .unavailable = unavail};
        a.labels = same_labels(cx, d, m, &known);
        if (!known) return false;
        if (!a.labels && param_count(cx, d) != param_count(cx, m)) continue;
        a.fits = !a.type ? TY_CANNOT_TELL : d->kind == DCL_VAR ? stands_for(cx, of_d, a.type, own) : func_fits(cx, d, of_d, a.type, own);
        if (a.fits == TY_YES && d->kind != DCL_VAR) {
            bool sig_known = true;
            if (!same_own_generics(cx, d, m, cls, owner, &sig_known)) a.fits = sig_known ? TY_NO : TY_CANNOT_TELL;
        }
        if (d->kind == DCL_VAR && a.fits == TY_YES && of_d != a.type && (ty_is(of_d, TY_TUPLE) || ty_is(a.type, TY_TUPLE))) {
            bool can_known = true;
            if (!in_module(m) || can_set(cx, m, &can_known) || !can_known) a.fits = TY_CANNOT_TELL;
        }
        *ONE_PUSH(cx->scratch, out) = a;
    }
    return true;
}

/* All members of that kind and name that the superclasses have and `d` can see, the nearest first. *foreign: a class from a
 * header is among them, and not all that it declares is known. False: not known. */
static bool find_above(OneCx *cx, const Dcl *d, const Dcl *cls, AboveVec *out, bool *foreign) {
    const GenSig *sig, *own;
    if (!dl_is_rooted(cx, cls) || !dcl_sig(cx, cls, &sig) || !dcl_sig(cx, d, &own)) return false;
    const Ty *of_d = dcl_type(cx, d), *t = dl_without_self(dcl_self_type(cx, cls));
    if (!ty_known(of_d) || !ty_known(t)) return false;
    bool only_convenience = false;
    for (t = ty_superclass(cx, t, sig); t; t = ty_superclass(cx, t, sig)) {
        const Dcl *c = ty_known(t) ? ty_decl(t) : NULL;
        if (!c || !add_above_owner(cx, d, of_d, own, cls, c, t, only_convenience, out)) return false;
        /* A source class already lists its inherited designated initializers. Looking past it would bring back
         * those it did not inherit. Required convenience initializers still live on the declaring class. */
        if (d->kind == DCL_INIT && in_module(c)) only_convenience = true;
        const bool is_foreign = dcl_foreign(cx, c) != NULL;
        *foreign |= is_foreign;
        if (d->kind != DCL_INIT && is_foreign) {
            DclVec adopted = {0};
            if (!dcl_image_protocols(cx, c, &adopted)) return false;
            for (uint32_t i = 0; i < adopted.count; i++) {
                if ((adopted.items[i]->flags & DCL_F_OBJC) && !add_above_owner(cx, d, of_d, own, cls, adopted.items[i], t, false, out)) return false;
            }
        }
    }
    return true;
}

/* ---- Rules for a member that overrides `base` ---- */

static bool lacks_sendable(OneCx *cx, const Ty *given, const Ty *wanted) {
    const Ty *a = ty_known(given) ? ty_wrapped(cx, given) : NULL, *b = ty_known(wanted) ? ty_wrapped(cx, wanted) : NULL;
    given = a ? a : given;
    wanted = b ? b : wanted;
    return ty_is(given, TY_FUNC) && ty_is(wanted, TY_FUNC) && wanted->as.func.sendable && !given->as.func.sendable;
}

bool ck_keeps_sendable(OneCx *cx, const Ty *own, const Ty *wanted) {
    if (!ty_is(own, TY_FUNC) || !ty_is(wanted, TY_FUNC) || own->as.func.param_count != wanted->as.func.param_count) return true;
    for (uint32_t i = 0; i < own->as.func.param_count; i++)
        if (lacks_sendable(cx, wanted->as.func.params[i].type, own->as.func.params[i].type)) return false;
    return !lacks_sendable(cx, own->as.func.result, wanted->as.func.result);
}

/* Who calls the base does not know that it has to go to an actor first. A call that waits can do that. */
static bool leaves_actor(OneCx *cx, const Dcl *d, const Dcl *base) {
    if (d->kind == DCL_INIT || !in_module(base) || d->flags & DCL_F_ASYNC) return false;
    const DclIso own = dcl_isolation(cx, d), above = dcl_isolation(cx, base);
    if (own.kind != DCL_ISO_GLOBAL_ACTOR || own.older || above.older || own.maybe || above.maybe) return false;
    return above.kind == DCL_ISO_NONE || (above.kind == DCL_ISO_GLOBAL_ACTOR && ty_known(own.actor) && ty_known(above.actor) && own.actor != above.actor);
}

/* Known only for what stands in this module and is written out. */
static bool can_set(OneCx *cx, const Dcl *d, bool *known) {
    DclStorage s;
    if (d->flags & DCL_F_LET) return false;
    if (!dcl_storage(cx, d, &s)) return *known = false;
    return dcl_accessor(cx, d, DCL_SET) != NULL;
}

static bool only_observes(const Dcl *d) {
    const AstAccessor *accs;
    uint32_t count;
    const AstExpr *init;
    bool block;
    if (!dcl_storage_ast(d, &accs, &count, &init, &block) || !count) return false;
    for (uint32_t i = 0; i < count; i++)
        if (!sv_eq_cstr(accs[i].kind, "willSet") && !sv_eq_cstr(accs[i].kind, "didSet")) return false;
    return true;
}

static bool has_lazy_storage(const Dcl *d) {
    const DclBody *body = d->parent ? dcl_rec(d->parent)->body : NULL;
    for (uint32_t i = 0; body && i < body->members.count; i++) {
        const Dcl *m = body->members.items[i];
        if (dcl_is_lazy_storage(m) && sv_eq(dcl_member_label(m), d->name)) return true;
    }
    return false;
}

static bool is_written_stored(OneCx *cx, const Dcl *d) {
    const AstAccessor *accs;
    uint32_t count;
    const AstExpr *init;
    bool block;
    if (d->kind != DCL_VAR) return false;
    if ((d->flags & DCL_F_LAZY) || has_lazy_storage(d)) return true;
    if (!dcl_storage_ast(d, &accs, &count, &init, &block) || block || count) return false;
    for (uint32_t i = 0; i < d->ast->attrs.count; i++) {
        const Dcl *what = NULL;
        const DclAttr role = dcl_attr_at(cx, &d->ast->attrs.items[i], d->parent, d->file, false, &what);
        if (role != DCL_ATTR_BUILT_IN && role != DCL_ATTR_GLOBAL_ACTOR) return false;
    }
    return true;
}

static bool check_storage(OneCx *cx, const Dcl *d, const Dcl *base) {
    bool known = true;
    const SrcLoc loc = ck_loc(cx, d);
    if (d->kind == DCL_VAR && is_written_stored(cx, d))
        return ck_error(cx, loc, "override_with_stored_property", "cannot override with a stored property '%.*s'", NAME(d));
    if (!in_module(base)) return true;
    const bool base_sets = can_set(cx, base, &known), observes = only_observes(d);
    if (!known) return true;
    if (observes && !base_sets)
        return ck_error(cx, loc, "observing_readonly_property", "cannot observe read-only property '%.*s'; it can't change", NAME(d));
    if (observes) return true;
    const bool sets = can_set(cx, d, &known);
    if (known && base_sets && !sets && dcl_sees_setter(cx, base) && !(dcl_mods(base) & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET)))
        return ck_error(cx, loc, "override_mutable_with_readonly_property", "cannot override mutable %s with read-only %s '%.*s'",
                        d->kind == DCL_VAR ? "property" : "subscript", d->kind == DCL_VAR ? "property" : "subscript", NAME(d));
    return true;
}

static DclAccess least(DclAccess a, DclAccess b) { return a < b ? a : b; }

/* As accessible as what it overrides and its class allow. Private: seen in the type, so it cannot be compared. */
static bool check_access(OneCx *cx, const Dcl *d, const Dcl *base, const Dcl *cls) {
    if (d->kind == DCL_INIT || !in_module(base)) return true;
    const DclAccess of_class = least(cls->access, DCL_PUBLIC), of_base = least(dcl_formal_access(base), DCL_PUBLIC);
    const DclAccess has = dcl_formal_access(d), needed = least(of_class, of_base);
    if (needed <= DCL_FILEPRIVATE) return true;
    if (has < needed)
        return ck_error(cx, ck_loc(cx, d), "override_not_accessible", "overriding %s must be as accessible as %s", word_of(d),
                        of_class < of_base ? "its enclosing type" : "the declaration it overrides");
    const uint64_t mods = dcl_mods(d);
    const DclAccess set = mods & MOD_PRIVATE_SET ? DCL_PRIVATE : mods & MOD_FILEPRIV_SET ? DCL_FILEPRIVATE : mods & MOD_INTERNAL_SET ? DCL_INTERNAL
                        : mods & MOD_PACKAGE_SET ? DCL_PACKAGE : DCL_OPEN;
    bool known = true;
    if (set >= needed || (dcl_mods(base) & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET)) || !can_set(cx, base, &known)) return true;
    return ck_error(cx, ck_loc(cx, d), "override_not_accessible", "setter of overriding %s must be as accessible as %s", word_of(d),
                    of_class < of_base ? "its enclosing type" : "the declaration it overrides");
}

static bool is_objc(const Dcl *d) { return (d->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) != 0; }

/* `d` has the word, or gets the error that it needs it; both go on only while there is no other error. */
static void check_pair(OneCx *cx, const Dcl *d, const Dcl *base, const Dcl *cls) {
    const SrcLoc loc = ck_loc(cx, d);
    if (is_written_stored(cx, d)) {
        (void)check_storage(cx, d, base);
        return;
    }
    if (!(d->flags & DCL_F_OVERRIDE) && !(d->flags & DCL_F_REQUIRED && base->flags & DCL_F_REQUIRED)) {
        if (d->kind == DCL_INIT && base->flags & DCL_F_REQUIRED)
            (void)ck_error(cx, loc, "required_initializer_missing_keyword", "'required' modifier must be present on all overrides of a required initializer");
        else
            (void)ck_error(cx, loc, "missing_override", "overriding declaration requires an 'override' keyword");
        return;
    }
    if ((base->flags & DCL_F_UNAVAILABLE) || dcl_says_unavailable(cx, base)) {
        (void)ck_error(cx, loc, "cannot_override_unavailable", "cannot override '%.*s' which has been marked unavailable", NAME(base));
        return;
    }
    if (base->flags & DCL_F_LET && d->kind == DCL_VAR) {
        if (only_observes(d)) (void)ck_error(cx, loc, "observing_readonly_property", "cannot observe read-only property '%.*s'; it can't change", NAME(d));
        else (void)ck_error(cx, loc, "override_let_property", "cannot override immutable 'let' property '%.*s' with the getter of a 'var'", NAME(d));
        return;
    }
    if (in_module(base) && dcl_mods(base) & MOD_STATIC) {
        (void)ck_error(cx, loc, "override_static", "cannot override %s", word_of(base));
        return;
    }
    if (dcl_mods(base) & MOD_FINAL) {
        (void)ck_error(cx, loc, "override_final", "%s overrides a 'final' %s", word_of(d), word_of(base));
        return;
    }
    if (!check_access(cx, d, base, cls)) return;
    if (ck_is_newer(cx, d, base) && ck_is_newer(cx, d, cls)) {
        (void)ck_error(cx, loc, "override_less_available", "overriding '%.*s' must be as available as declaration it overrides", NAME(d));
        return;
    }
    if (d->kind == DCL_INIT && d->flags & DCL_F_FAILABLE && !(base->flags & DCL_F_FAILABLE) && !(d->flags & DCL_F_IUO)) {
        (void)ck_error(cx, loc, "failable_initializer_override", "failable initializer '%s' cannot override a non-failable initializer", ck_name(cx, d));
        return;
    }
    if (leaves_actor(cx, d, base)) {
        (void)ck_error(cx, loc, "actor_isolation_override_mismatch", "%s '%s' has different actor isolation from the %s that it overrides", word_of(d), ck_name(cx, d),
                       plain_word(d));
        return;
    }
    if (cx->options->language_mode >= 6 && d->kind == DCL_FUNC && in_module(base) && !ck_keeps_sendable(cx, dcl_type(cx, d), dcl_type(cx, base))) {
        (void)ck_error(cx, loc, "override_sendability_mismatch", "declaration '%s' has a type with different sendability from any potential overrides", ck_name(cx, d));
        return;
    }
    if (d->kind == DCL_FUNC || d->kind == DCL_INIT) {
        const Ty *a = dcl_type(cx, d), *b = dcl_type(cx, base);
        if (ty_is(a, TY_FUNC) && ty_is(b, TY_FUNC) && a->as.func.thrown && !b->as.func.thrown)
            (void)ck_error(cx, loc, "override_with_more_effects", "cannot override non-throwing %s with throwing %s", word_of(d), word_of(d));
        return;
    }
    (void)check_storage(cx, d, base);
}

/* Members of extensions have no entry in the table of the class. */
static bool check_places(OneCx *cx, const Dcl *d, const Dcl *base) {
    if (d->kind == DCL_INIT || (is_objc(base) && (is_objc(d) || d->parent->kind != DCL_EXTENSION))) return true;
    const Dcl *cls = dcl_class_around(base);
    if (!cls) return true;
    if (base->parent->kind == DCL_EXTENSION)
        return ck_error(cx, ck_loc(cx, d), "override_decl_extension", "%s%s '%s' is declared in extension of '%.*s' and cannot be overridden",
                        is_objc(base) ? "" : "non-'@objc' ", word_of(base), ck_name(cx, base), NAME(cls));
    if (d->parent->kind == DCL_EXTENSION)
        return ck_error(cx, ck_loc(cx, d), "override_decl_extension", "%s%s '%s' declared in '%.*s' cannot be overridden from extension",
                        is_objc(base) ? "" : "non-'@objc' ", word_of(base), ck_name(cx, base), NAME(cls));
    return true;
}

/* ---- One member ---- */

static void say_nothing_above(OneCx *cx, const Dcl *d) {
    const char *id = d->kind == DCL_FUNC ? "method_does_not_override" : d->kind == DCL_VAR ? "property_does_not_override"
                   : d->kind == DCL_SUBSCRIPT ? "subscript_does_not_override" : "initializer_does_not_override";
    (void)ck_error(cx, ck_loc(cx, d), id, "%s does not override %s%s from its superclass", plain_word(d),
                   d->kind == DCL_INIT ? "a designated " : "any ", plain_word(d));
}

void ck_check_override(OneCx *cx, const Dcl *d) {
    if (d->kind != DCL_FUNC && d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT && d->kind != DCL_INIT) return;
    const Dcl *cls = dcl_nominal(cx, d);
    if (!cls || cls->kind != DCL_CLASS || dcl_says_unavailable(cx, d)) return;
    const bool says = d->flags & DCL_F_OVERRIDE;
    AboveVec above = {0};
    bool foreign = false;
    if (!find_above(cx, d, cls, &above, &foreign)) return;
    const Above *base = NULL, *relabelled = NULL;
    bool unclear = false, several = false, convenience = false, hidden = false;
    for (uint32_t i = 0; i < above.count; i++) {
        const Above *a = &above.items[i];
        /* Nobody overrides a convenience init, only a required one. */
        if (d->kind == DCL_INIT && a->d->flags & DCL_F_CONVENIENCE && !(a->d->flags & DCL_F_REQUIRED)) {
            convenience |= a->labels;
            if (a->labels && a->fits == TY_YES) hidden = true;               /* it overrides the one above it, which nobody meets */
            continue;
        }
        if (a->fits == TY_CANNOT_TELL) unclear = true;
        if (a->labels && a->fits == TY_YES && !base && !hidden) base = a;
        if (a->labels || a->fits != TY_YES) continue;
        several |= relabelled != NULL;
        if (!relabelled) relabelled = a;
    }
    /* A property has one name: another type is an error of its own, with or without the word. */
    if (!base && d->kind == DCL_VAR && above.count && above.items[0].fits == TY_NO) {
        if (!check_places(cx, d, above.items[0].d)) return;
        if (is_written_stored(cx, d) && says) (void)check_storage(cx, d, above.items[0].d);
        else (void)ck_error(cx, ck_loc(cx, d), "override_property_type_mismatch", "property '%.*s' with type '%s' cannot override a property with type '%s'",
                            NAME(d), ck_type_text(cx, dcl_type(cx, d)), ck_type_text(cx, above.items[0].type));
        return;
    }
    if (base) {
        if (check_places(cx, d, base->d)) check_pair(cx, d, base->d, cls);
        return;
    }
    if (!says || unclear || (foreign && above.count)) return;
    if (several && !convenience)
        (void)ck_error(cx, ck_loc(cx, d), "override_multiple_decls_arg_mismatch", "declaration '%s' has different argument labels from any potential overrides",
                       ck_name(cx, d));
    else if (relabelled && !convenience)
        (void)ck_error(cx, ck_loc(cx, d), "override_argument_name_mismatch", "argument labels for %s '%s' do not match those of overridden %s '%s'",
                       plain_word(d), ck_name(cx, d), plain_word(d), ck_name(cx, relabelled->d));
    else if (!foreign)
        say_nothing_above(cx, d);
}

/* ---- Required inits ---- */

/* Stock says it where it would add the init: on the line after the last one, else after the brace of the class. */
static SrcLoc place_for_init(const Dcl *cls) {
    const AstDecl *a = cls->ast;
    SrcLoc at = a->as.type_decl.open.line ? a->as.type_decl.open : cls->loc;
    for (uint32_t i = 0; i < a->as.type_decl.member_count; i++) {
        const AstDecl *m = a->as.type_decl.members[i];
        if (m->kind == DECL_INIT && m->as.func_decl.body_end.line) at = m->as.func_decl.body_end;
    }
    at.line++;
    at.col = 1;
    return at;
}

void ck_check_required(OneCx *cx, const Dcl *cls) {
    const DclBody *b = dcl_rec(cls)->body;
    const Dcl *designated = NULL;
    for (uint32_t i = 0; i < b->members.count; i++) {
        const Dcl *m = b->members.items[i];
        if (m->kind == DCL_INIT && m->ast && !(m->flags & (DCL_F_CONVENIENCE | DCL_F_IMPLICIT))) designated = m;
    }
    if (!designated || !dl_is_rooted(cx, cls)) return;                       /* it inherits them */
    const GenSig *sig;
    if (!dcl_sig(cx, cls, &sig)) return;
    const Ty *t = ty_superclass(cx, dl_without_self(dcl_self_type(cx, cls)), sig);
    DclVec asked = {0};
    for (; t; t = ty_superclass(cx, t, sig)) {
        const Dcl *c = ty_known(t) ? ty_decl(t) : NULL;
        DclList inits;
        if (!c || !in_module(c) || !dcl_lookup(cx, c, designated->name, &inits)) return;
        for (uint32_t i = 0; i < inits.count; i++) {
            const Dcl *r = inits.items[i];
            if (r->kind != DCL_INIT || !(r->flags & DCL_F_REQUIRED) || !r->ast) continue;
            bool known = true, answered = false;
            /* An init with those labels answers, or gets an error of its own. */
            for (uint32_t k = 0; k < b->members.count && !answered; k++)
                answered = !(b->members.items[k]->flags & DCL_F_IMPLICIT) && dl_same_name(cx, b->members.items[k], r, &known);
            for (uint32_t k = 0; k < asked.count && !answered; k++) answered = dl_same_name(cx, asked.items[k], r, &known);
            if (answered || !known) continue;
            *ONE_PUSH(cx->scratch, &asked) = r;
            /* An unavailable override still supersedes the requirement of an ancestor. */
            if (r->flags & DCL_F_UNAVAILABLE) continue;
            (void)ck_error(cx, place_for_init(cls), "required_initializer_missing", "'required' initializer '%s' must be provided by subclass of '%.*s'",
                           ck_name(cx, r), NAME(c));
        }
    }
}
