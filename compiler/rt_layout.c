/*
 * rt_layout.c — size, alignment, extra inhabitants and spare bits of any type, and how enums store their cases.
 *
 * Two kinds of unused values matter. Extra inhabitants are bit patterns that no value has; an enum with one payload
 * case stores its empty cases in them. Spare bits are single bits that are zero in every value; an enum with several
 * payload cases stores the case number in the spare bits that all payloads share. tests/test_rt_layout.c compares every
 * rule below with what swiftc and the runtime say.
 */
#include "rt_source.h"

#define XI_MAX 0x7FFFFFFFu

/* ---- Cache ---- */

typedef struct {
    const void *decl;           /* a declaration, or NULL */
    const char *name;           /* the mangled type, or NULL */
    const RtGenericSig *sig;    /* what parameters in `name` mean */
    RtLayout layout;
    RtEnumLayout cases;
    enum { L_NEW = 0, L_BUSY, L_READY, L_REFUSED } state;
    const char *why;            /* it was refused */
} Entry;

/* A layout that is being computed, for the one before it in the chain. */
typedef struct Computing {
    const RtDecl *decl;
    size_t name;                /* length of the name with its arguments */
    const struct Computing *outer;
} Computing;

typedef struct {
    Entry **slots;              /* open addressing, a power of two, at most half full */
    size_t cap, count;
    const Computing *inner;     /* what is being computed now */
} Cache;

static size_t hash_key(const void *decl, const char *name, const RtGenericSig *sig) {
    uint64_t h = 1469598103934665603u ^ (uint64_t)(uintptr_t)decl ^ ((uint64_t)(uintptr_t)sig << 7);
    for (const char *p = name; p && *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211u;
    h *= 0x9E3779B97F4A7C15u;
    return (size_t)(h ^ (h >> 32));
}

static Entry *lookup(RtEmit *e, const void *decl, const char *name, const RtGenericSig *sig) {
    if (!e->layout) e->layout = ARENA_ALLOC(e->arena, Cache);
    Cache *c = (Cache *)e->layout;
    if (c->count * 2 >= c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64;
        Entry **slots = ARENA_ALLOC_N(e->arena, Entry *, cap);
        for (size_t i = 0; i < c->cap; i++) {
            if (!c->slots[i]) continue;
            size_t k = hash_key(c->slots[i]->decl, c->slots[i]->name, c->slots[i]->sig);
            while (slots[k & (cap - 1)]) k++;
            slots[k & (cap - 1)] = c->slots[i];
        }
        c->slots = slots;
        c->cap = cap;
    }
    size_t k = hash_key(decl, name, sig);
    for (;; k++) {
        Entry **slot = &c->slots[k & (c->cap - 1)];
        if (!*slot) {
            Entry *n = *slot = ARENA_ALLOC(e->arena, Entry);
            n->decl = decl;
            n->name = name;
            n->sig = sig;
            c->count++;
            return n;
        }
        if ((*slot)->decl == decl && (*slot)->sig == sig &&
            ((*slot)->name == name || (name && (*slot)->name && strcmp((*slot)->name, name) == 0))) return *slot;
    }
}

/* ---- Simple layouts ---- */

static const uint8_t kRefSpare[8] = { 0x07, 0, 0, 0, 0, 0, 0, 0xF0 };   /* a Swift object, or metadata */

typedef enum { SPARE_NONE = 0, SPARE_REF, SPARE_ALL } Spare;

static uint8_t *spare_bytes(RtEmit *e, uint32_t size) { return ARENA_ALLOC_N(e->arena, uint8_t, size ? size : 1u); }

/* `words` pointer-sized words that all have the same spare bits. */
static bool words(RtEmit *e, RtLayout *out, uint32_t n, Spare spare, uint32_t xi, bool pod) {
    uint8_t *s = spare_bytes(e, n * 8);
    for (uint32_t i = 0; spare == SPARE_REF && i < n; i++) memcpy(s + i * 8, kRefSpare, 8);
    *out = (RtLayout){ .fixed = true, .size = n * 8, .stride = n * 8, .align = 8, .xi = xi, .pod = pod,
                       .bitwise_takable = true, .spare = s };
    return true;
}

static bool empty(RtLayout *out) {
    static const uint8_t none[1];
    *out = (RtLayout){ .fixed = true, .stride = 1, .align = 1, .pod = true, .bitwise_takable = true, .spare = none };
    return true;
}

static bool unknown(RtLayout *out) {
    memset(out, 0, sizeof(*out));
    return true;
}

static uint32_t round_up(uint32_t v, uint32_t align) { return (v + align - 1u) / align * align; }

/* ---- Types ---- */

/* `sig` describes the parameters that remain in `t`. */
static bool type_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig, RtLayout *out);
static bool nominal_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig, const Entry **out);

static bool is_class(const RtType *t) { return t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_CLASS; }

bool rt_counted_by_swift(const RtDecl *d) {
    while (d && d->origin != RT_ORIGIN_OBJC && d->origin != RT_ORIGIN_C) {
        if (!d->superclass) return true;
        d = d->superclass->decl;
    }
    return false;
}

bool rt_class_bound(const RtDecl *p) {
    if (p->class_bound || p->is_objc) return true;
    for (size_t i = 0; i < p->ninherited; i++)
        if (rt_class_bound(p->inherited[i])) return true;
    return false;
}

/* The class that conforming types are or inherit from, NULL: any. */
static const RtType *superclass_in(const RtDecl *p) {
    for (size_t i = 0; i < p->sig.nreqs; i++)
        if (p->sig.reqs[i].kind == RT_REQ_SUPERCLASS && p->sig.reqs[i].subject->kind == RT_TY_PARAM) return p->sig.reqs[i].type;
    const RtType *found = p->superclass;
    for (size_t i = 0; i < p->ninherited && !found; i++) found = superclass_in(p->inherited[i]);
    return found;
}

/* Does a requirement on the subject make it a class? */
static bool makes_class(const RtRequirement *r, const RtType **superclass) {
    if (r->kind == RT_REQ_SUPERCLASS) *superclass = r->type;
    else if (r->kind == RT_REQ_CONFORMS && !*superclass) *superclass = superclass_in(r->proto);
    return r->kind == RT_REQ_SUPERCLASS || r->kind == RT_REQ_ANY_OBJECT || (r->kind == RT_REQ_CONFORMS && rt_class_bound(r->proto));
}

/* The same for the member `name` of a type that conforms to `p`. */
static bool demands_class(const RtDecl *p, const char *name, const RtType **superclass) {
    bool found = false;
    for (size_t i = 0; i < p->sig.nreqs; i++) {
        const RtType *s = p->sig.reqs[i].subject;
        if (s->kind == RT_TY_ASSOC && s->result->kind == RT_TY_PARAM && strcmp(s->name, name) == 0)
            found |= makes_class(&p->sig.reqs[i], superclass);
    }
    for (size_t i = 0; i < p->ninherited; i++) found |= demands_class(p->inherited[i], name, superclass);
    return found;
}

/* Bounds on the declaration of an associated type need not occur in the
 * caller's generic signature, even when the type is equated to a parameter. */
static bool member_class_bound(const RtGenericSig *sig, const RtType *t, const RtType **superclass) {
    bool found = false;
    for (size_t i = 0; sig && i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (r->kind == RT_REQ_CONFORMS && rt_type_equal(r->subject, t->result))
            found |= demands_class(r->proto, t->name, superclass);
    }
    found |= demands_class(t->proto, t->name, superclass);
    /* T.A.B: what the protocol of A demands */
    const RtDecl *up = t->result->kind == RT_TY_ASSOC ? t->result->proto : NULL;
    for (size_t i = 0; up && i < up->sig.nreqs; i++) {
        const RtRequirement *r = &up->sig.reqs[i];
        if (r->kind == RT_REQ_CONFORMS && r->subject->kind == RT_TY_ASSOC && strcmp(r->subject->name, t->result->name) == 0)
            found |= demands_class(r->proto, t->name, superclass);
    }
    return found;
}

bool rt_sig_class_bound(const RtGenericSig *sig, const RtType *t, const RtType **superclass) {
    bool found = false, member = t->kind == RT_TY_ASSOC;
    const RtType *root = t;
    while (root->kind == RT_TY_ASSOC) root = root->result;
    *superclass = NULL;
    if (root->kind == RT_TY_OPAQUE) {       /* the signature at hand says nothing about it */
        *superclass = t->superclass;
        return t->any_object;
    }
    for (size_t i = 0; sig && i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (!rt_type_equal(r->subject, t)) continue;
        found |= makes_class(r, superclass);
        if (r->kind == RT_REQ_SAME_TYPE && r->type->kind == RT_TY_ASSOC)
            found |= member_class_bound(sig, r->type, superclass);
    }
    if (member) found |= member_class_bound(sig, t, superclass);
    return found;
}

/* The class that a protocol, or one that it inherits from, demands of Self. All that a value has are of one line, so the
 * first one tells who counts the object. */
static const RtType *demanded_superclass(const RtDecl *p) {
    for (size_t i = 0; i < p->sig.nreqs; i++)
        if (p->sig.reqs[i].kind == RT_REQ_SUPERCLASS && p->sig.reqs[i].subject->kind == RT_TY_PARAM) return p->sig.reqs[i].type;
    for (size_t i = 0; i < p->ninherited; i++) {
        const RtType *t = demanded_superclass(p->inherited[i]);
        if (t) return t;
    }
    return NULL;
}

/* Protocols that need a witness table in the existential: not implied by another one, known at run time, not from
 * Objective-C. */
static uint32_t witness_count(const RtType *t, bool *is_class_existential, bool *is_error) {
    uint32_t n = 0;
    *is_class_existential = t->superclass || t->any_object;
    *is_error = false;
    for (size_t i = 0; i < t->nprotos; i++) {
        const RtDecl *p = t->protos[i];
        if (rt_class_bound(p)) *is_class_existential = true;
        if (p->is_marker || p->is_objc || rt_proto_is_implied(t, i)) continue;
        n++;
        *is_error = p->is_error;
    }
    *is_error = *is_error && n == 1 && !*is_class_existential;
    return n;
}

static bool existential_layout(RtEmit *e, const RtType *t, RtLayout *out) {
    bool is_object, is_error;
    uint32_t n = witness_count(t, &is_object, &is_error);
    if (is_error) return words(e, out, 1, SPARE_REF, XI_MAX, false);
    if (!is_object) {
        words(e, out, 4 + n, SPARE_NONE, XI_MAX, false);
        out->has_buffer = true;
        return true;
    }
    words(e, out, 1 + n, SPARE_REF, XI_MAX, false);
    /* the object may come from Objective-C unless its class says otherwise */
    const RtType *superclass = t->superclass;
    for (size_t i = 0; i < t->nprotos && !superclass; i++) superclass = demanded_superclass(t->protos[i]);
    if (!superclass || !rt_counted_by_swift(superclass->decl)) memset((uint8_t *)(uintptr_t)out->spare, 0, 8);
    return true;
}

static bool function_layout(RtEmit *e, const RtType *t, RtLayout *out) {
    switch (t->convention) {
    case RT_FN_THICK:
        if (!t->escaping) return rt_refuse(e, "layout of a non-escaping function");
        return words(e, out, 2, SPARE_NONE, XI_MAX, false);
    case RT_FN_BLOCK: return words(e, out, 1, SPARE_REF, XI_MAX, false);
    case RT_FN_THIN:
    case RT_FN_C: return words(e, out, 1, SPARE_NONE, XI_MAX, true);
    }
    return rt_refuse(e, "layout of an unknown function convention");
}

/* ---- Metatypes ----
 * Measured. Of a struct, an enum or a tuple there is just one metatype, so a place that says `S.Type` stores nothing, and
 * neither does the `S.Type?` or the tuple in it. A generic declaration does not know that: where it holds a T that is
 * S.Type, and for the runtime everywhere, it is a word like any other metatype. As a layout that word is Any.Type. */

static const RtType kAny = {.kind = RT_TY_EXISTENTIAL}, kMetatypeWord = {.kind = RT_TY_EXIST_METATYPE, .result = &kAny};

static bool is_optional(const RtDecl *d) { return d->mangled && strcmp(d->mangled, "Sq") == 0; }

static bool is_member(const RtType *t) { return t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC; }

/* `t` with a word for each metatype that is stored in its values. `only_open`: for those of parameters; a declaration that
 * writes one down has the word for any argument. NULL after a refusal. */
static const RtType *with_words(RtEmit *e, const RtType *t, bool only_open) {
    if (t->kind == RT_TY_METATYPE) return only_open && !is_member(t->result) ? t : &kMetatypeWord;
    if (t->kind == RT_TY_PACK_EXPANSION) {
        const RtType *one = with_words(e, t->result, only_open);
        if (!one || one == t->result) return one ? t : NULL;
        rt_refuse(e, "a pack of metatypes");
        return NULL;
    }
    const bool list = t->kind == RT_TY_PACK || (t->kind == RT_TY_NOMINAL && is_optional(t->decl)), tuple = t->kind == RT_TY_TUPLE;
    const size_t n = list ? t->nargs : tuple ? t->nelems : 0;
    RtType *copy = NULL;
    for (size_t i = 0; i < n; i++) {
        const RtType *old = list ? t->args[i] : t->elems[i].type, *now = with_words(e, old, only_open);
        if (!now) return NULL;
        if (now == old) continue;
        if (!copy) {
            copy = ARENA_ALLOC(e->arena, RtType);
            *copy = *t;
            if (list) copy->args = memcpy(ARENA_ALLOC_N(e->arena, const RtType *, n), t->args, n * sizeof(*t->args));
            else copy->elems = memcpy(ARENA_ALLOC_N(e->arena, RtElem, n), t->elems, n * sizeof(*t->elems));
        }
        if (list) ((const RtType **)(uintptr_t)copy->args)[i] = now;
        else ((RtElem *)(uintptr_t)copy->elems)[i].type = now;
    }
    return copy ? copy : t;
}

const RtType *rt_held_type(RtEmit *e, const RtType *t) { return with_words(e, t, false); }

/* The arguments as `d` holds them. Optional is no such declaration: S.Type? is written with the type in it. */
static const RtType *const *held_args(RtEmit *e, const RtDecl *d, const RtType *const *args, size_t n) {
    const RtType pack = {.kind = RT_TY_PACK, .args = args, .nargs = n}, *held = is_optional(d) ? &pack : rt_held_type(e, &pack);
    return held ? held->args : NULL;
}

const RtType *rt_part_type(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtType *part) {
    const size_t n = rt_sig_param_count(&d->sig);
    if (!args || !n || !part) return part;
    if (!(part = with_words(e, part, true)) || !(args = held_args(e, d, args, n))) return NULL;
    return rt_type_substitute(e, part, &d->sig, args);
}

static bool metatype_layout(RtEmit *e, const RtType *t, RtLayout *out) {
    switch (t->result->kind) {
    case RT_TY_PARAM:
    case RT_TY_ASSOC: return words(e, out, 1, SPARE_REF, XI_MAX, true);
    case RT_TY_NOMINAL:
        if (is_class(t->result)) return words(e, out, 1, SPARE_REF, XI_MAX, true);
        /* fall through */
    case RT_TY_TUPLE: return empty(out);
    default: return rt_refuse(e, "layout of this metatype");
    }
}

/* Fields one after the other. A struct or tuple has the extra inhabitants of the field with the most, the first one
 * among equals; bytes between fields are spare, bytes after the last one are not part of the value. */
static bool aggregate(RtEmit *e, const RtLayout *fields, size_t n, RtLayout *out) {
    uint32_t *offsets = ARENA_ALLOC_N(e->arena, uint32_t, n ? n : 1u);
    empty(out);
    for (size_t i = 0; i < n; i++) {
        const RtLayout *f = &fields[i];
        if (!f->fixed) return unknown(out);
        if (f->size > INT32_MAX - out->size - f->align) return rt_refuse(e, "type larger than 2 GB");
        offsets[i] = round_up(out->size, f->align);
        out->size = offsets[i] + f->size;
        if (f->align > out->align) out->align = f->align;
        out->pod &= f->pod;
        out->bitwise_takable &= f->bitwise_takable;
        out->has_buffer |= f->has_buffer;
        out->addressable |= f->addressable;
        if (f->xi > out->xi) {
            out->xi = f->xi;
            out->xi_type = f->xi_type;
            out->xi_offset = offsets[i] + f->xi_offset;
            out->xi_tables = f->xi_tables;
            out->xi_first = f->xi_first;
        }
    }
    uint8_t *spare = spare_bytes(e, out->size);
    uint32_t at = 0;
    for (size_t i = 0; i < n; i++) {
        if (offsets[i] > at) memset(spare + at, 0xFF, offsets[i] - at);
        if (fields[i].size) memcpy(spare + offsets[i], fields[i].spare, fields[i].size);
        if (offsets[i] + fields[i].size > at) at = offsets[i] + fields[i].size;
    }
    out->spare = spare;
    out->stride = out->size ? round_up(out->size, out->align) : 1u;
    out->offsets = offsets;
    return true;
}

static bool tuple_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig, RtLayout *out) {
    RtLayout *es = ARENA_ALLOC_N(e->arena, RtLayout, t->nelems ? t->nelems : 1u);
    for (size_t i = 0; i < t->nelems; i++)
        if (!type_layout(e, t->elems[i].type, sig, &es[i])) return false;
    return aggregate(e, es, t->nelems, out);
}

static bool builtin_layout(RtEmit *e, const RtType *t, RtLayout *out) {
    const char *s = t->name;
    if (strcmp(s, "Bo") == 0) return words(e, out, 1, SPARE_REF, XI_MAX, false);
    if (strcmp(s, "Bb") == 0 || strcmp(s, "BO") == 0) return words(e, out, 1, SPARE_NONE, XI_MAX, false);
    if (strcmp(s, "Bp") == 0) return words(e, out, 1, SPARE_NONE, 1, true);
    if (strcmp(s, "Bw") == 0) return words(e, out, 1, SPARE_NONE, 0, true);
    if (strcmp(s, "BI") == 0) return words(e, out, 2, SPARE_NONE, 1, true);
    if (strcmp(s, "BB") == 0) {                             /* UnsafeValueBuffer: 3 words, opaque address-only storage */
        words(e, out, 3, SPARE_NONE, 0, false);
        out->bitwise_takable = false;
        return true;
    }
    if (strcmp(s, "Be") == 0) {                             /* the object, then a witness table with flags in it */
        words(e, out, 2, SPARE_REF, XI_MAX, true);
        memset((uint8_t *)(uintptr_t)out->spare + 8, 0, 8);
        return true;
    }
    if (strcmp(s, "Bj") == 0 || strcmp(s, "Bc") == 0) {     /* objects that lie on 16 bytes */
        words(e, out, 1, SPARE_REF, XI_MAX, true);
        ((uint8_t *)(uintptr_t)out->spare)[0] = 0x0F;
        return true;
    }
    char *end = NULL;
    unsigned long bits = s[0] == 'B' && (s[1] == 'i' || s[1] == 'f') ? strtoul(s + 2, &end, 10) : 0;
    unsigned long lanes = 1;
    if (end && strncmp(end, "_Bv", 3) == 0) lanes = strtoul(end + 3, &end, 10);      /* a vector lies like one lane */
    if (!end || strcmp(end, "_") != 0 || !lanes || lanes > 4096) return rt_refuse(e, "layout of Builtin type %s", s);
    bool whole = bits == 16 || bits == 32 || bits == 64 || (s[1] == 'i' && (bits == 1 || bits == 8 || bits == 128));
    if (!whole) return rt_refuse(e, "layout of Builtin type %s", s);
    uint32_t align = bits == 1 ? 1u : (uint32_t)bits / 8u, size = align * (uint32_t)lanes;
    bool single = bits == 1 && lanes == 1;
    if (bits == 1 && !single) return rt_refuse(e, "layout of Builtin type %s", s);
    uint8_t *spare = spare_bytes(e, size);
    if (single) spare[0] = 0xFE;
    *out = (RtLayout){ .fixed = true, .size = size, .stride = size, .align = align, .xi = single ? 254u : 0u, .pod = true,
                       .bitwise_takable = true, .spare = spare };
    return true;
}

static bool type_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig, RtLayout *out) {
    bool ok = false;
    switch (t->kind) {
    case RT_TY_NOMINAL:
        if (is_class(t)) {
            bool native = t->decl->origin != RT_ORIGIN_OBJC && t->decl->origin != RT_ORIGIN_C;
            ok = words(e, out, 1, native ? SPARE_REF : SPARE_NONE, XI_MAX, false);
        } else {
            const Entry *n;
            if (!nominal_layout(e, t, sig, &n)) return false;
            *out = n->layout;
            return true;
        }
        break;
    case RT_TY_TUPLE: return tuple_layout(e, t, sig, out);
    case RT_TY_FUNC: ok = function_layout(e, t, out); break;
    case RT_TY_EXISTENTIAL: ok = existential_layout(e, t, out); break;
    case RT_TY_METATYPE: ok = metatype_layout(e, t, out); break;
    case RT_TY_EXIST_METATYPE: {
        bool is_object, is_error;
        ok = words(e, out, 1 + witness_count(t->result, &is_object, &is_error), SPARE_REF, XI_MAX, true);
        break;
    }
    case RT_TY_PARAM:
    case RT_TY_OPAQUE:
    case RT_TY_ASSOC: {
        const RtType *same = rt_sig_reduced(sig, t), *root = t, *superclass;
        if (same != t) return type_layout(e, same, sig, out);
        while (root->kind == RT_TY_ASSOC) root = root->result;
        /* a description does not say which type a conformance gives to a member; of an opaque type nobody may say it */
        if (root->kind != RT_TY_PARAM && root->kind != RT_TY_OPAQUE) return rt_refuse(e, "layout of the member '%s' of a type that is no generic parameter", t->name);
        ok = rt_sig_class_bound(sig, t, &superclass) ? words(e, out, 1, SPARE_NONE, XI_MAX, false) : unknown(out);
        break;
    }
    case RT_TY_BUILTIN: ok = builtin_layout(e, t, out); break;
    case RT_TY_PACK_EXPANSION: ok = unknown(out); break;
    case RT_TY_PACK:
    case RT_TY_INTEGER: return rt_refuse(e, "a generic argument that is no type has no layout");
    }
    out->xi_type = out->xi ? t : NULL;
    return ok;
}

/* A stored property: weak and unowned references have their own form. For an instance of a generic struct this is what
 * compiled code knows; the runtime's own table for `unowned let x: T` does not know the class and says that the value
 * cannot be moved bitwise. */
static bool field_layout(RtEmit *e, const RtField *f, const RtType *t, const RtGenericSig *sig, RtLayout *out) {
    if (f->ref == RT_REF_STRONG) return type_layout(e, t, sig, out);
    const RtType *obj = t;
    bool optional = obj->kind == RT_TY_NOMINAL && is_optional(obj->decl);
    if (optional) obj = obj->args[0];
    bool swift = is_class(obj) && rt_counted_by_swift(obj->decl);
    uint32_t tables = 0;
    if (obj->kind == RT_TY_EXISTENTIAL) {
        bool is_object, is_error;
        tables = witness_count(obj, &is_object, &is_error);
        if (!is_object) return rt_refuse(e, "%s: reference to a type that is not a class", f->name);
        const RtType *superclass = obj->superclass;
        for (size_t i = 0; i < obj->nprotos && !superclass; i++) superclass = superclass_in(obj->protos[i]);
        swift = superclass && rt_counted_by_swift(superclass->decl);
    } else if (obj->kind == RT_TY_PARAM || obj->kind == RT_TY_ASSOC || obj->kind == RT_TY_OPAQUE) {
        const RtType *superclass;
        rt_sig_class_bound(sig, obj, &superclass);
        swift = superclass && rt_counted_by_swift(superclass->decl);
    } else if (!is_class(obj)) {
        return rt_refuse(e, "%s: reference to a type that is not a class", f->name);
    }
    words(e, out, 1 + tables, SPARE_REF, 0, f->ref == RT_REF_UNMANAGED);
    uint8_t *spare = (uint8_t *)(uintptr_t)out->spare;
    if (f->ref == RT_REF_UNMANAGED) {
        if (obj->kind == RT_TY_EXISTENTIAL && !swift) memset(spare, 0, 8);
        out->xi = XI_MAX - optional;
        out->xi_first = optional;
    } else {
        memset(spare, 0, 8);
        out->bitwise_takable = f->ref == RT_REF_UNOWNED && swift;
        out->xi = f->ref == RT_REF_UNOWNED && !optional ? 1u : 0u;
        if (tables) {
            out->xi = XI_MAX;
            out->xi_tables = tables;
        }
    }
    out->xi_type = out->xi ? obj : NULL;
    return true;
}

/* ---- Enums ---- */

static uint32_t bits_for(uint64_t values) {     /* smallest n with 2^n >= values */
    uint32_t n = 0;
    while (n < 63 && ((uint64_t)1 << n) < values) n++;
    return n;
}

static uint32_t count_bits(const uint8_t *mask, uint32_t size) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < size; i++) n += (uint32_t)__builtin_popcount(mask[i]);
    return n;
}

/* How many bytes hold a tag with `tags` different values, as the runtime counts. */
static uint32_t tag_bytes(uint64_t tags) { return tags <= 1 ? 0u : tags < 256 ? 1u : tags < 65536 ? 2u : 4u; }

/* How many tag values the empty cases need when each has `bits` payload bits to tell them apart. */
static uint64_t tags_for_empty(uint64_t empty_cases, uint32_t bits) {
    if (!empty_cases) return 0;
    return bits >= 32 ? 1u : (empty_cases + ((uint64_t)1 << bits) - 1u) >> bits;
}

/* The bits above the lowest `used` ones of the tag bytes are spare. */
static void spare_tag(uint8_t *tag, uint32_t nbytes, uint32_t used) {
    for (uint32_t i = 0; i < nbytes; i++, used = used > 8 ? used - 8 : 0)
        tag[i] = used >= 8 ? 0 : (uint8_t)(0xFFu << used);
}

static bool finish_enum(RtLayout *out, uint32_t size, uint32_t align, uint64_t xi, const uint8_t *spare) {
    out->fixed = true;
    out->size = size;
    out->align = align;
    out->stride = size ? round_up(size, align) : 1u;
    out->xi = xi > XI_MAX ? XI_MAX : (uint32_t)xi;
    out->spare = spare;
    return true;
}

static bool tag_only(RtEmit *e, size_t n, RtLayout *out) {
    uint32_t size = n <= 1 ? 0u : n <= 256 ? 1u : n <= 65536 ? 2u : 4u;
    uint8_t *spare = spare_bytes(e, size);
    spare_tag(spare, size, bits_for(n));
    return finish_enum(out, size, size ? size : 1u, size ? ((uint64_t)1 << (size * 8)) - n : 0u, spare);
}

static bool single_payload(RtEmit *e, const RtLayout *p, RtEnumLayout *c, RtLayout *out) {
    c->xi_used = c->nempty < p->xi ? (uint32_t)c->nempty : p->xi;
    if (c->nempty <= p->xi)
        return finish_enum(out, p->size, p->align, p->xi - c->nempty, c->nempty ? spare_bytes(e, p->size) : p->spare);
    uint64_t tags = 1u + tags_for_empty(c->nempty - p->xi, p->size >= 4 ? 32u : p->size * 8);
    c->extra_tag_bytes = tag_bytes(tags);
    uint8_t *spare = spare_bytes(e, p->size + c->extra_tag_bytes);
    spare_tag(spare + p->size, c->extra_tag_bytes, bits_for(tags));
    return finish_enum(out, p->size + c->extra_tag_bytes, p->align, 0, spare);
}

/* `spares`: the payloads as the declaration sees them, without arguments; the tag may use only what is spare there.
 * NULL: the runtime lays the enum out because a payload depends on a generic parameter; it knows no spare bits. */
static bool multi_payload(RtEmit *e, const RtLayout *ps, const RtLayout *spares, size_t n, RtEnumLayout *c, RtLayout *out) {
    uint32_t size = 0, align = 1;
    for (size_t i = 0; i < n; i++) {
        if (ps[i].size > size) size = ps[i].size;
        if (ps[i].align > align) align = ps[i].align;
    }
    c->payload_size = size;
    uint8_t *common = spare_bytes(e, size);
    bool usable = spares != NULL;
    /* a value that knows its own address cannot be moved to take the tag out of it; a buffer may not be touched */
    for (size_t i = 0; usable && i < n; i++) usable = spares[i].bitwise_takable && !spares[i].has_buffer;
    if (usable && size) memset(common, 0xFF, size);
    for (size_t i = 0; usable && i < n; i++)
        for (uint32_t b = 0; b < ps[i].size; b++) common[b] &= spares[i].spare[b];
    uint32_t ncommon = count_bits(common, size);
    uint64_t tags = n + tags_for_empty(c->nempty, size > 0x10000000u ? 32u : size * 8 - ncommon);
    uint32_t tag_bits = bits_for(tags), in_payload = tag_bits < ncommon ? tag_bits : ncommon;
    if (!spares) c->extra_tag_bytes = tag_bytes(tags);
    else if (tag_bits > ncommon)
        c->extra_tag_bytes = tag_bits - ncommon <= 8 ? 1u : tag_bits - ncommon <= 16 ? 2u : 4u;
    /* the tag takes the highest common bits */
    uint8_t *spare = spare_bytes(e, size + c->extra_tag_bytes), *mask = spare_bytes(e, size);
    if (size) memcpy(spare, common, size);
    uint32_t left = in_payload;
    for (uint32_t b = size; left && b-- > 0;) {
        for (int bit = 7; left && bit >= 0; bit--) {
            uint8_t m = (uint8_t)(1u << bit);
            if (!(common[b] & m)) continue;
            mask[b] |= m;
            spare[b] &= (uint8_t)~m;
            left--;
        }
    }
    spare_tag(spare + size, c->extra_tag_bytes, tag_bits - in_payload);
    c->tag_mask = in_payload ? mask : NULL;
    c->tag_mask_bits = in_payload;
    c->common_spare = common;
    c->ntags = tags;
    uint32_t all = ncommon + c->extra_tag_bytes * 8;
    /* an extra value has a number of 32 bits, so only the lowest common bits take part */
    uint8_t *first = spare_bytes(e, size), *rest = spare_bytes(e, size);
    for (uint32_t b = 0, used = 0; b < size * 8 && used < 32; b++) {
        uint8_t m = (uint8_t)(1u << (b % 8));
        if (!(common[b / 8] & m)) continue;
        (mask[b / 8] & m ? first : rest)[b / 8] |= m;
        used++;
    }
    c->xi_first = first;
    c->xi_rest = rest;
    return finish_enum(out, size + c->extra_tag_bytes, align, all >= 32 ? XI_MAX : ((uint64_t)1 << all) - tags, spare);
}

/* `args` replace the parameters of d; `sig` describes what remains in them. NULL args: d as its own code sees it. */
static bool enum_layout(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtGenericSig *sig, Entry *n) {
    RtEnumLayout *c = &n->cases;
    RtLayout *out = &n->layout, *ps = ARENA_ALLOC_N(e->arena, RtLayout, d->ncases ? d->ncases : 1u);
    RtLayout *owns = ARENA_ALLOC_N(e->arena, RtLayout, d->ncases ? d->ncases : 1u);
    uint32_t *order = ARENA_ALLOC_N(e->arena, uint32_t, d->ncases ? d->ncases : 1u);
    bool *stored = ARENA_ALLOC_N(e->arena, bool, d->ncases ? d->ncases : 1u);
    bool pod = true, takable = true, buffer = false, addressable = d->addressable, dependent = false, fixed = true;
    for (size_t i = 0; i < d->ncases; i++) {
        const RtCase *k = &d->cases[i];
        if (!k->payload) continue;
        RtLayout *own = &owns[c->npayload], *p = &ps[c->npayload];
        if (k->indirect) {      /* a box; the value in it may contain this enum, so its layout is not asked for */
            words(e, own, 1, SPARE_REF, XI_MAX, false);
            own->xi_type = rt_type_of_decl(e, d);
        } else if (!type_layout(e, k->payload, &d->sig, own)) {
            return false;
        }
        /* a payload without a size, whatever the arguments are, makes an empty case */
        if (own->fixed && !own->size) continue;
        if (!args || k->indirect) {
            *p = *own;
        } else {
            const RtType *t = rt_part_type(e, d, args, k->payload);
            if (!t || !type_layout(e, t, sig, p)) return false;
        }
        dependent |= !own->fixed;
        fixed &= p->fixed;
        pod &= p->pod;
        takable &= p->bitwise_takable;
        buffer |= p->has_buffer;
        addressable |= p->addressable;
        stored[i] = true;
        c->npayload++;
    }
    c->nempty = d->ncases - c->npayload;
    uint32_t payloads = 0, empties = (uint32_t)c->npayload;
    for (size_t i = 0; i < d->ncases; i++) order[i] = stored[i] ? payloads++ : empties++;
    c->order = order;
    if (!fixed) return unknown(out);
    if (c->npayload == 0) {
        c->strategy = d->ncases ? RT_ENUM_TAG_ONLY : RT_ENUM_EMPTY;
        if (!tag_only(e, d->ncases, out)) return false;
    } else if (c->npayload == 1) {
        c->strategy = RT_ENUM_SINGLE_PAYLOAD;
        c->payload_size = ps[0].size;
        if (!single_payload(e, &ps[0], c, out)) return false;
    } else {
        c->strategy = RT_ENUM_MULTI_PAYLOAD;
        if (!multi_payload(e, ps, dependent ? NULL : owns, c->npayload, c, out)) return false;
    }
    out->pod = pod;
    out->bitwise_takable = takable;
    out->has_buffer = buffer;
    out->addressable = addressable;
    return true;
}

/* ---- Declarations ---- */

static bool part_layout(RtEmit *e, const RtDecl *d, size_t i, const RtType *const *args, const RtGenericSig *sig, RtLayout *out) {
    const RtField *f = &d->fields[i];
    const RtType *t = rt_part_type(e, d, args, f->type);
    return t && field_layout(e, f, t, args && d->sig.ndepths ? sig : &d->sig, out);
}

static bool struct_layout(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtGenericSig *sig, RtLayout *out) {
    RtLayout *fs = ARENA_ALLOC_N(e->arena, RtLayout, d->nfields ? d->nfields : 1u);
    for (size_t i = 0; i < d->nfields; i++)
        if (!part_layout(e, d, i, args, sig, &fs[i])) return false;
    if (!aggregate(e, fs, d->nfields, out)) return false;
    if (d->min_align && out->fixed && d->min_align > out->align) {
        out->align = d->min_align;
        if (out->size) out->stride = round_up(out->size, out->align);
    }
    out->addressable |= d->addressable;
    return true;
}

/* Measured. Memory whose type is not told to the code around it: no value of it is free, and it is always `addressable`. One
 * that moves as what it is like is destroyed as that too, whether it has a deinit or not; any other one is only bytes. */
static bool raw_layout(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtGenericSig *sig, RtLayout *out) {
    RtLayout like = {.fixed = true, .size = d->raw_size, .align = d->raw_align, .pod = true, .bitwise_takable = true};
    uint64_t size = d->raw_size;
    if (d->raw_like) {
        const RtType *t = rt_part_type(e, d, args, d->raw_like);
        if (!t || !type_layout(e, t, args ? sig : &d->sig, &like)) return false;
        if (!like.fixed) return unknown(out);
        size = d->raw_count == 1 ? like.size : (uint64_t)like.stride * d->raw_count;
    }
    if (!like.align || (like.align & (like.align - 1u)) || size > UINT32_MAX / 2u)
        return rt_refuse(e, "the raw memory of %s", d->name);
    *out = (RtLayout){.fixed = true, .size = (uint32_t)size, .align = like.align,
                      .stride = size ? round_up((uint32_t)size, like.align) : 1u,
                      .pod = d->raw_moves ? like.pod : !d->has_deinit,
                      .bitwise_takable = !d->raw_moves || like.bitwise_takable, .spare = spare_bytes(e, (uint32_t)size),
                      .addressable = true};
    return true;
}

const RtLayout *rt_field_layout_in(RtEmit *e, const RtDecl *d, size_t i, const RtType *const *args, const RtGenericSig *sig) {
    RtLayout *l = ARENA_ALLOC(e->arena, RtLayout);
    return part_layout(e, d, i, args, sig, l) ? l : NULL;
}

/* Where the fields are, also if the size of the whole is said by somebody else. */
const uint32_t *rt_field_offsets(RtEmit *e, const RtDecl *d) {
    if (d->layout.c_record) return d->layout.offsets;
    RtLayout l;
    return struct_layout(e, d, NULL, &d->sig, &l) && l.fixed ? l.offsets : NULL;
}

const RtLayout *rt_field_layout(RtEmit *e, const RtDecl *d, size_t i) { return rt_field_layout_in(e, d, i, NULL, NULL); }

static bool known_layout(RtEmit *e, const RtDecl *d, RtLayout *out) {
    const RtKnownLayout *k = &d->layout;
    *out = (RtLayout){ .fixed = true, .size = k->size, .stride = k->size ? round_up(k->size, k->align) : 1u,
                       .align = k->align, .xi = k->xi, .pod = k->pod, .bitwise_takable = k->bitwise_takable,
                       .spare = k->spare ? k->spare : spare_bytes(e, k->size), .xi_offset = k->xi_offset, .xi_type = k->xi_type, .offsets = k->offsets,
                       .addressable = d->addressable };
    return true;
}

/* `struct S<T> { var x: S<[T]>? }` has no end. A type nested in its own arguments gets smaller with each step, however deep it
 * is; that one declaration comes back larger is no proof yet, that it does so again and again is. */
static bool grows_without_end(const Computing *here) {
    enum { AGAIN = 24 };
    uint32_t again = 0;
    for (const Computing *c = here->outer; c && again < AGAIN; c = c->outer) again += c->decl == here->decl && c->name && c->name <= here->name;
    return again == AGAIN;
}

static bool compute(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtGenericSig *sig, Entry *n) {
    if (n->state == L_READY) return true;
    if (n->state == L_REFUSED) return rt_refuse(e, "%s", n->why ? n->why : "unknown layout");
    if (n->state == L_BUSY) return rt_refuse(e, "%s contains itself", d->name);
    Cache *cache = (Cache *)e->layout;
    const Computing here = {.decl = d, .name = n->name ? strlen(n->name) : 0, .outer = cache->inner};
    if (n->name && grows_without_end(&here)) return rt_refuse(e, "%s contains itself with ever larger arguments", d->name);
    cache->inner = &here;
    n->state = L_BUSY;
    bool ok;
    if (d->resilient) ok = unknown(&n->layout);
    else if (d->layout.known) ok = known_layout(e, d, &n->layout);
    else if (d->kind == RT_DECL_ENUM) ok = enum_layout(e, d, args, sig, n);
    else if (d->raw_layout) ok = raw_layout(e, d, args, sig, &n->layout);
    else if (d->kind == RT_DECL_STRUCT) ok = struct_layout(e, d, args, sig, &n->layout);
    else ok = rt_refuse(e, "layout of %s", d->name);
    if (d->has_deinit && !d->raw_layout) n->layout.pod = false;
    cache->inner = here.outer;
    n->state = ok ? L_READY : L_REFUSED;
    if (!ok) n->why = e->error;
    return ok;
}

/* A struct or enum with its arguments. */
static bool nominal_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig, const Entry **out) {
    Entry *n;
    /* a known size does not depend on the arguments */
    if (!t->nargs || t->decl->layout.known || t->decl->resilient) {
        n = lookup(e, t->decl, NULL, NULL);
    } else {
        const RtType *const *args = held_args(e, t->decl, t->args, t->nargs);
        if (!args) return false;
        if (args != t->args) {
            RtType *held = ARENA_ALLOC(e->arena, RtType);
            *held = *t;
            held->args = args;
            t = held;
        }
        const char *name = rt_type_key(e, t);
        if (!name) return false;
        n = lookup(e, NULL, name, sig);
    }
    *out = n;
    if (!compute(e, t->decl, t->nargs ? t->args : NULL, sig, n)) return false;
    if (n->layout.xi && !n->layout.xi_type) n->layout.xi_type = t;
    return true;
}

const RtLayout *rt_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig) {
    if (t->kind == RT_TY_NOMINAL && !is_class(t)) {
        const Entry *n;
        return nominal_layout(e, t, sig, &n) ? &n->layout : NULL;
    }
    RtLayout *l = ARENA_ALLOC(e->arena, RtLayout);
    return type_layout(e, t, sig, l) ? l : NULL;
}

static Entry *decl_entry(RtEmit *e, const RtDecl *d) {
    Entry *n = lookup(e, d, NULL, NULL);
    if (!compute(e, d, NULL, &d->sig, n)) return NULL;
    if (n->layout.xi && !n->layout.xi_type) n->layout.xi_type = rt_type_of_decl(e, d);
    return n;
}

const RtLayout *rt_decl_layout(RtEmit *e, const RtDecl *d) {
    const Entry *n = decl_entry(e, d);
    return n ? &n->layout : NULL;
}

const RtEnumLayout *rt_enum_layout(RtEmit *e, const RtDecl *d) {
    const Entry *n = decl_entry(e, d);
    return n ? &n->cases : NULL;
}

const RtEnumLayout *rt_enum_type_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig) {
    const Entry *n;
    return nominal_layout(e, t, sig, &n) ? &n->cases : NULL;
}
