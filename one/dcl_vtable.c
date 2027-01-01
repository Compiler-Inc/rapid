/*
 * dcl_vtable.c: which member overrides which, and the slots of a class.
 *
 * A member gets a slot of its own if nothing that it overrides has one, if more code may see it than the overridden one,
 * or if its type differs in a way that calls notice. It fills the slots of all that it overrides, however far up.
 */
#include "dcl_in.h"
#include "dcl_lists.h"

#include <stdlib.h>
#include <string.h>

/* ---- Does the type of an override fit the slot? ---- */

typedef enum DlFit {
    DL_FIT_NO = 0,      /* no override of it */
    DL_FIT_UNKNOWN,
    DL_FIT_LOOSE,       /* needs a slot of its own: callers convert */
    DL_FIT_SLOT,        /* another type, held the same way */
    DL_FIT_SAME
} DlFit;

static DlFit worse(DlFit a, DlFit b) {
    return a < b ? a : b;
}

static bool is_class_type(const Ty *t) {
    t = dl_without_self(t);
    const Dcl *d = t->kind == TY_NOMINAL ? t->as.nominal.decl : NULL;
    return d && dl_is_class(d);
}


/* An object, or the metatype of a class: Optional costs nothing around it. Measured: a parameter `T: AnyObject` and the
 * metatype of an existential do not count. */
static bool is_pointer(const Ty *t) {
    return is_class_type(t) || ty_is_object_existential(t) || (t->kind == TY_METATYPE && is_class_type(t->as.inner));
}

static DlFit fit_types(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in, bool imported);

/* `from` is what one side has, `to` what the other wants. */
static DlFit fit_optional(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in, bool imported) {
    const Ty *f = ty_wrapped(cx, from), *t = ty_wrapped(cx, to);
    if (!t) {
        if (imported && f && !ty_wrapped(cx, f)) return worse(fit_types(cx, f, to, in, false), DL_FIT_LOOSE);
        return DL_FIT_NO;                                       /* an Optional does not become a value */
    }
    const DlFit inner = fit_types(cx, f ? f : from, t, in, imported);
    if (inner <= DL_FIT_UNKNOWN) return inner;
    if (is_pointer(f ? f : from) && is_pointer(t)) return worse(inner, DL_FIT_SLOT);
    /* One Optional on both sides changes nothing, a second one is not looked through. */
    return f && !ty_wrapped(cx, f) && !ty_wrapped(cx, t) ? inner : DL_FIT_LOOSE;
}

static DlFit fit_tuples(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in, bool imported) {
    DlFit all = DL_FIT_SLOT;
    if (from->as.tuple.count != to->as.tuple.count) return DL_FIT_NO;
    for (uint32_t i = 0; i < from->as.tuple.count; i++) {
        const TyElem *a = &from->as.tuple.elems[i], *b = &to->as.tuple.elems[i];
        all = worse(all, fit_types(cx, a->type, b->type, in, imported));
    }
    return all;
}

static DlFit fit_thrown(OneCx *cx, const TyFunc *from, const TyFunc *to) {
    if (from->thrown == to->thrown) return DL_FIT_SAME;
    if (!to->thrown) return DL_FIT_NO;
    if (!from->thrown) return DL_FIT_LOOSE;
    const Dcl *error = dcl_known(cx, DCL_K_ERROR);
    const Ty *t = to->thrown;
    if (!error) return DL_FIT_UNKNOWN;
    return t->kind == TY_EXIST && t->as.exist.proto_count == 1 && t->as.exist.protos[0] == error ? DL_FIT_LOOSE
                                                                                                 : DL_FIT_NO;
}

/* `values`: functions as values, where every mark counts. The isolation and the ownership of a method do not. */
static DlFit fit_funcs(OneCx *cx, const TyFunc *from, const TyFunc *to, const GenSig *in, bool values, bool imported) {
    DlFit all = DL_FIT_SLOT;
    if (from->param_count != to->param_count) return DL_FIT_NO;
    if (from->async && !to->async) return DL_FIT_NO;
    if (from->async != to->async) all = DL_FIT_LOOSE;
    if (values) {
        if (from->rep != to->rep) return DL_FIT_UNKNOWN;
        if (from->sendable != to->sendable || from->iso != to->iso || from->global_actor != to->global_actor ||
            from->escaping != to->escaping || from->sending_result != to->sending_result) {
            all = DL_FIT_LOOSE;
        }
    }
    all = worse(all, fit_thrown(cx, from, to));
    for (uint32_t i = 0; i < from->param_count; i++) {
        const TyParam *a = &from->params[i], *b = &to->params[i];
        if (a->variadic != b->variadic || (a->own == TY_OWN_INOUT) != (b->own == TY_OWN_INOUT)) return DL_FIT_NO;
        if (a->own == TY_OWN_INOUT && a->type != b->type) return DL_FIT_NO;
        if (values && a->own != b->own) all = worse(all, DL_FIT_UNKNOWN);
        all = worse(all, fit_types(cx, b->type, a->type, in, imported));
    }
    return worse(all, fit_types(cx, from->result, to->result, in, imported));
}

/* Can a value of type `from` stand where `to` is expected, and is it held the same way? */
static DlFit fit_types(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in, bool imported) {
    from = dl_without_self(from);
    to = dl_without_self(to);
    if (from == to) return DL_FIT_SAME;
    if (!ty_known(from) || !ty_known(to)) return DL_FIT_UNKNOWN;
    if (ty_wrapped(cx, from) || ty_wrapped(cx, to)) return fit_optional(cx, from, to, in, imported);
    if (from->kind == TY_METATYPE && to->kind == TY_METATYPE) {
        if (!is_class_type(from->as.inner) || !is_class_type(to->as.inner)) return DL_FIT_NO;
        return fit_types(cx, from->as.inner, to->as.inner, in, imported);
    }
    if (is_class_type(from) && is_class_type(to)) {
        const TyAnswer sub = dl_is_subclass(cx, from, to, in);
        return sub == TY_YES ? DL_FIT_SLOT : sub == TY_NO ? DL_FIT_NO : DL_FIT_UNKNOWN;
    }
    if (from->kind == TY_TUPLE && to->kind == TY_TUPLE) return fit_tuples(cx, from, to, in, imported);
    if (from->kind == TY_FUNC && to->kind == TY_FUNC) return fit_funcs(cx, &from->as.func, &to->as.func, in, true, imported);
    if (to->kind == TY_EXIST) {
        DlFit all = to->as.exist.any_object || to->as.exist.superclass || to->as.exist.req_count ? DL_FIT_UNKNOWN
                                                                                                 : DL_FIT_LOOSE;
        for (uint32_t i = 0; i < to->as.exist.proto_count; i++) {
            const Conf *conf;
            const TyAnswer a = ty_conforms(cx, from, to->as.exist.protos[i], in, &conf);
            if (a == TY_NO) return DL_FIT_NO;
            if (a == TY_CANNOT_TELL) all = DL_FIT_UNKNOWN;
        }
        return all;
    }
    if (from->kind == TY_NOMINAL && to->kind == TY_NOMINAL && from->as.nominal.decl == to->as.nominal.decl) {
        return DL_FIT_UNKNOWN;                                      /* an array of a subclass, say */
    }
    return DL_FIT_NO;
}

/* ---- Overriding a member of a superclass ---- */

static const Dcl *class_around(const Dcl *d) {
    const Dcl *p = d->parent;
    return p && dl_is_class(p) ? p : NULL;
}

/* `target`, a superclass of `cls`, with the arguments that it has seen from `cls`. NULL: not known. */
static const Ty *super_seen(OneCx *cx, const Dcl *cls, const Dcl *target) {
    const GenSig *sig;
    if (!dcl_sig(cx, cls, &sig)) return NULL;
    for (const Ty *t = dl_without_self(dcl_type(cx, cls)); ty_known(t); t = ty_superclass(cx, t, sig)) {
        if (ty_decl(t) == target) return t;
    }
    return NULL;
}

/* Does the type of `d` fit that of `base`, a member of `super` with the same name? */
static DlFit fit_member(OneCx *cx, const Dcl *d, const Dcl *base, const Ty *super) {
    const GenSig *cls_sig, *super_sig, *base_sig, *sig, *common;
    const Ty *const *types;
    if (((d->flags ^ base->flags) & DCL_F_FAILABLE) && !(base->flags & DCL_F_FAILABLE)) return DL_FIT_NO;
    if (!dcl_sig(cx, d->parent, &cls_sig) || !dcl_sig(cx, ty_decl(super), &super_sig) || !dcl_sig(cx, d, &sig) ||
        !dcl_sig(cx, base, &base_sig)) {
        return DL_FIT_UNKNOWN;
    }
    const uint32_t own = (sig ? sig->param_count : 0) - (cls_sig ? cls_sig->param_count : 0);
    const uint32_t base_own = (base_sig ? base_sig->param_count : 0) - (super_sig ? super_sig->param_count : 0);
    if (own != base_own) return DL_FIT_NO;
    if (!dl_extend_sig(cx, cls_sig, base_sig, super_sig, super->as.nominal.args, super->as.nominal.arg_count, &common,
                       &types)) {
        return DL_FIT_UNKNOWN;
    }
    DlPut put = dl_put_into(cx, base_sig, types, common);
    const Ty *want = dl_put(&put, dcl_type(cx, base)), *have = dcl_type(cx, d);
    DlFit most = DL_FIT_SAME;
    if (common != sig) {                                            /* the override asks less of its parameters */
        const Substs *same = common ? ty_substs_identity(cx, common) : NULL;
        if (!same || !sig) return DL_FIT_UNKNOWN;
        put = dl_put_into(cx, sig, same->types, common);
        const TyAnswer holds = dl_meets_all(&put, sig);
        if (holds != TY_YES) return holds == TY_NO ? DL_FIT_NO : DL_FIT_UNKNOWN;
        have = dl_put(&put, have);
        most = DL_FIT_LOOSE;
    }
    if (!want || !ty_known(have)) return DL_FIT_UNKNOWN;
    const bool imported = dcl_foreign(cx, base) != NULL;
    if (d->kind == DCL_INIT && want->kind == TY_FUNC && have->kind == TY_FUNC) {    /* its own class is its result */
        TyFunc f = have->as.func;
        f.result = want->as.func.result;
        return worse(most, fit_funcs(cx, &f, &want->as.func, common, false, imported));
    }
    if (want->kind == TY_FUNC && have->kind == TY_FUNC && d->kind != DCL_VAR) {
        return want == have ? most : worse(most, fit_funcs(cx, &have->as.func, &want->as.func, common, false, imported));
    }
    return worse(most, fit_types(cx, have, want, common, imported));
}

static bool inside(const Dcl *d, const Dcl *nominal, OneCx *cx) {
    for (; d; d = d->parent) {
        if (d == nominal || (d->kind == DCL_EXTENSION && dcl_nominal(cx, d) == nominal)) return true;
    }
    return false;
}

/* May code at `from` name `d`, whose own access is as written? */
bool dl_can_see(OneCx *cx, const Dcl *d, const Dcl *from) {
    if (d->access >= DCL_INTERNAL) return dcl_visible(d, dcl_rec(dl_storage_of(from))->in);
    if (d->image || d->file != from->file) return false;
    const Dcl *storage = dl_storage_of(d);
    const uint64_t mods = storage->ast ? storage->ast->mods : 0;
    const bool as_private = (mods & MOD_PRIVATE) || (d != storage && d->acc != DCL_GET && d->acc != DCL_READ &&
                                                     d->acc != DCL_BORROW && (mods & MOD_PRIVATE_SET));
    return !as_private || inside(from, dcl_nominal(cx, storage), cx);
}

/* The same for a member of a protocol that the class of a header adopts. */
static DlFit fit_adopted(OneCx *cx, const Dcl *d, const Dcl *base, const Ty *super) {
    const GenSig *sig;
    if (!dcl_sig(cx, d->parent, &sig)) return DL_FIT_UNKNOWN;
    const Ty *want = ty_of_member(cx, super, base, sig), *have = dcl_type(cx, d);
    if (!ty_known(want) || !ty_known(have)) return DL_FIT_UNKNOWN;
    const bool imported = dcl_foreign(cx, base) != NULL;
    if (want->kind != TY_FUNC || have->kind != TY_FUNC || d->kind == DCL_VAR) return fit_types(cx, have, want, sig, imported);
    return want == have ? DL_FIT_SAME : fit_funcs(cx, &have->as.func, &want->as.func, sig, false, imported);
}

/* The best match among the members of `owner`: one superclass, or a protocol that it adopts. False: not known. */
static bool pick_among(OneCx *cx, const Dcl *d, const Ty *super, const Dcl *owner, const Dcl **out) {
    DclList found;
    DlFit best = DL_FIT_NO;
    uint32_t equal = 0;
    bool open = false;
    if (!dcl_lookup(cx, owner, d->name, &found)) return false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *b = found.items[i];
        bool known = true;
        if (dcl_init_traps(b)) continue;                               /* the next class down does not repeat it */
        if (!dl_same_name(cx, d, b, &known)) {
            if (!known) return false;
            continue;
        }
        if (!dl_can_see(cx, b, d)) continue;
        const DlFit fit = owner->kind == DCL_PROTOCOL ? fit_adopted(cx, d, b, super) : fit_member(cx, d, b, super);
        open |= fit == DL_FIT_UNKNOWN;
        if (fit <= DL_FIT_UNKNOWN || fit < best) continue;
        equal = fit == best ? equal + 1u : 1u;
        best = fit;
        *out = b;
    }
    if (open && best != DL_FIT_SAME) return false;
    return equal <= 1;
}

/* A class of a header has the methods and properties of the protocols that it adopts, though it need not declare them. */
static bool pick_base(OneCx *cx, const Dcl *d, const Ty *super, const Dcl **out) {
    const Dcl *cls = ty_decl(super);
    DclVec adopted = {0};
    if (!pick_among(cx, d, super, cls, out)) return false;
    if (*out || d->kind == DCL_INIT || !dcl_foreign(cx, cls)) return true;
    if (!dcl_image_protocols(cx, cls, &adopted)) return false;
    for (uint32_t i = 0; i < adopted.count && !*out; i++) {
        if (adopted.items[i]->flags & DCL_F_OBJC && !pick_among(cx, d, super, adopted.items[i], out)) return false;
    }
    return true;
}

static bool find_base(OneCx *cx, const Dcl *d, const Dcl **out) {
    const bool extends = d->parent && d->parent->kind == DCL_EXTENSION;      /* Objective-C lets those override too */
    const Dcl *cls = extends ? dcl_nominal(cx, d->parent) : d->parent;
    const GenSig *sig;
    *out = NULL;
    if (!cls) return !extends || dcl_unknown(cx, d, "what it extends is not known");
    if (!dl_is_class(cls)) return true;
    /* An init that nobody wrote was made for the one it answers, and takes its parameters from there. */
    if (d->kind == DCL_INIT && dcl_rec(d)->facts && dcl_rec(d)->facts->base_init) {
        *out = dcl_rec(d)->facts->base_init;
        return true;
    }
    const bool required = d->kind == DCL_INIT && (d->flags & DCL_F_REQUIRED);
    if (!(d->flags & DCL_F_OVERRIDE) && !required) return true;
    if (!dl_is_rooted(cx, cls)) return dcl_unknown(cx, d, "a superclass is not known");
    if (!dcl_sig(cx, cls, &sig)) return false;
    const Ty *super = ty_superclass(cx, dl_without_self(dcl_type(cx, cls)), sig);
    for (; super; super = ty_superclass(cx, super, sig)) {
        if (!ty_known(super) || !ty_decl(super)) return dcl_unknown(cx, d, "a superclass is not known");
        if (!pick_base(cx, d, super, out)) return dcl_unknown(cx, d, "which member it overrides is not known");
        if (*out) return true;
    }
    return required || dcl_unknown(cx, d, "what it overrides was not found");
}

/* An accessor overrides the same one of the overridden property, if that has it and code here may name it. */
static bool find_base_accessor(OneCx *cx, const Dcl *d, const Dcl **out) {
    const Dcl *storage, *entries[DCL_ACC_COUNT];
    uint32_t count;
    *out = NULL;
    if (!dcl_overridden(cx, d->parent, &storage)) return false;
    if (!storage) return true;
    if (dcl_foreign(cx, storage)) {
        *out = dcl_accessor(cx, storage, d->acc);
        return true;
    }
    if (!dl_entry_accessors(cx, storage, entries, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (entries[i]->acc == d->acc && dl_can_see(cx, entries[i], d)) *out = entries[i];
    }
    return true;
}

bool dcl_overridden(OneCx *cx, const Dcl *d, const Dcl **out) {
    DlCell *c = dl_cell(cx, d, DL_OVERRIDDEN);
    if (dl_open(cx, c)) {
        const Dcl *base = NULL;
        const Dcl *around = dl_storage_of(d)->parent;
        bool known;
        if (around && around->kind == DCL_PROTOCOL) known = dl_proto_overridden(cx, d, &base);
        else if (d->kind == DCL_ACCESSOR) known = find_base_accessor(cx, d, &base);
        else known = find_base(cx, d, &base);
        dl_close(cx, c, known, base, base != NULL);
    }
    *out = c->items;
    return c->state == DL_KNOWN;
}

/* ---- Slots ---- */

/* MESSAGE: none either, for it overrides what is sent as an Objective-C message, and so does all that overrides it. */
typedef enum DlSlot { DL_SLOT_UNKNOWN = 0, DL_SLOT_NONE, DL_SLOT_MESSAGE, DL_SLOT_OF_BASE, DL_SLOT_OWN } DlSlot;
static DlSlot slot_of(OneCx *cx, const Dcl *d);

/* Always sent as an Objective-C message. */
static bool is_message(OneCx *cx, const Dcl *storage) {
    const uint32_t both = DCL_F_OBJC | DCL_F_DYNAMIC;
    return (storage->flags & both) == both || dl_has_attr(storage, "@NSManaged") || dcl_foreign(cx, storage);
}

/* A convenience init that is not required can take the place of an init of the superclass, but nobody overrides it. */
static bool is_replacing_init(const Dcl *s) {
    return s->kind == DCL_INIT && (s->flags & DCL_F_CONVENIENCE) && !(s->flags & DCL_F_REQUIRED);
}

/* In an actor every member counts as final, and yet those that nobody marked have slots. */
static bool is_marked_final(const Dcl *s) {
    if (s->kind == DCL_INIT || !(s->flags & DCL_F_FINAL)) return false;
    if (s->parent->kind != DCL_ACTOR || (s->flags & (DCL_F_LET | DCL_F_IMPLICIT)) || !s->ast) return true;
    return (s->ast->mods & (MOD_FINAL | MOD_STATIC)) != 0;
}

static bool has_no_slot(OneCx *cx, const Dcl *s) {
    if (s->kind != DCL_FUNC && s->kind != DCL_INIT && !dl_is_storage(s)) return true;
    if (!class_around(s) || is_message(cx, s)) return true;
    if (is_marked_final(s) && !(s->flags & DCL_F_OVERRIDE)) return true;
    return is_replacing_init(s) && !(s->flags & DCL_F_OVERRIDE);
}

/* Code that may see it, as far as slots go. */
static int reach_of(const Dcl *d) {
    if (d->access >= DCL_PUBLIC || dl_has_attr(dl_storage_of(d), "@usableFromInline")) return DCL_PUBLIC;
    return (int)d->access;
}

/* An internal override of a `package` member gets a slot too, a private one does not. */
static bool reaches_further(const Dcl *d, const Dcl *base) {
    const int here = reach_of(d), there = reach_of(base);
    return here > there || (here == DCL_INTERNAL && there == DCL_PACKAGE);
}

/* A getter that stops throwing or suspending cannot be called through the old slot. */
static DlFit fit_effects(OneCx *cx, const Dcl *d, const Dcl *base) {
    const uint32_t effects = DCL_F_THROWS | DCL_F_ASYNC;
    if (d->kind != DCL_ACCESSOR) return DL_FIT_SAME;
    if ((d->flags ^ base->flags) & effects) return DL_FIT_LOOSE;
    const bool typed = (d->acc_ast && d->acc_ast->throws_type) || (base->acc_ast && base->acc_ast->throws_type);
    if (!typed) return DL_FIT_SAME;
    const Ty *have = dcl_type(cx, d), *want = dcl_type(cx, base);
    if (!ty_is(have, TY_FUNC) || !ty_is(want, TY_FUNC) || !have->as.func.thrown || !want->as.func.thrown) return DL_FIT_UNKNOWN;
    if (ty_is_dependent(have->as.func.thrown) || ty_is_dependent(want->as.func.thrown)) return DL_FIT_UNKNOWN;
    return have->as.func.thrown == want->as.func.thrown ? DL_FIT_SAME : DL_FIT_LOOSE;
}

/* `base` is written with a member of a parameter for which its signature knows another type. The arguments of the
 * superclass decide what is left of that: a parameter keeps the member, a type without parameters replaces it. */
static DlFit fit_reducible(const GenSig *base_sig, const GenSig *super_sig, const Ty *super) {
    const uint32_t count = super->as.nominal.arg_count;
    uint32_t params = 0, concrete = 0;
    for (uint32_t i = 0; i < count; i++) {
        const Ty *arg = super->as.nominal.args[i];
        params += arg->kind == TY_PARAM || arg->kind == TY_ASSOC;
        concrete += !ty_is_dependent(arg);
    }
    const bool own = (base_sig ? base_sig->param_count : 0) > (super_sig ? super_sig->param_count : 0);
    if (params == count) return DL_FIT_LOOSE;
    return concrete == count && !own ? DL_FIT_SAME : DL_FIT_UNKNOWN;
}

/* The slot has the type that `base` was declared with, in terms of the superclass as `cls` names it, and without what a
 * `where` of `cls` or of the superclass makes equal: `func a(_: T.E)` does not become `func a(_: String)` in a subclass
 * where T.E == String. An override always has a type with those applied, so any difference asks for a slot of its own. */
static DlFit fit_as_declared(OneCx *cx, const Dcl *cls, const Dcl *base, const Ty *super) {
    const GenSig *cls_sig, *super_sig, *base_sig, *common;
    const Ty *const *types;
    if (!dcl_sig(cx, cls, &cls_sig) || !dcl_sig(cx, ty_decl(super), &super_sig) || !dcl_sig(cx, base, &base_sig)) {
        return DL_FIT_UNKNOWN;
    }
    const Dcl *made_for = !base->ast && !base->image && dcl_rec(base)->facts ? dcl_rec(base)->facts->base_init : NULL;
    if (made_for) {                                                 /* an inherited init: declared like the one above it */
        const Dcl *there = dcl_nominal(cx, base);
        const Ty *above = super_seen(cx, there, dcl_nominal(cx, made_for));
        const DlFit same = above ? fit_as_declared(cx, there, made_for, above) : DL_FIT_UNKNOWN;
        if (same != DL_FIT_SAME) return same == DL_FIT_LOOSE ? fit_reducible(base_sig, super_sig, super) : same;
    } else if (!(base->flags & DCL_F_IMPLICIT)) {
        const TyAnswer plain = dcl_as_written(cx, base);
        if (plain != TY_YES) return plain == TY_NO ? fit_reducible(base_sig, super_sig, super) : DL_FIT_UNKNOWN;
    }
    if (!dl_extend_sig(cx, cls_sig, base_sig, super_sig, super->as.nominal.args, super->as.nominal.arg_count, &common,
                       &types)) {
        return DL_FIT_UNKNOWN;
    }
    if (!common) return DL_FIT_SAME;
    const DlPut with = dl_put_into(cx, base_sig, types, common);
    /* Keep parameter projections as declared, but use the environment to find
     * witnesses of a concrete generic argument with a conditional conformance. */
    DlPut without = with;
    without.loose_depth = 0;
    const Ty *want = dl_put(&with, dcl_type(cx, base)), *declared = dl_put(&without, dcl_type(cx, base));
    if (!want || !declared) return DL_FIT_UNKNOWN;
    return want == declared ? DL_FIT_SAME : DL_FIT_LOOSE;
}

static DlFit fit_for_slot(OneCx *cx, const Dcl *d, const Dcl *base) {
    const Dcl *s = dl_storage_of(d), *b = dl_storage_of(base);
    const Ty *super = super_seen(cx, s->parent, dcl_nominal(cx, b));
    if (!super) return DL_FIT_UNKNOWN;
    DlFit fit = worse(fit_effects(cx, d, base), fit_member(cx, s, b, super));
    if (fit >= DL_FIT_SLOT) fit = worse(fit, fit_as_declared(cx, dcl_nominal(cx, s), b, super));
    return fit;
}

bool dcl_override_fits(OneCx *cx, const Dcl *d, const Dcl *base, bool *out) {
    DlCell *c = dl_cell_of(cx, d, base);
    if (dl_open(cx, c)) {
        const DlFit fit = fit_for_slot(cx, d, base);
        dl_close(cx, c, fit >= DL_FIT_LOOSE, NULL, fit >= DL_FIT_SLOT);
    }
    *out = c->count != 0;
    return c->state == DL_KNOWN;
}

static DlSlot slot_beside(OneCx *cx, const Dcl *d, const Dcl *base) {
    const Dcl *b = dl_storage_of(base);
    if (is_message(cx, b)) return DL_SLOT_MESSAGE;
    const DlSlot of_base = slot_of(cx, base);
    if (of_base == DL_SLOT_UNKNOWN || of_base == DL_SLOT_MESSAGE) return of_base;
    if (of_base == DL_SLOT_NONE) return b->kind == DCL_INIT ? DL_SLOT_OWN : DL_SLOT_NONE;
    if (reaches_further(d, base) || is_replacing_init(b)) return DL_SLOT_OWN;
    bool fits;
    if (!dcl_override_fits(cx, d, base, &fits)) return DL_SLOT_UNKNOWN;
    return fits ? DL_SLOT_OF_BASE : DL_SLOT_OWN;
}

static DlSlot work_out_slot(OneCx *cx, const Dcl *d) {
    const Dcl *s = dl_storage_of(d), *base, *storage_base;
    if (has_no_slot(cx, s)) return DL_SLOT_NONE;
    if (!dcl_overridden(cx, d, &base)) return DL_SLOT_UNKNOWN;
    if (is_marked_final(s) || is_replacing_init(s)) {               /* fills the slots of others, never gets one */
        const DlSlot of_base = !base ? DL_SLOT_NONE : is_message(cx, dl_storage_of(base)) ? DL_SLOT_MESSAGE : slot_of(cx, base);
        return of_base == DL_SLOT_OWN ? DL_SLOT_OF_BASE : of_base;
    }
    if (base) return slot_beside(cx, d, base);
    if (d != s) {                                                   /* maybe a setter added to a property of Objective-C */
        if (!dcl_overridden(cx, s, &storage_base)) return DL_SLOT_UNKNOWN;
        if (storage_base && is_message(cx, storage_base)) return DL_SLOT_MESSAGE;
        const Dcl *getter = storage_base ? dcl_accessor(cx, storage_base, DCL_GET) : NULL;
        const DlSlot of_getter = getter ? slot_of(cx, getter) : DL_SLOT_NONE;
        if (of_getter == DL_SLOT_UNKNOWN || of_getter == DL_SLOT_MESSAGE) return of_getter;
    }
    return DL_SLOT_OWN;
}

static DlSlot slot_of(OneCx *cx, const Dcl *d) {
    static const char marks[DL_SLOT_OWN + 1];                       /* the answer is an address */
    DlCell *c = dl_cell(cx, d, DL_SLOT);
    if (dl_open(cx, c)) {
        const DlSlot s = work_out_slot(cx, d);
        dl_close(cx, c, s != DL_SLOT_UNKNOWN, &marks[s], 1);
    }
    return c->state == DL_KNOWN ? (DlSlot)((const char *)c->items - marks) : DL_SLOT_UNKNOWN;
}

/* ---- The order of the members ---- */

typedef struct Added { const Dcl *d; const DclParam *params; uint32_t param_count, at; } Added;

static int compare_added(const void *pa, const void *pb) {
    const Added *a = pa, *b = pb;
    int c = dl_sv_compare(a->d->name, b->d->name);
    for (uint32_t i = 0; !c && i < a->param_count && i < b->param_count; i++) {
        c = dl_sv_compare(a->params[i].label, b->params[i].label);
    }
    if (!c) c = (a->param_count > b->param_count) - (a->param_count < b->param_count);
    return c ? c : (a->at > b->at) - (a->at < b->at);
}

/* `$x` behind the wrapped `x` has its place in the source, though nobody wrote it. */
static bool belongs_to(const Dcl *d, const Dcl *written) {
    if (d->kind != DCL_VAR || !written || written->kind != DCL_VAR || d->name.len != written->name.len + 1u) return false;
    const StrView rest = {d->name.ptr + 1, d->name.len - 1u};
    return (d->name.ptr[0] == '$' || d->name.ptr[0] == '_') && sv_eq(rest, written->name);
}

/* Written members first. Then what the compiler adds, by name and labels; last the inits of the superclass, in its order. */
static bool order_members(OneCx *cx, const Dcl *cls, DlVec *out) {
    DclList members;
    DlVec inherited = {0};
    ONE_VEC(Added) added = {0};
    const Dcl *written = NULL;
    if (!dcl_members(cx, cls, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (!(d->flags & DCL_F_IMPLICIT)) written = d;
        if (!(d->flags & DCL_F_IMPLICIT) || belongs_to(d, written)) {
            *ONE_PUSH(dl_arena(cx), out) = d;
        } else if (d->kind == DCL_INIT && (d->flags & DCL_F_OVERRIDE)) {
            *ONE_PUSH(cx->arena, &inherited) = d;
        } else if (d->kind == DCL_FUNC || d->kind == DCL_INIT || dl_is_storage(d)) {
            Added a = {.d = d, .at = i};
            if (d->kind != DCL_VAR && !dcl_params(cx, d, &a.params, &a.param_count)) return false;
            *ONE_PUSH(cx->arena, &added) = a;
        }
    }
    if (added.count > 1) qsort(added.items, added.count, sizeof *added.items, compare_added);
    for (uint32_t i = 0; i < added.count; i++) *ONE_PUSH(dl_arena(cx), out) = added.items[i].d;
    for (uint32_t i = 0; i < inherited.count; i++) *ONE_PUSH(dl_arena(cx), out) = inherited.items[i];
    return true;
}

/* ---- The table ---- */

typedef ONE_VEC(DclSlot) SlotVec;

static void add_slot(OneCx *cx, SlotVec *v, const Dcl *func, const Dcl *base) {
    *ONE_PUSH(dl_arena(cx), v) = (DclSlot){.func = func, .base = base, .owner = dcl_nominal(cx, base),
                                           .allocating = func->kind == DCL_INIT, .new_slot = func == base};
}

static bool add_func(OneCx *cx, const Dcl *d, SlotVec *own, SlotVec *overrides) {
    const DlSlot s = slot_of(cx, d);
    if (s == DL_SLOT_UNKNOWN) return false;
    if (s == DL_SLOT_NONE || s == DL_SLOT_MESSAGE) return true;
    if (s == DL_SLOT_OWN) add_slot(cx, own, d, d);
    for (const Dcl *b = d;;) {
        if (!dcl_overridden(cx, b, &b)) return false;
        if (!b) return true;
        const DlSlot of_base = slot_of(cx, b);
        if (of_base == DL_SLOT_UNKNOWN) return false;
        if (of_base == DL_SLOT_OWN) add_slot(cx, overrides, d, b);
    }
}

/* The reason that `d` is not known is that of the class too. */
static bool pass_on(OneCx *cx, const Dcl *cls, const Dcl *d) {
    const char *why = dcl_why(cx, d);
    return dcl_unknown(cx, cls, "%.*s: %s", (int)d->name.len, d->name.ptr, why && *why ? why : "its slot is not known");
}

/* Set once `cls` has a member that fills the slot of `init`. */
static DlCell *filled(OneCx *cx, const Dcl *cls, const Dcl *init) {
    return dl_cell_of(cx, init, cls);
}

/* A class that writes its own inits still answers for the designated ones of its superclass: those it does not override
 * trap. They come with the members; here goes away what a written init overrides after all. */
static bool settle_inits(OneCx *cx, const Dcl *cls, DlVec *members) {
    uint32_t kept = 0;
    for (int traps = 0; traps < 2; traps++) {
        for (uint32_t i = 0; i < members->count; i++) {
            const Dcl *d = members->items[i], *base;
            if (d->kind != DCL_INIT || dcl_init_traps(d) != (traps != 0)) continue;
            if (!dcl_overridden(cx, d, &base)) return pass_on(cx, cls, d);
            if (traps && (!base || filled(cx, cls, base)->state == DL_KNOWN)) members->items[i] = NULL;
            else if (base) filled(cx, cls, base)->state = DL_KNOWN;
        }
    }
    for (uint32_t i = 0; i < members->count; i++) {
        if (members->items[i]) members->items[kept++] = members->items[i];
    }
    members->count = kept;
    return true;
}

/* No init of the superclass may be left without an answer. Where only a derived init makes the class, their slots keep
 * what the superclass has in them. */
static bool has_all_inits(OneCx *cx, const Dcl *cls) {
    const Ty *super;
    DclList inits;
    if (dcl_body_of(cx, cls)->leaves_base_inits) return true;
    if (!dcl_superclass(cx, cls, &super)) return dcl_unknown(cx, cls, "its superclass is not known");
    if (!super || dcl_foreign(cx, ty_decl(super))) return true;     /* the runtime finds those of Objective-C */
    if (!dcl_lookup(cx, ty_decl(super), sv_from_cstr("init"), &inits)) return false;
    for (uint32_t i = 0; i < inits.count; i++) {
        const Dcl *d = inits.items[i];
        if ((d->flags & DCL_F_CONVENIENCE) || dcl_init_ends_here(cx, d) || d->parent->kind == DCL_EXTENSION) continue;
        if (!dl_can_see(cx, d, cls)) continue;
        if (filled(cx, cls, d)->state != DL_KNOWN) {
            return dcl_unknown(cx, cls, "it does not say what becomes of an init of its superclass");
        }
    }
    return true;
}

static bool collect_slots(OneCx *cx, const Dcl *cls, SlotVec *out) {
    DlVec members = {0};
    SlotVec overrides = {0};
    if (!dl_is_class(cls) || dcl_foreign(cx, cls)) return dcl_unknown(cx, cls, "it has no table that Swift lays out");
    if (cls->image && (cls->flags & (DCL_F_RESILIENT | DCL_F_FROZEN))) {
        return dcl_unknown(cx, cls, "an interface does not show the slots of its private members");
    }
    if (!dl_is_rooted(cx, cls)) return dcl_unknown(cx, cls, "a superclass is not known");
    if (!order_members(cx, cls, &members)) return dcl_unknown(cx, cls, "its members are not known");
    if (!settle_inits(cx, cls, &members) || !has_all_inits(cx, cls)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i], *entries[DCL_ACC_COUNT] = {d};
        uint32_t count = 1;
        if (has_no_slot(cx, d)) continue;
        if (dl_is_storage(d) && !dl_entry_accessors(cx, d, entries, &count)) return pass_on(cx, cls, d);
        for (uint32_t k = 0; k < count; k++) {
            if (!add_func(cx, entries[k], out, &overrides)) return pass_on(cx, cls, entries[k]);
        }
    }
    for (uint32_t i = 0; i < overrides.count; i++) *ONE_PUSH(dl_arena(cx), out) = overrides.items[i];
    return true;
}

bool dcl_vtable(OneCx *cx, const Dcl *cls, const DclSlot **out, uint32_t *count) {
    DlCell *c = dl_cell(cx, cls, DL_VTABLE);
    if (dl_open(cx, c)) {
        SlotVec slots = {0};
        const bool known = collect_slots(cx, cls, &slots);
        dl_close(cx, c, known, slots.items, slots.count);
    }
    *out = c->items;
    *count = c->count;
    return c->state == DL_KNOWN;
}
