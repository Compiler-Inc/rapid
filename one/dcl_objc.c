/*
 * dcl_objc.c: which members Objective-C sees without `@objc`: those that override or satisfy one that it sees, and with
 * @objcMembers all that it can express. Flags have no "not known", so a member that cannot be told leaves the members of
 * its type open. The rules are measured, see tests/one/P03/test_facts.c.
 */
#include "dcl_in.h"
#include "dcl_lists.h"
#include "sdk_image.h"

typedef enum Shown { SHOWN_NO = 0, SHOWN_YES, SHOWN_UNKNOWN } Shown;

static Shown both(Shown a, Shown b) {
    return a == SHOWN_NO || b == SHOWN_NO ? SHOWN_NO : a == SHOWN_YES ? b : a;
}

/* ---- Types ---- */

static Shown shows(OneCx *cx, const Ty *t);

static bool is_any_of(OneCx *cx, const Dcl *d, const DclKnown *list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (dcl_is_known(cx, d, list[i])) return true;
    }
    return false;
}

static bool is_number(OneCx *cx, const Dcl *d) {
    static const DclKnown numbers[] = {DCL_K_INT, DCL_K_UINT, DCL_K_INT8, DCL_K_UINT8, DCL_K_INT16, DCL_K_UINT16, DCL_K_INT32,
                                       DCL_K_UINT32, DCL_K_INT64, DCL_K_UINT64, DCL_K_FLOAT, DCL_K_DOUBLE, DCL_K_CGFLOAT};
    return is_any_of(cx, d, numbers, sizeof numbers / sizeof *numbers);
}

/* `String`, `Date`: values that have a class of Objective-C to stand for them. */
static Shown is_bridged(OneCx *cx, const Dcl *d) {
    const Dcl *bridgeable = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
    const DclConf *conf;
    if (dcl_is_known(cx, d, DCL_K_STRING)) return SHOWN_YES;
    if (!bridgeable || !dcl_find_conformance(cx, d, bridgeable, &conf)) return SHOWN_UNKNOWN;
    return conf ? SHOWN_YES : SHOWN_NO;
}

/* A class whose instances Objective-C knows: `class K {}` and generic Swift classes are none. */
static Shown class_shows(OneCx *cx, const Dcl *cls) {
    for (uint32_t depth = 0; cls && depth < 128; depth++) {
        const SdkForeign *c = dcl_foreign(cx, cls);
        if (c) return c->kind == SDK_FOREIGN_OBJC_CLASS || c->kind == SDK_FOREIGN_CF_CLASS ? SHOWN_YES : SHOWN_NO;
        const GenSig *sig = NULL;
        if (!dcl_sig(cx, cls, &sig)) return SHOWN_UNKNOWN;
        if (sig) return SHOWN_NO;
        if (cls->flags & DCL_F_OBJC) return SHOWN_YES;
        const Ty *superclass = NULL;
        if (!dcl_superclass(cx, cls, &superclass)) return SHOWN_UNKNOWN;
        cls = superclass ? ty_decl(superclass) : NULL;
    }
    return SHOWN_NO;
}

static Shown protocols_show(const Ty *t) {
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (!(p->flags & (DCL_F_OBJC | DCL_F_MARKER))) return SHOWN_NO;
    }
    return SHOWN_YES;
}

static Shown exist_shows(OneCx *cx, const Ty *t) {
    const Dcl *error = dcl_known(cx, DCL_K_ERROR);
    if (t->as.exist.req_count) return SHOWN_NO;
    if (t->as.exist.proto_count == 1 && t->as.exist.protos[0] == error && !t->as.exist.superclass) return SHOWN_YES;
    const Shown protocols = protocols_show(t);
    return t->as.exist.superclass ? both(protocols, shows(cx, t->as.exist.superclass)) : protocols;
}

/* As an object: in a collection, or behind `?`. `number`: what a number answers there. */
static Shown shows_as_object(OneCx *cx, const Ty *t, Shown number) {
    const Dcl *d = ty_decl(t);
    if (t->kind == TY_EXIST || t->kind == TY_EXIST_META || t->kind == TY_METATYPE || t->kind == TY_SELF) return shows(cx, t);
    if (t->kind != TY_NOMINAL) return SHOWN_NO;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return shows(cx, t);
    if (is_number(cx, d) || dcl_is_known(cx, d, DCL_K_BOOL)) return number;
    if (dcl_is_known(cx, d, DCL_K_OPTIONAL)) return SHOWN_NO;
    static const DclKnown collections[] = {DCL_K_ARRAY, DCL_K_DICTIONARY, DCL_K_SET};
    if (is_any_of(cx, d, collections, sizeof collections / sizeof *collections)) return shows(cx, t);
    const SdkForeign *c = dcl_foreign(cx, d);
    if (c) {
        if (c->kind == SDK_FOREIGN_CF_CLASS) return SHOWN_YES;
        /* Optional C structs/enums are not representable unless imported as a bridged swift_newtype. */
        if (number == SHOWN_NO && c->kind != SDK_FOREIGN_NEWTYPE) return SHOWN_NO;
    }
    return is_bridged(cx, d);
}

static bool is_trivial_foreign(const SdkForeign *c) {
    return c->kind == SDK_FOREIGN_STRUCT || c->kind == SDK_FOREIGN_UNION || c->kind == SDK_FOREIGN_ENUM ||
           c->kind == SDK_FOREIGN_OPTION_SET || c->kind == SDK_FOREIGN_ERROR_ENUM || c->kind == SDK_FOREIGN_NEWTYPE ||
           c->kind == SDK_FOREIGN_OBJC_CLASS || c->kind == SDK_FOREIGN_CF_CLASS;
}

static Shown pointee_shows(OneCx *cx, const Ty *t) {
    static const DclKnown plain[] = {DCL_K_BOOL, DCL_K_SELECTOR, DCL_K_OBJC_BOOL, DCL_K_OPAQUE_POINTER,
                                     DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER};
    static const DclKnown pointers[] = {DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER, DCL_K_AUTORELEASING_POINTER};
    if (!ty_known(t)) return SHOWN_UNKNOWN;
    if (t->kind == TY_EXIST) return exist_shows(cx, t);
    if (t->kind == TY_NOMINAL) {
        const Dcl *d = t->as.nominal.decl;
        if (is_number(cx, d) || is_any_of(cx, d, plain, sizeof plain / sizeof *plain)) return SHOWN_YES;
        if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return class_shows(cx, d);
        if (is_any_of(cx, d, pointers, sizeof pointers / sizeof *pointers)) return pointee_shows(cx, t->as.nominal.args[0]);
        if (dcl_is_known(cx, d, DCL_K_OPTIONAL)) return shows(cx, t);
        if (d->flags & DCL_F_OBJC) return SHOWN_YES;
        const SdkForeign *c = dcl_foreign(cx, d);
        return c ? (is_trivial_foreign(c) ? SHOWN_YES : SHOWN_NO) : SHOWN_NO;
    }
    return SHOWN_NO;
}

static Shown nominal_shows(OneCx *cx, const Ty *t) {
    static const DclKnown collections[] = {DCL_K_ARRAY, DCL_K_DICTIONARY, DCL_K_SET};
    static const DclKnown pointers[] = {DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER, DCL_K_AUTORELEASING_POINTER};
    static const DclKnown plain[] = {DCL_K_BOOL, DCL_K_SELECTOR, DCL_K_OBJC_BOOL, DCL_K_OPAQUE_POINTER,
                                     DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER, DCL_K_ANY_HASHABLE};
    const Dcl *d = t->as.nominal.decl;
    const Ty *const *args = t->as.nominal.args;
    if (is_number(cx, d) || is_any_of(cx, d, plain, sizeof plain / sizeof *plain)) return SHOWN_YES;
    if (d->kind == DCL_ACTOR || d->kind == DCL_CLASS) return class_shows(cx, d);
    if (is_any_of(cx, d, pointers, sizeof pointers / sizeof *pointers)) return pointee_shows(cx, args[0]);
    if (is_any_of(cx, d, collections, sizeof collections / sizeof *collections)) {
        Shown all = SHOWN_YES;
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) all = both(all, shows_as_object(cx, args[i], SHOWN_YES));
        return all;
    }
    if (dcl_is_known(cx, d, DCL_K_OPTIONAL)) {
        const Dcl *inner = ty_decl(args[0]);
        const bool pointer = inner && (is_any_of(cx, inner, pointers, sizeof pointers / sizeof *pointers) ||
                                       dcl_is_known(cx, inner, DCL_K_UNSAFE_RAW_POINTER) ||
                                       dcl_is_known(cx, inner, DCL_K_UNSAFE_MUTABLE_RAW_POINTER));
        return args[0]->kind == TY_FUNC || pointer ? shows(cx, args[0]) : shows_as_object(cx, args[0], SHOWN_NO);
    }
    if (d->flags & DCL_F_OBJC) return SHOWN_YES;                            /* an enum */
    const SdkForeign *c = dcl_foreign(cx, d);
    if (c && is_trivial_foreign(c)) return SHOWN_YES;
    return is_bridged(cx, d);
}

static bool is_void(const Ty *t) { return t->kind == TY_TUPLE && !t->as.tuple.count; }

static Shown params_show(OneCx *cx, const TyFunc *f) {
    Shown all = SHOWN_YES;
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        if (p->own == TY_OWN_INOUT || p->variadic) return SHOWN_NO;
        all = both(all, shows(cx, p->type));
    }
    return all;
}

static Shown shows(OneCx *cx, const Ty *t) {
    if (!ty_known(t)) return SHOWN_UNKNOWN;
    switch (t->kind) {
        case TY_NOMINAL: return nominal_shows(cx, t);
        case TY_EXIST: return exist_shows(cx, t);
        case TY_METATYPE: case TY_EXIST_META: return shows(cx, t->as.inner);
        case TY_SELF: return SHOWN_YES;
        case TY_FUNC: {
            const TyFunc *f = &t->as.func;
            if (f->async || f->thrown) return SHOWN_NO;
            return both(params_show(cx, f), is_void(f->result) ? SHOWN_YES : shows(cx, f->result));
        }
        default: return SHOWN_NO;                                           /* tuples, parameters, opaque types, packs */
    }
}

/* ---- Members ---- */

static bool is_own_generic(OneCx *cx, const Dcl *d) {
    const GenSig *own, *outer;
    if (!dcl_sig(cx, d, &own) || !dcl_sig(cx, d->parent, &outer)) return true;
    return own && own->param_count > (outer ? outer->param_count : 0);
}

/* `throws` becomes an NSError parameter, and nil or false says that it was set: the result has to leave room for that. */
static Shown throwing_result(OneCx *cx, const TyFunc *f) {
    const Dcl *error = dcl_known(cx, DCL_K_ERROR), *d = ty_decl(f->result);
    if (!error) return SHOWN_UNKNOWN;
    if (f->thrown->kind != TY_EXIST || f->thrown->as.exist.proto_count != 1 || f->thrown->as.exist.protos[0] != error) return SHOWN_NO;
    if (f->async || is_void(f->result)) return SHOWN_YES;
    if (d && dcl_is_known(cx, d, DCL_K_OPTIONAL)) return SHOWN_NO;
    return shows_as_object(cx, f->result, SHOWN_NO);
}

static Shown func_shows(OneCx *cx, const Dcl *d, const TyFunc *f) {
    if (is_own_generic(cx, d)) return SHOWN_NO;
    Shown all = params_show(cx, f);
    if (d->kind == DCL_INIT) return f->async ? SHOWN_NO : all;
    if (d->kind == DCL_SUBSCRIPT) {
        if (f->param_count != 1) return SHOWN_NO;
        const Dcl *index = ty_decl(f->params[0].type);
        const bool whole = index && is_number(cx, index) && !dcl_is_known(cx, index, DCL_K_FLOAT) &&
                           !dcl_is_known(cx, index, DCL_K_DOUBLE) && !dcl_is_known(cx, index, DCL_K_CGFLOAT);
        all = both(all, whole ? SHOWN_YES : both(shows_as_object(cx, f->params[0].type, SHOWN_NO), SHOWN_YES));
    }
    if (!is_void(f->result)) all = both(all, shows(cx, f->result));
    return f->thrown ? both(all, throwing_result(cx, f)) : all;
}

static Shown member_shows(OneCx *cx, const Dcl *d) {
    if (d->access <= DCL_FILEPRIVATE || (d->flags & DCL_F_IMPLICIT)) return SHOWN_NO;
    if (dl_is_operator(d)) return SHOWN_NO;
    if ((d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) && (d->flags & (DCL_F_ASYNC | DCL_F_THROWS))) return SHOWN_NO;
    const Ty *t = dcl_type(cx, d);
    if (!ty_known(t)) return SHOWN_UNKNOWN;
    if (d->kind == DCL_VAR) return shows(cx, t);
    return t->kind == TY_FUNC ? func_shows(cx, d, &t->as.func) : SHOWN_UNKNOWN;
}

/* @objcMembers goes for subclasses too, and a header can say it as well: test methods are found through it. */
static bool in_objc_members(OneCx *cx, const Dcl *cls) {
    const DclVec *protocols;
    const Ty *superclass = NULL;
    const Dcl *c = cls;
    bool shown = false, known = true;
    while (c && !shown && known) {
        const DclBody *body = dcl_rec(c)->body;
        if (body && body->objc_members) {
            shown = body->objc_members == DCL_IS_SHOWN;
            break;
        }
        const SdkForeign *header = dcl_foreign(cx, c);
        shown = dcl_has_attr(dcl_attrs(c), "@objcMembers") || (header && (header->flags & SDK_FOREIGN_OBJC_MEMBERS));
        if (shown) break;
        superclass = NULL;
        known = dcl_heritage(cx, c, &protocols, &superclass);
        c = superclass ? ty_decl(superclass) : NULL;
    }
    if (known) dcl_body_of(cx, cls)->objc_members = shown ? DCL_IS_SHOWN : DCL_NOT_SHOWN;
    return shown;
}

static uint32_t of_that_shape(OneCx *cx, const Dcl *cls, const Dcl *requirement) {
    DclList found;
    uint32_t count = 0;
    (void)dcl_lookup(cx, cls, requirement->name, &found);
    for (uint32_t i = 0; i < found.count; i++) count += dcl_same_shape(cx, found.items[i], requirement);
    return count;
}

/* It satisfies a requirement of an @objc protocol that the class or one of its extensions states, or an optional
 * requirement of one that a superclass states. */
static bool meets_objc_requirement(OneCx *cx, const Dcl *cls, const Dcl *d) {
    for (const Dcl *cur = cls; cur;) {
        const bool inherited = cur != cls;
        DclVec all = {0};
        (void)dcl_protocol_closure(cx, dcl_stated_protocols(cx, cur), &all);
        for (uint32_t i = 0; i < all.count; i++) {
            const Dcl *p = all.items[i];
            DclList found;
            if (!(p->flags & DCL_F_OBJC) || !dcl_lookup(cx, p, d->name, &found)) continue;
            for (uint32_t k = 0; k < found.count; k++) {
                const Dcl *q = found.items[k];
                if (q->parent != p || !(q->flags & DCL_F_OBJC) || !dcl_same_shape(cx, d, q)) continue;
                if (dcl_matches_objc_req(cx, cls, d, q, inherited)) return true;
                if (!inherited && (of_that_shape(cx, cls, q) == 1 || dcl_type(cx, d) == dcl_type(cx, q))) return true;
            }
        }
        const Ty *superclass = NULL;
        if (!dcl_superclass(cx, cur, &superclass) || !superclass) break;
        const Dcl *next = ty_decl(superclass);
        if (next == cur) break;
        cur = next;
    }
    return false;
}

/* `required init` overrides that of the superclass without saying so. */
static void infer_override(OneCx *cx, const Dcl *d) {
    if (d->kind != DCL_INIT || !d->ast || !(d->flags & DCL_F_REQUIRED) || (d->flags & DCL_F_OVERRIDE)) return;
    bool known;
    const Dcl *base = dcl_override_base(cx, d, &known);
    if (base && (base->flags & DCL_F_REQUIRED)) dcl_rec(d)->d.flags |= DCL_F_OVERRIDE;
}

static void follow_overridden(OneCx *cx, const Dcl *d) {
    bool known;
    DclRec *r = dcl_rec(d);
    const Dcl *made_for = d->ast || dcl_from_image(d) ? NULL : r->facts->base_init;
    const Dcl *base = made_for ? made_for : dcl_override_base(cx, d, &known);
    if (!base) return;
    dcl_infer_objc(cx, base);
    r->d.flags |= base->flags & DCL_F_OBJC;
    /* Who overrides a member that is always called through Objective-C is so too, unless it is final. */
    const bool stays = d->kind != DCL_INIT && (d->flags & DCL_F_FINAL);
    if ((d->flags & DCL_F_OBJC) && !stays) r->d.flags |= base->flags & DCL_F_DYNAMIC;
}

static void infer_new(OneCx *cx, const Dcl *cls, const Dcl *d) {
    DclRec *r = dcl_rec(d);
    bool shown = meets_objc_requirement(cx, cls, d);
    if (!shown && in_objc_members(cx, cls)) {
        const Shown answer = member_shows(cx, d);
        shown = answer == SHOWN_YES;
        if (answer == SHOWN_UNKNOWN) {
            dcl_rec(d->parent)->body->open = one_printf(dcl_table(cx)->arena, "whether Objective-C sees %s", dcl_full_name(cx, d));
        }
    }
    if (shown) r->d.flags |= DCL_F_OBJC;
}

void dcl_infer_objc(OneCx *cx, const Dcl *d) {
    DclRec *r = dcl_rec(d);
    const Dcl *cls = dcl_class_around(d);
    if (r->objc_known || dcl_from_image(d) || !cls || dcl_has_attr(dcl_attrs(d), "@nonobjc")) return;
    if (d->kind != DCL_FUNC && d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT && d->kind != DCL_INIT) return;
    r->objc_known = true;
    infer_override(cx, d);
    if (d->flags & DCL_F_OVERRIDE) follow_overridden(cx, d);
    if (!(d->flags & DCL_F_OBJC) && d->ast) infer_new(cx, cls, d);
    /* An extension has no slots in the vtable, so there it is always called through Objective-C. */
    if ((d->flags & DCL_F_OBJC) && d->parent->kind == DCL_EXTENSION && !(dcl_mods(d) & MOD_FINAL) &&
        !(cls->flags & DCL_F_FINAL)) {
        r->d.flags = (d->flags & ~(uint32_t)DCL_F_FINAL) | DCL_F_DYNAMIC;
    }
}

/* An instance method declared on an Objective-C root class from a header (or on a protocol it adopts directly) is
 * also callable on the class object itself (e.g. `NSObject.Type.perform(_:)`). Headers declare it on instances only. */
bool dl_is_root_class_object_method(OneCx *cx, const Ty *inst, const Dcl *d) {
    if (!d || d->kind != DCL_FUNC || (d->flags & DCL_F_STATIC)) return false;
    const Dcl *owner = dcl_nominal(cx, d);
    const SdkForeign *mf = dcl_foreign(cx, d);
    if (!owner || !mf || mf->kind != SDK_FOREIGN_OBJC_METHOD) return false;
    if (ty_known(inst) && (inst->kind == TY_METATYPE || inst->kind == TY_EXIST_META)) inst = inst->as.inner;
    if (ty_known(inst) && inst->kind == TY_EXIST) inst = inst->as.exist.superclass;
    if (ty_known(inst) && inst->kind == TY_SELF) inst = inst->as.inner;
    if (ty_known(inst) && inst->kind == TY_OPENED) inst = inst->as.opened.exist->as.exist.superclass;
    const Dcl *cls = inst && ty_known(inst) ? ty_decl(inst) : NULL;
    if (!cls || cls->kind != DCL_CLASS) return false;
    const Dcl *root = cls;
    const DclVec *protocols = NULL;
    const Ty *superclass = NULL;
    for (uint32_t depth = 0; depth < 64u; ++depth) {
        superclass = NULL;
        if (!dcl_heritage(cx, root, &protocols, &superclass)) return false;
        if (!superclass) break;
        root = ty_decl(superclass);
        if (!root || root->kind != DCL_CLASS) return false;
    }
    const SdkForeign *rf = dcl_foreign(cx, root);
    if (!rf || rf->kind != SDK_FOREIGN_OBJC_CLASS) return false;
    if (owner == root) return true;
    if (owner->kind != DCL_PROTOCOL || !protocols) return false;
    for (uint32_t i = 0; i < protocols->count; ++i) {
        if (protocols->items[i] == owner) return true;
    }
    return false;
}
