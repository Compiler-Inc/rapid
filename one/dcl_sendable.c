/* dcl_sendable.c: see dcl_sendable.h. Measured with the stock compiler, -typecheck and -emit-sil. */
#include "dcl_sendable.h"

#include "ir_pass.h"

#include "dcl_in.h"
#include "ir.h"

typedef struct Ask {
    OneCx *cx;
    const GenSig *sig;
    const Dcl *sendable;
    bool as_element;               /* asked for a condition of a stated conformance: Element of an Array */
} Ask;

static const DclSendable yes = {.answer = TY_YES};
static DclSendable no(const Ty *part) { return (DclSendable){TY_NO, part}; }
static DclSendable cannot_tell(const Ty *t) { return (DclSendable){TY_CANNOT_TELL, t}; }

static DclSendable ask(const Ask *a, const Ty *t);

bool dcl_is_unsafe(const Dcl *d) {
    return d->ast && (dcl_mods(d) & MOD_NONISOLATED) && (dcl_mods(d) & MOD_UNSAFE);
}

/* ---- Parts ---- */

static DclSendable all_of(const Ask *a, const Ty *const *types, uint32_t count) {
    DclSendable open = yes;
    for (uint32_t i = 0; i < count; i++) {
        const DclSendable s = ask(a, types[i]);
        if (s.answer == TY_NO) return s;
        if (s.answer == TY_CANNOT_TELL) open = s;
    }
    return open;
}

/* What is written `nonisolated` has to be Sendable by itself, or nobody checks it (race_attrs.c). An actor guards nothing in a
 * type that anybody may copy (measured). */
static bool counts(const Dcl *field) { return !(field->ast && (dcl_mods(field) & MOD_NONISOLATED)); }

/* ---- What is known already ----
 *
 * The parts of a type are looked at once, and the first answer stays. What it is for types that contain each other depends on
 * where the stock compiler starts (measured), so settle() starts there too: with the declarations of the file in their order,
 * what is inside a type before the type. A type that is being looked at itself counts as Sendable where it is the element of
 * something, `[Node]` in Node, but not where it is stored directly, `case node(Tree)`. A type with arguments that is being
 * asked for already, `[Node]` for a property of a type further out, does not. */

typedef struct Found {
    DclSendable answer;
    bool open;                     /* its parts are being looked at */
} Found;

typedef struct SendableMemo {
    IrMap ids;                     /* Dcl -> `found` */
    ONE_VEC(Found) found;
    ONE_VEC(const Ty *) asked;     /* types with arguments that are being asked for, the innermost one last */
    bool settled;
} SendableMemo;

static SendableMemo *memo(OneCx *cx) {
    if (!cx->sendable) {
        cx->sendable = ONE_NEW(cx->arena, SendableMemo);
        cx->sendable->ids.arena = cx->arena;
    }
    return cx->sendable;
}

static DclSendable look_at_parts(const Ask *a, const Ty *t, const Dcl *d) {
    DclList parts;
    const bool known = d->kind == DCL_ENUM ? dcl_cases(a->cx, d, &parts) : dcl_fields(a->cx, d, &parts);
    if (!known) return cannot_tell(t);
    DclSendable open = yes;
    for (uint32_t i = 0; i < parts.count; i++) {
        const Dcl *part = parts.items[i];
        if (d->kind != DCL_ENUM && !counts(part)) continue;
        const Ty *type = ty_of_member(a->cx, t, part, a->sig);
        if (d->kind == DCL_ENUM && !type) continue;                      /* a case without a payload */
        const DclSendable s = ask(a, type);
        if (s.answer == TY_NO) return s;
        if (s.answer == TY_CANNOT_TELL) open = s;
    }
    return open;
}

/* The declaration is Sendable or not, whatever its arguments: nobody finds out a condition that is not written. */
static DclSendable by_parts(const Ask *outside, const Ty *t) {
    const Dcl *d = ty_decl(t);
    SendableMemo *m = memo(outside->cx);
    uint32_t id = id_map_get(&m->ids, d);
    if (id != ID_MAP_NONE) return !m->found.items[id].open ? m->found.items[id].answer : outside->as_element ? yes : no(t);
    const GenSig *own = NULL;
    if (!dcl_sig(outside->cx, d, &own)) return cannot_tell(t);
    const Ask inside = {.cx = outside->cx, .sig = own, .sendable = outside->sendable};
    id = m->found.count;
    id_map_put(&m->ids, d, id);
    *ONE_PUSH(outside->cx->arena, &m->found) = (Found){.open = true};
    const DclSendable s = look_at_parts(&inside, own && own->param_count ? dcl_self_type(outside->cx, d) : t, d);
    m->found.items[id] = (Found){.answer = s};
    return s;
}

/* ---- Nominal types ---- */

static bool is_sendable_metatype_proto(const Dcl *p, const Dcl *sendable) {
    return p && (p->flags & DCL_F_MARKER) && sv_eq_cstr(p->name, "SendableMetatype") &&
           dcl_module_of(p) == dcl_module_of(sendable);
}

/* Fallback substitution when ty_nominal_substs fails (e.g. own signature requires Sendable satisfied implicitly). */
static const Ty *subst_nominal_arg(OneCx *cx, const Ty *pattern, const GenSig *own, const Ty *t, const GenSig *in) {
    if (!pattern || !ty_known(pattern)) return ty_unknown(cx);
    if (pattern->kind == TY_PARAM) {
        const uint32_t flat = dcl_sig_param(own, pattern->as.param.depth, pattern->as.param.index);
        return flat < t->as.nominal.arg_count ? t->as.nominal.args[flat] : ty_unknown(cx);
    }
    if (!(pattern->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return pattern;
    if (pattern->flags & TY_HAS_ASSOC) return ty_unknown(cx);
    switch (pattern->kind) {
    case TY_NOMINAL: {
        const uint32_t n = pattern->as.nominal.arg_count;
        const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, n + 1);
        for (uint32_t i = 0; i < n; i++) {
            args[i] = subst_nominal_arg(cx, pattern->as.nominal.args[i], own, t, in);
            if (!ty_known(args[i])) return ty_unknown(cx);
        }
        return ty_nominal(cx, pattern->as.nominal.decl, args, n);
    }
    case TY_TUPLE: {
        const uint32_t n = pattern->as.tuple.count;
        TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, n + 1);
        for (uint32_t i = 0; i < n; i++) {
            elems[i] = pattern->as.tuple.elems[i];
            elems[i].type = subst_nominal_arg(cx, elems[i].type, own, t, in);
            if (!ty_known(elems[i].type)) return ty_unknown(cx);
        }
        return ty_tuple(cx, elems, n);
    }
    case TY_PACK: {
        const uint32_t n = pattern->as.pack.count;
        const Ty **elems = ONE_NEW_N(cx->scratch, const Ty *, n + 1);
        for (uint32_t i = 0; i < n; i++) {
            elems[i] = subst_nominal_arg(cx, pattern->as.pack.elems[i], own, t, in);
            if (!ty_known(elems[i])) return ty_unknown(cx);
        }
        return ty_pack(cx, elems, n);
    }
    case TY_PACK_EXPANSION: {
        const Ty *inner = subst_nominal_arg(cx, pattern->as.inner, own, t, in);
        return ty_known(inner) ? ty_pack_expansion(cx, inner) : ty_unknown(cx);
    }
    case TY_METATYPE: {
        const Ty *inner = subst_nominal_arg(cx, pattern->as.inner, own, t, in);
        return ty_known(inner) ? ty_metatype(cx, inner) : ty_unknown(cx);
    }
    default: return ty_unknown(cx);
    }
}

static const Ty *subst_req_type(OneCx *cx, const Ty *pattern, const GenSig *own, const Ty *t, const Substs *subs,
                                const GenSig *in) {
    if (subs) return ty_subst(cx, pattern, subs, in);
    return subst_nominal_arg(cx, pattern, own, t, in);
}

static bool is_subclass_of(OneCx *cx, const Ty *sub, const Ty *super, const GenSig *sig) {
    const Ty *want = ty_reduce(cx, super, sig);
    for (const Ty *cur = ty_reduce(cx, sub, sig); cur && ty_known(cur); cur = ty_superclass(cx, cur, sig))
        if (ty_reduce(cx, cur, sig) == want) return true;
    return false;
}

/* SE-0470: concrete nominal/function/metatype/Any/AnyObject types and class-bound or Sendable types satisfy SendableMetatype. */
static DclSendable ask_sendable_metatype(const Ask *a, const Ty *t, const Dcl *proto) {
    if (!t || !ty_known(t)) return cannot_tell(t);
    switch (t->kind) {
    case TY_NOMINAL: case TY_BUILTIN: case TY_METATYPE: case TY_EXIST_META: case TY_INTEGER:
    case TY_FUNC: case TY_LFUNC: case TY_SELF: case TY_BLOCK_STORAGE: case TY_ERROR_BOX:
        return yes;
    case TY_REF: return ask_sendable_metatype(a, t->as.ref.type, proto);
    case TY_PACK_EXPANSION: return ask_sendable_metatype(a, t->as.inner, proto);
    case TY_TUPLE: case TY_PACK: return ask(a, t);
    case TY_EXIST: {
        if (!t->as.exist.proto_count) return yes; /* Any, AnyObject, or superclass-only */
        bool had_unknown = false;
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
            const Dcl *p = t->as.exist.protos[i];
            if (p == proto || p == a->sendable) return yes;
        }
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
            DclList family;
            bool class_bound = false;
            if (!dcl_proto_family(a->cx, t->as.exist.protos[i], &family, &class_bound)) {
                had_unknown = true;
                continue;
            }
            for (uint32_t k = 0; k < family.count; k++)
                if (family.items[k] == proto || family.items[k] == a->sendable) return yes;
        }
        if (t->as.exist.superclass) {
            const DclSendable s = ask_sendable_metatype(a, t->as.exist.superclass, proto);
            if (s.answer == TY_YES) return yes;
            if (s.answer == TY_CANNOT_TELL) had_unknown = true;
        }
        return had_unknown ? cannot_tell(t) : no(t);
    }
    case TY_OPENED: {
        const DclSendable s = ask_sendable_metatype(a, t->as.opened.exist, proto);
        if (s.answer == TY_YES) return yes;
        const TyAnswer c = ty_conforms(a->cx, t, proto, a->sig, NULL);
        if (c == TY_YES) return yes;
        return s.answer == TY_CANNOT_TELL || c == TY_CANNOT_TELL ? cannot_tell(t) : no(t);
    }
    case TY_PARAM: case TY_ASSOC: case TY_OPAQUE: case TY_PACK_ELEMENT: {
        const TyAnswer c = ty_conforms(a->cx, t, proto, a->sig, NULL);
        if (c == TY_YES) return yes;
        const DclSendable s = ask(a, t);
        if (s.answer == TY_YES) return yes;
        const Ty *super = ty_superclass(a->cx, t, a->sig);
        if (super && ty_known(super)) return yes;
        return c == TY_CANNOT_TELL || s.answer == TY_CANNOT_TELL ? cannot_tell(t) : no(t);
    }
    case TY_UNKNOWN: case TY_KIND_COUNT: break;
    }
    return cannot_tell(t);
}

/* The conditions of `extension Box: Sendable where T: Sendable`; a condition on another protocol is asked as usual. */
static DclSendable conditions(const Ask *a, const Ty *t, const DclConf *conf) {
    if (!conf->conditional || !conf->sig) return yes;
    Ask element = *a;
    element.as_element = true;
    const Dcl *d = ty_decl(t);
    const GenSig *own = NULL;
    if (!dcl_sig(a->cx, d, &own) || !own || own->param_count != conf->sig->param_count) return cannot_tell(t);
    if (t->as.nominal.arg_count != own->param_count) return cannot_tell(t);
    const Substs *subs = ty_nominal_substs(a->cx, t, a->sig);
    DclSendable open = yes;
    for (uint32_t i = 0; i < conf->sig->req_count; i++) {
        const GenReq *r = &conf->sig->reqs[i];
        bool is_own = false;
        for (uint32_t k = 0; k < own->req_count; k++) {
            const GenReq *o = &own->reqs[k];
            is_own |= o->kind == r->kind && o->subject == r->subject && o->proto == r->proto && o->type == r->type;
        }
        if (is_own) continue;
        if (r->kind == GEN_INVERSE || r->kind == GEN_SAME_SHAPE) continue;
        const Ty *subject = subst_req_type(a->cx, r->subject, own, t, subs, a->sig);
        if (!ty_known(subject)) { open = cannot_tell(t); continue; }
        if (r->kind == GEN_CONFORMS && r->proto == a->sendable) {
            const DclSendable s = ask(&element, subject);
            if (s.answer == TY_NO) return s;
            if (s.answer == TY_CANNOT_TELL) open = s;
        } else if (r->kind == GEN_CONFORMS && is_sendable_metatype_proto(r->proto, a->sendable)) {
            const DclSendable s = ask_sendable_metatype(&element, subject, r->proto);
            if (s.answer == TY_NO) return s;
            if (s.answer == TY_CANNOT_TELL) open = s;
        } else if (r->kind == GEN_CONFORMS) {
            const TyAnswer met = ty_conforms(a->cx, subject, r->proto, a->sig, NULL);
            if (met == TY_NO) return no(t);
            if (met != TY_YES) open = cannot_tell(t);
        } else if (r->kind == GEN_SAME_TYPE) {
            const Ty *other = subst_req_type(a->cx, r->type, own, t, subs, a->sig);
            if (!ty_known(other)) { open = cannot_tell(t); continue; }
            if (ty_reduce(a->cx, other, a->sig) != ty_reduce(a->cx, subject, a->sig)) return no(t);
        } else if (r->kind == GEN_SUPERCLASS) {
            const Ty *other = subst_req_type(a->cx, r->type, own, t, subs, a->sig);
            if (!ty_known(other)) { open = cannot_tell(t); continue; }
            if (!is_subclass_of(a->cx, subject, other, a->sig)) return no(t);
        } else if (r->kind == GEN_ANY_OBJECT) {
            if (!ty_is_class(a->cx, subject, a->sig)) return no(t);
        } else {
            open = cannot_tell(t);
        }
    }
    return open;
}

/* Only the module that declares a type looks at its parts; others see what it states, except for a type of their own
 * package or an internal type of a testable module built here (non-@usableFromInline). A type from a header has no way to
 * state it and is looked at too. */
static bool is_inferred(OneCx *cx, const Dcl *d) {
    if (d->kind != DCL_STRUCT && d->kind != DCL_ENUM) return false;
    if (dcl_foreign(cx, d)) return true;
    if (dcl_module_of(d) != dcl_this_module(cx))             /* an interface states it for every type that has it */
        return dcl_rec(d)->mod->built_here &&
               (d->access == DCL_PACKAGE ||
                (d->access == DCL_INTERNAL && dcl_rec(d)->mod->testable &&
                 !dcl_has_attr(dcl_attrs(d), "@usableFromInline")) ||
                (d->flags & DCL_F_FROZEN));
    return !d->image && ((d->access < DCL_PUBLIC && !dcl_has_attr(dcl_attrs(d), "@usableFromInline")) || (d->flags & DCL_F_FROZEN));
}

static DclSendable nominal(const Ask *a, const Ty *t) {
    const Dcl *d = ty_decl(t);
    if (!d) return cannot_tell(t);
    if (d->kind == DCL_ACTOR) return yes;
    const DclConf *conf = NULL;
    if (!dcl_find_conformance(a->cx, d, a->sendable, &conf)) return cannot_tell(t);
    if (conf) return conf->unavailable ? no(t) : conditions(a, t, conf);
    const DclIso iso = dcl_isolation(a->cx, d);
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) return yes;
    if (iso.kind == DCL_ISO_UNKNOWN) {
        if (d->kind == DCL_CLASS) {
            const Ty *up = ty_superclass(a->cx, t, a->sig);
            if (up && ty_known(up) && ask(a, up).answer == TY_YES) return yes;
        } else if (is_inferred(a->cx, d) && by_parts(a, t).answer == TY_YES) {
            return yes;
        }
        return cannot_tell(t);
    }
    if (d->kind == DCL_CLASS) {
        const Ty *up = ty_superclass(a->cx, t, a->sig);
        if (!up) return no(t);
        const DclSendable s = ask(a, up);
        return s.answer == TY_NO ? no(t) : s;
    }
    return is_inferred(a->cx, d) ? by_parts(a, t) : no(t);
}

/* ---- Everything else ---- */

/* That a protocol belongs to a global actor promises nothing about the values (measured). */
static DclSendable existential(const Ask *a, const Ty *t) {
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (t->as.exist.protos[i] == a->sendable) return yes;
    }
    bool had_unknown = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        DclList family;
        bool class_bound = false;
        if (!dcl_proto_family(a->cx, p, &family, &class_bound)) {
            had_unknown = true;
            continue;
        }
        for (uint32_t k = 0; k < family.count; k++) if (family.items[k] == a->sendable) return yes;
    }
    if (t->as.exist.superclass) {
        const DclSendable s = ask(a, t->as.exist.superclass);
        if (s.answer == TY_YES) return yes;
        if (s.answer == TY_CANNOT_TELL) had_unknown = true;
    }
    return had_unknown ? cannot_tell(t) : no(t);
}

/* A type that stands for another one: what is promised about it decides. */
static DclSendable promised(const Ask *a, const Ty *t) {
    const TyAnswer s = ty_conforms(a->cx, t, a->sendable, a->sig, NULL);
    if (s == TY_YES) return yes;
    if (s == TY_NO) {
        const Ty *super = ty_superclass(a->cx, t, a->sig);
        if (super && ty_known(super)) {
            const DclSendable up = ask(a, super);
            return up.answer == TY_NO ? no(t) : up;
        }
        return no(t);
    }
    return cannot_tell(t);
}

static DclSendable with_arguments(const Ask *a, const Ty *t) {
    SendableMemo *m = memo(a->cx);
    for (uint32_t i = 0; i < m->asked.count; i++) if (m->asked.items[i] == t) return no(t);
    *ONE_PUSH(a->cx->arena, &m->asked) = t;
    const DclSendable s = nominal(a, t);
    m->asked.count--;
    return s;
}

static DclSendable ask(const Ask *a, const Ty *t) {
    if (!t || !ty_known(t)) return cannot_tell(t);
    switch (t->kind) {
    case TY_NOMINAL: return t->as.nominal.arg_count ? with_arguments(a, t) : nominal(a, t);

    case TY_TUPLE: {
        DclSendable open = yes;
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            const DclSendable s = ask(a, t->as.tuple.elems[i].type);
            if (s.answer == TY_NO) return s;
            if (s.answer == TY_CANNOT_TELL) open = s;
        }
        return open;
    }
    case TY_PACK: return all_of(a, t->as.pack.elems, t->as.pack.count);
    case TY_FUNC:
        return t->as.func.sendable || t->as.func.iso == TY_ISO_GLOBAL_ACTOR || t->as.func.rep == TY_REP_THIN ||
               t->as.func.rep == TY_REP_C ? yes : no(t);
    case TY_LFUNC: {
        const IrSig *s = t->as.lfunc;
        return s->sendable || (s->rep != IR_REP_THICK && s->rep != IR_REP_BLOCK) ? yes : no(t);
    }
    case TY_BUILTIN: case TY_METATYPE: case TY_EXIST_META: case TY_INTEGER: return yes;
    case TY_EXIST: return existential(a, t);
    case TY_PACK_EXPANSION: case TY_SELF: case TY_BLOCK_STORAGE: case TY_ERROR_BOX: {
        const DclSendable s = ask(a, t->as.inner);
        return s.answer == TY_NO && t->kind == TY_SELF ? no(t) : s;
    }
    case TY_REF: return ask(a, t->as.ref.type);
    case TY_OPENED: {
        const DclSendable s = ask(a, t->as.opened.exist);
        return s.answer == TY_NO ? promised(a, t) : s;
    }
    case TY_PARAM: case TY_ASSOC: case TY_OPAQUE: case TY_PACK_ELEMENT: return promised(a, t);
    case TY_UNKNOWN: case TY_KIND_COUNT: break;
    }
    return cannot_tell(t);
}

/* ---- In the order of the stock compiler ---- */

static void settle_all(const Ask *a, const DclList *all);

static void settle_type(const Ask *a, const Dcl *d) {
    DclList members;
    const DclConf *conf = NULL;
    if (dcl_members(a->cx, d, &members)) settle_all(a, &members);
    if (d->kind != DCL_STRUCT && d->kind != DCL_ENUM && d->kind != DCL_CLASS) return;
    const Ty *self = dcl_self_type(a->cx, d);
    if (!ty_known(self) || !dcl_find_conformance(a->cx, d, a->sendable, &conf)) return;
    if (!conf) {
        if (d->kind != DCL_CLASS) (void)nominal(a, self);
    } else if (!conf->unchecked && !conf->unavailable && dcl_isolation(a->cx, d).kind != DCL_ISO_GLOBAL_ACTOR) {
        const Ask inside = {.cx = a->cx, .sig = conf->sig, .sendable = a->sendable};
        (void)look_at_parts(&inside, self, d);                           /* race_decl.c looks whether it is true */
    }
}

static void settle_all(const Ask *a, const DclList *all) {
    for (uint32_t i = 0; i < all->count; i++) {
        const Dcl *d = all->items[i];
        DclList members;
        if (dcl_is_type(d) && d->kind != DCL_PROTOCOL) settle_type(a, d);
        else if (d->kind == DCL_EXTENSION && dcl_members(a->cx, d, &members)) settle_all(a, &members);
        else if (d->kind == DCL_VAR && (d->flags & DCL_F_LET) && ((d->flags & DCL_F_STATIC) || d->parent->kind == DCL_MODULE) &&
                 !dcl_is_unsafe(d) && dcl_isolation(a->cx, d).kind == DCL_ISO_NONE) {
            const GenSig *sig = NULL;
            (void)dcl_sig(a->cx, d, &sig);
            const Ask here = {.cx = a->cx, .sig = sig, .sendable = a->sendable};
            (void)ask(&here, dcl_type(a->cx, d));
        }
    }
}

DclSendable dcl_sendable(OneCx *cx, const Ty *t, const GenSig *sig) {
    const Ask a = {.cx = cx, .sig = sig, .sendable = dcl_known(cx, DCL_K_SENDABLE)};
    if (!a.sendable) return cannot_tell(t);
    SendableMemo *m = memo(cx);
    if (!m->settled) {
        const Ask top = {.cx = cx, .sendable = a.sendable};
        DclList all;
        m->settled = true;
        if (cx->file != ONE_NO_FILE && dcl_top_level(cx, cx->file, &all)) settle_all(&top, &all);
    }
    return ask(&a, t);
}

TyAnswer dcl_is_excused(OneCx *cx, const Ty *t) {
    const DclFile *file = dcl_file_of(cx, cx->file);
    const Dcl *d = t ? ty_decl(t) : NULL;
    if (!file || !d) return TY_NO;
    const Dcl *module = dcl_module_of(d);
    bool any = false;
    for (uint32_t i = 0; i < file->imports.count; i++) {
        const DclImport *import = &file->imports.items[i];
        any |= import->preconcurrency;
        if (import->mod && import->mod == dcl_rec(module)->mod) return import->preconcurrency ? TY_YES : TY_NO;
    }
    /* The module comes through another one. */
    return any && module != dcl_this_module(cx) ? TY_CANNOT_TELL : TY_NO;
}

bool dcl_predates_concurrency(OneCx *cx, const Dcl *d) {
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    return d && (dcl_foreign(cx, d) || dcl_has_attr(dcl_attrs(d), "@preconcurrency"));
}
