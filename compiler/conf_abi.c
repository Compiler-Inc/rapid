/*
 * conf_abi.c - the calling convention of Swift functions. The rules are in conf_abi.h.
 */
#include "conf_abi.h"

#include <string.h>

/* ---- Lists in the arena ---- */

#define GROW(e, list, count, cap) \
    ((count) < (cap) || ((list) = grow((e), (list), (count), &(cap), sizeof(*(list)))) != NULL)

static void *grow(RtEmit *e, const void *old, size_t count, size_t *cap, size_t size) {
    size_t n = *cap ? *cap * 2u : 8u;
    void *p = arena_alloc(e->arena, n * size, 16);
    if (!p) { rt_refuse(e, "out of memory"); return NULL; }
    if (count) memcpy(p, old, count * size);
    *cap = n;
    return p;
}

static uint32_t align_to(uint32_t x, uint32_t a) { return a > 1 ? (x + a - 1u) / a * a : x; }

/* ---- Types ---- */

static bool same_text(const char *a, const char *b) { return a == b || (a && b && strcmp(a, b) == 0); }

static bool same_types(const RtType *const *a, const RtType *const *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!conf_same_type(a[i], b[i])) return false;
    return true;
}

bool conf_same_type(const RtType *a, const RtType *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
    case RT_TY_NOMINAL:
    case RT_TY_OPAQUE:
        return a->decl == b->decl && a->ordinal == b->ordinal && a->nargs == b->nargs &&
               same_types(a->args, b->args, a->nargs);
    case RT_TY_PARAM: return a->depth == b->depth && a->index == b->index;
    case RT_TY_BUILTIN: return same_text(a->name, b->name);
    case RT_TY_ASSOC:
        return a->proto == b->proto && same_text(a->name, b->name) && conf_same_type(a->result, b->result);
    case RT_TY_METATYPE:
    case RT_TY_EXIST_METATYPE: return conf_same_type(a->result, b->result);
    case RT_TY_TUPLE:
    case RT_TY_FUNC:
        if (a->nelems != b->nelems) return false;
        for (size_t i = 0; i < a->nelems; i++) {
            const RtElem *x = &a->elems[i], *y = &b->elems[i];
            if (!conf_same_type(x->type, y->type) || x->ownership != y->ownership || x->variadic != y->variadic)
                return false;
        }
        return a->kind == RT_TY_TUPLE ||
               (conf_same_type(a->result, b->result) && conf_same_type(a->error, b->error) &&
                a->convention == b->convention && a->throws == b->throws && a->async == b->async &&
                a->isolation == b->isolation);
    case RT_TY_EXISTENTIAL:
        if (a->nprotos != b->nprotos || a->any_object != b->any_object || a->nconstraints != b->nconstraints ||
            !conf_same_type(a->superclass, b->superclass)) return false;
        for (size_t i = 0; i < a->nprotos; i++) {
            bool found = false;
            for (size_t k = 0; k < b->nprotos; k++) found = found || a->protos[i] == b->protos[k];
            if (!found) return false;
        }
        for (size_t i = 0; i < a->nconstraints; i++)
            if (a->constraints[i].kind != b->constraints[i].kind || a->constraints[i].proto != b->constraints[i].proto ||
                !conf_same_type(a->constraints[i].subject, b->constraints[i].subject) ||
                !conf_same_type(a->constraints[i].type, b->constraints[i].type)) return false;
        return true;
    default: return false;      /* not described here: treated as different */
    }
    return false;
}

static size_t param_count(const RtGenericSig *sig) {
    size_t n = 0;
    for (size_t i = 0; sig && i < sig->ndepths; i++) n += sig->params_per_depth[i];
    return n;
}

static bool param_ordinal(const RtGenericSig *sig, const RtType *t, size_t *out) {
    size_t n = t->index;
    if (!sig || t->depth >= sig->ndepths || t->index >= sig->params_per_depth[t->depth]) return false;
    for (size_t i = 0; i < t->depth; i++) n += sig->params_per_depth[i];
    *out = n;
    return true;
}

typedef const RtType *(*Replace)(const RtType *t, const void *context);
static const RtType *reference(const RtType *t, const void *context);

/* `t` with every parameter and associated type replaced. The same type if nothing in it changes. */
static const RtType *map_type(RtEmit *e, const RtType *t, Replace replace, const void *context) {
    if (!t || t->kind == RT_TY_BUILTIN) return t;
    if (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC) {
        const RtType *other = replace(t, context);
        /* A member of a reference stays a member. */
        if (other != t || t->kind == RT_TY_PARAM || replace == reference) return other;
    }
    RtType n = *t;
    bool changed = false;
#define SUB(x) do { const RtType *s_ = map_type(e, (x), replace, context); \
                    changed = changed || s_ != (x); (x) = s_; } while (0)
    if (t->nargs) {
        const RtType **copy = ARENA_ALLOC_N(e->arena, const RtType *, t->nargs);
        for (size_t i = 0; i < t->nargs; i++) { copy[i] = t->args[i]; SUB(copy[i]); }
        n.args = copy;
    }
    if (t->nelems) {
        RtElem *copy = ARENA_ALLOC_N(e->arena, RtElem, t->nelems);
        for (size_t i = 0; i < t->nelems; i++) { copy[i] = t->elems[i]; SUB(copy[i].type); }
        n.elems = copy;
    }
    SUB(n.result);
    SUB(n.error);
    SUB(n.global_actor);
    SUB(n.superclass);
    if (t->nconstraints) {      /* the subject is about the existential's own Self */
        RtRequirement *copy = ARENA_ALLOC_N(e->arena, RtRequirement, t->nconstraints);
        for (size_t i = 0; i < t->nconstraints; i++) { copy[i] = t->constraints[i]; SUB(copy[i].type); }
        n.constraints = copy;
    }
#undef SUB
    if (!changed) return t;
    RtType *out = ARENA_ALLOC(e->arena, RtType);
    *out = n;
    return out;
}

typedef struct { const RtGenericSig *sig; const RtType *const *args; size_t nargs; } Arguments;

static const RtType *argument(const RtType *t, const void *context) {
    const Arguments *a = context;
    size_t i;
    return t->kind == RT_TY_PARAM && param_ordinal(a->sig, t, &i) && i < a->nargs && a->args[i] ? a->args[i] : t;
}

const RtType *conf_substitute(RtEmit *e, const RtType *t, const RtGenericSig *sig, const RtType *const *args,
                              size_t nargs) {
    Arguments a = { sig, args, nargs };
    return nargs ? map_type(e, t, argument, &a) : t;
}

bool conf_has_table(const RtDecl *p) { return !p->is_marker && p->origin != RT_ORIGIN_OBJC && !p->is_objc; }

bool conf_proto_class_bound(const RtDecl *p) {
    if (p->class_bound || p->is_objc || p->origin == RT_ORIGIN_OBJC) return true;
    for (size_t i = 0; i < p->ninherited; i++)
        if (conf_proto_class_bound(p->inherited[i])) return true;
    return false;
}

static bool says_class(const RtRequirement *r) {
    return r->kind == RT_REQ_ANY_OBJECT || r->kind == RT_REQ_SUPERCLASS ||
           (r->kind == RT_REQ_CONFORMS && conf_proto_class_bound(r->proto));
}

static bool says_equal(const RtRequirement *r) { return r->kind == RT_REQ_SAME_TYPE; }

/* `subject`, written in a protocol, is `t` when Self is `self`. */
static bool stands_for(const RtType *subject, const RtType *self, const RtType *t) {
    if (subject->kind == RT_TY_PARAM) return conf_same_type(self, t);
    return subject->kind == RT_TY_ASSOC && t->kind == RT_TY_ASSOC && same_text(subject->name, t->name) &&
           stands_for(subject->result, self, t->result);
}

typedef bool (*Says)(const RtRequirement *r);

static const RtRequirement *protocol_says(const RtDecl *p, const RtType *self, const RtType *t, Says says) {
    const RtRequirement *found = NULL;
    for (size_t i = 0; i < p->sig.nreqs; i++)
        if (says(&p->sig.reqs[i]) && stands_for(p->sig.reqs[i].subject, self, t)) return &p->sig.reqs[i];
    for (size_t i = 0; i < p->ninherited && !found; i++) found = protocol_says(p->inherited[i], self, t, says);
    return found;
}

/* The requirement on `t` that the signature or a protocol in it makes. `self` is what Self means in it. */
static const RtRequirement *find_requirement(const RtType *t, const ConfSignature *s, Says says, const RtType **self) {
    *self = NULL;
    for (int list = 0; list < 2; list++) {
        const RtRequirement *r = list ? s->also : s->sig ? s->sig->reqs : NULL;
        size_t n = list ? s->nalso : s->sig ? s->sig->nreqs : 0;
        for (size_t i = 0; i < n; i++) if (says(&r[i]) && conf_same_type(r[i].subject, t)) return &r[i];
        for (size_t i = 0; i < n && t->kind == RT_TY_ASSOC; i++) {
            if (r[i].kind != RT_REQ_CONFORMS) continue;
            const RtRequirement *found = protocol_says(r[i].proto, r[i].subject, t, says);
            if (found) { *self = r[i].subject; return found; }
        }
    }
    if (t->kind != RT_TY_ASSOC || !t->proto) return NULL;
    *self = t->result;
    return protocol_says(t->proto, t->result, t, says);
}

bool conf_is_class_bound(const RtType *t, const ConfSignature *s) {
    const RtType *self;
    return (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC) && find_requirement(t, s, says_class, &self);
}

/* A parameter that the signature makes equal to another type is that type. */
static const RtType *same_type_as(RtEmit *e, const RtType *t, const ConfSignature *s) {
    static const unsigned kOne = 1;
    static const RtGenericSig kSelf = { .params_per_depth = &kOne, .ndepths = 1 };
    for (int round = 0; round < 64 && (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC); round++) {
        const RtType *self;
        const RtRequirement *r = find_requirement(t, s, says_equal, &self);
        if (!r) break;
        t = self ? conf_substitute(e, r->type, &kSelf, &self, 1) : r->type;
    }
    return t;
}

typedef struct { RtEmit *e; const ConfSignature *s; } Within;

static const RtType *same_type(const RtType *t, const void *context) {
    const Within *w = context;
    return same_type_as(w->e, t, w->s);
}

void conf_resolve(RtEmit *e, ConfSignature *s) {
    if (!s->nalso && !(s->sig && s->sig->nreqs)) return;
    const ConfSignature by = *s;
    const Within w = { e, &by };
    RtElem *p = ARENA_ALLOC_N(e->arena, RtElem, s->nparams + 1u);
    for (size_t i = 0; i < s->nparams; i++) {
        p[i] = s->params[i];
        p[i].type = map_type(e, p[i].type, same_type, &w);
    }
    s->params = p;
    s->result = map_type(e, s->result, same_type, &w);
    s->yields = map_type(e, s->yields, same_type, &w);
    s->error = map_type(e, s->error, same_type, &w);
}

bool conf_native_class(const RtType *t) {
    if (!t || t->kind != RT_TY_NOMINAL || t->decl->kind != RT_DECL_CLASS) return false;
    const RtDecl *d = t->decl;
    while (d->superclass && d->superclass->kind == RT_TY_NOMINAL) d = d->superclass->decl;
    return d->origin != RT_ORIGIN_OBJC;
}

bool conf_thin_metatype(const RtType *t) {
    switch (t->kind) {
    case RT_TY_NOMINAL: return t->decl->kind == RT_DECL_STRUCT || t->decl->kind == RT_DECL_ENUM;
    case RT_TY_TUPLE:
    case RT_TY_FUNC:
    case RT_TY_BUILTIN: return true;
    default: return false;
    }
}

/* ---- Units ---- */

/* `opaque` bytes merge with neighbours in the same word, floating point does not. */
typedef struct { uint32_t begin, end; bool fp, whole; } Range;  /* whole: a 16-byte integer */

typedef struct {
    RtEmit *e;
    const ConfSignature *s;
    Range *at;
    size_t count, cap;
    bool address_only;
    bool failed;
} Walk;

static void add_part(Walk *w, uint32_t begin, uint32_t end, bool fp, bool whole) {
    if (begin == end || w->failed) return;
    if (!GROW(w->e, w->at, w->count, w->cap)) { w->failed = true; return; }
    w->at[w->count++] = (Range){ begin, end, fp, whole };
}

static void add_range(Walk *w, uint32_t begin, uint32_t end, bool fp) { add_part(w, begin, end, fp, false); }

static void walk_fail(Walk *w, const char *what, const char *name) {
    rt_refuse(w->e, "calling convention: %s%s%s", what, name ? " " : "", name ? name : "");
    w->failed = true;
}

/* A type that is described by its layout only. The layout does not say which bytes are floating point, so the frozen
 * types that have some are listed. */
static bool known_floats(const RtDecl *d, uint32_t *size, uint32_t *count) {
    static const struct { const char *module, *name; uint8_t size, count; } kFloats[] = {
        { "Swift", "Double", 8, 1 },         { "Swift", "Float", 4, 1 },
        { "Swift", "Float16", 2, 1 },        { "CoreGraphics", "CGFloat", 8, 1 },
        { "CoreFoundation", "CGFloat", 8, 1 }, { "__C", "CGPoint", 8, 2 },
        { "__C", "CGSize", 8, 2 },           { "__C", "CGVector", 8, 2 },
        { "__C", "CGRect", 8, 4 },           { "__C", "CGAffineTransform", 8, 6 },
    };
    if (!d->parent || d->parent->kind != RT_DECL_MODULE) return false;
    for (size_t i = 0; i < sizeof(kFloats) / sizeof(kFloats[0]); i++) {
        if (strcmp(d->name, kFloats[i].name) != 0 || strcmp(d->parent->name, kFloats[i].module) != 0) continue;
        *size = kFloats[i].size;
        *count = kFloats[i].count;
        return true;
    }
    return false;
}

static void walk_type(Walk *w, const RtType *t, uint32_t at, bool opaque);

static void walk_known(Walk *w, const RtDecl *d, uint32_t at) {
    uint32_t size, count;
    if (known_floats(d, &size, &count)) {
        for (uint32_t i = 0; i < count; i++) add_range(w, at + i * size, at + (i + 1u) * size, true);
        return;
    }
    /* Only the standard library's own scalars are known to be integers without looking inside. */
    bool swift = d->parent && d->parent->kind == RT_DECL_MODULE && strcmp(d->parent->name, "Swift") == 0;
    if (!swift && d->layout.xi_kind == RT_XI_NONE && d->layout.size) {
        walk_fail(w, "the fields of a type are not described:", d->name);
        return;
    }
    if (!d->layout.bitwise_takable) { w->address_only = true; return; }
    add_part(w, at, at + d->layout.size, false, d->layout.size == 16 && d->layout.align == 16);
}

static const RtType *reference(const RtType *t, const void *context) {
    static const RtType kObject = { .kind = RT_TY_BUILTIN, .name = "Bo" };
    return conf_is_class_bound(t, context) ? &kObject : t;
}

/* The layout in the signature `s`, which may know more about a parameter than its own requirements say. */
static const RtLayout *layout_in(RtEmit *e, const RtType *t, const ConfSignature *s) {
    return rt_layout(e, map_type(e, t, reference, s), s->sig);
}

static const RtLayout *walk_layout(Walk *w, const RtType *t) {
    const RtLayout *l = layout_in(w->e, t, w->s);
    if (!l) { rt_refuse(w->e, "calling convention: no layout"); w->failed = true; return NULL; }
    if (!l->fixed) { w->address_only = true; return NULL; }
    return l;
}

/* The type of a field or payload of `t`. */
static const RtType *member_type(Walk *w, const RtType *t, const RtType *field) {
    return conf_substitute(w->e, field, &t->decl->sig, t->args, t->nargs);
}

static void walk_struct(Walk *w, const RtType *t, uint32_t at) {
    const RtDecl *d = t->decl;
    /* First what makes it address-only: then the layout may be unknown. */
    for (size_t i = 0; i < d->nfields && !w->address_only && !w->failed; i++) {
        const RtField *f = &d->fields[i];
        if (f->ref == RT_REF_WEAK) { w->address_only = true; return; }
        if (f->ref == RT_REF_UNOWNED) {
            const RtType *c = member_type(w, t, f->type);
            if (c->kind == RT_TY_NOMINAL && c->decl->kind == RT_DECL_ENUM && c->nargs == 1) c = c->args[0];
            if (!conf_native_class(c)) { w->address_only = true; return; }
        } else {
            Walk probe = { .e = w->e, .s = w->s };
            walk_type(&probe, member_type(w, t, f->type), 0, false);
            if (probe.failed) { w->failed = true; return; }
            w->address_only = probe.address_only;
        }
    }
    if (w->address_only || w->failed || !d->nfields) return;
    const RtLayout *l = walk_layout(w, t);
    if (!l) return;
    for (size_t i = 0; i < d->nfields && !w->failed; i++) {
        if (d->fields[i].ref == RT_REF_UNOWNED) add_range(w, at + l->offsets[i], at + l->offsets[i] + 8u, false);
        else walk_type(w, member_type(w, t, d->fields[i].type), at + l->offsets[i], false);
    }
}

static void walk_enum(Walk *w, const RtType *t, uint32_t at) {
    const RtDecl *d = t->decl;
    if (!d->ncases) return;
    if (d->ncases == 1) {       /* nothing but its payload */
        const RtCase *c = &d->cases[0];
        if (!c->payload) return;
        if (c->indirect) add_range(w, at, at + 8u, false);
        else walk_type(w, member_type(w, t, c->payload), at, false);
        return;
    }
    for (size_t i = 0; i < d->ncases; i++) {
        const RtCase *c = &d->cases[i];
        if (!c->payload || c->indirect) continue;
        Walk probe = { .e = w->e, .s = w->s };
        walk_type(&probe, member_type(w, t, c->payload), 0, false);
        if (probe.failed) { w->failed = true; return; }
        if (probe.address_only) { w->address_only = true; return; }
    }
    const RtLayout *l = walk_layout(w, t);
    if (l) add_range(w, at, at + l->size, false);
}

static void walk_tuple(Walk *w, const RtType *t, uint32_t at, bool opaque) {
    const RtLayout *l = NULL;
    for (size_t i = 0; i < t->nelems && !w->address_only && !w->failed; i++) {
        Walk probe = { .e = w->e, .s = w->s };
        walk_type(&probe, t->elems[i].type, 0, opaque);
        w->failed = probe.failed;
        w->address_only = probe.address_only;
    }
    if (w->address_only || w->failed || !t->nelems || !(l = walk_layout(w, t))) return;
    for (size_t i = 0; i < t->nelems && !w->failed; i++)
        walk_type(w, t->elems[i].type, at + l->offsets[i], opaque);
}

static uint32_t digits(const char **p) {
    uint32_t n = 0;
    while (**p >= '0' && **p <= '9' && n < 100000u) n = n * 10u + (uint32_t)(*(*p)++ - '0');
    return n;
}

static void walk_builtin(Walk *w, const RtType *t, uint32_t at) {
    const char *n = t->name, *p;
    if (n && n[0] == 'B') {
        if (n[1] && !n[2] && strchr("oBOpbw", n[1])) { add_range(w, at, at + 8u, false); return; }
        p = n + 2;
        if (n[1] == 'i' || n[1] == 'f') {
            uint32_t bits = digits(&p), size = 1;
            while (size * 8u < bits) size *= 2;
            if (bits && size <= 16 && !strcmp(p, "_")) { add_part(w, at, at + size, n[1] == 'f', size == 16); return; }
        }
        if (n[1] == 'v') {      /* a vector: one register each 16 bytes */
            uint32_t count = digits(&p);
            if (count && *p == '_' && p[1] == 'B' && (p[2] == 'i' || p[2] == 'f')) {
                p += 3;
                uint32_t size = count * digits(&p) / 8u;
                if (size == 8 || (size && size % 16 == 0 && size <= 64)) {
                    for (uint32_t i = 0; i < size; i += 16)
                        add_range(w, at + i, at + i + (size < 16 ? size : 16u), true);
                    return;
                }
            }
        }
    }
    walk_fail(w, "builtin type", n ? n : "?");
}

static size_t table_count(const RtType *t) {
    size_t n = 0;
    for (size_t i = 0; i < t->nprotos; i++) n += conf_has_table(t->protos[i]);
    return n;
}

static bool exists_error(const RtType *t) { return t->nprotos == 1 && t->protos[0]->is_error && !t->superclass; }

static bool exists_class_bound(const RtType *t) {
    if (t->any_object || t->superclass) return true;
    for (size_t i = 0; i < t->nprotos; i++)
        if (conf_proto_class_bound(t->protos[i])) return true;
    return false;
}

/* Adds the parts of a value at `at`, or says that it is address-only. */
static void walk_type(Walk *w, const RtType *t, uint32_t at, bool opaque) {
    if (w->address_only || w->failed) return;
    if (!t) { walk_fail(w, "missing type", NULL); return; }
    t = same_type_as(w->e, t, w->s);
    switch (t->kind) {
    case RT_TY_PARAM:
    case RT_TY_ASSOC:
        if (conf_is_class_bound(t, w->s)) add_range(w, at, at + 8u, false);
        else w->address_only = true;
        return;
    case RT_TY_NOMINAL:
        if (t->decl->kind == RT_DECL_CLASS) { add_range(w, at, at + 8u, false); return; }
        if (t->decl->resilient) { w->address_only = true; return; }
        if (t->decl->layout.known && !t->decl->nfields && !t->decl->ncases) walk_known(w, t->decl, at);
        else if (t->decl->kind == RT_DECL_STRUCT) walk_struct(w, t, at);
        else if (t->decl->kind == RT_DECL_ENUM) walk_enum(w, t, at);
        else walk_fail(w, "not a type:", t->decl->name);
        return;
    case RT_TY_TUPLE: walk_tuple(w, t, at, opaque); return;
    case RT_TY_FUNC: add_range(w, at, at + (t->convention == RT_FN_THICK ? 16u : 8u), false); return;
    case RT_TY_EXISTENTIAL:
        if (exists_error(t)) add_range(w, at, at + 8u, false);
        else if (exists_class_bound(t)) add_range(w, at, at + 8u + 8u * (uint32_t)table_count(t), false);
        else w->address_only = true;
        return;
    case RT_TY_METATYPE:
        if (opaque || !conf_thin_metatype(t->result)) add_range(w, at, at + 8u, false);
        return;
    case RT_TY_EXIST_METATYPE: {
        size_t n = t->result->kind == RT_TY_EXISTENTIAL ? table_count(t->result) : 0;
        add_range(w, at, at + 8u + 8u * (uint32_t)n, false);
        return;
    }
    case RT_TY_BUILTIN: walk_builtin(w, t, at); return;
    case RT_TY_OPAQUE: walk_fail(w, "opaque result type", t->decl ? t->decl->name : NULL); return;
    default: walk_fail(w, "a parameter pack or another kind of type", NULL); return;
    }
}

/* The bytes of one word that travel together. */
static bool make_units(Walk *w, ConfUnit **out, size_t *count) {
    ConfUnit *units = NULL;
    size_t n = 0, cap = 0;
    for (size_t i = 0; i < w->count;) {
        uint32_t begin = w->at[i].begin, end = w->at[i].end;
        bool fp = w->at[i].fp, whole = w->at[i].whole;
        i++;
        if (fp || whole) {
            if (!GROW(w->e, units, n, cap)) return false;
            units[n++] = (ConfUnit){ begin, end - begin, begin, end, fp };
            continue;
        }
        /* A gap inside a word belongs to the unit, a gap between words does not. */
        while (i < w->count && !w->at[i].fp && !w->at[i].whole &&
               ((end - 1u) / 8u == w->at[i].begin / 8u || end == w->at[i].begin)) end = w->at[i++].end;
        while (begin < end) {
            uint32_t stop = begin / 8u * 8u + 8u, size = 1;
            if (stop > end) stop = end;
            while (begin / size != (stop - 1u) / size) size *= 2;
            if (!GROW(w->e, units, n, cap)) return false;
            units[n++] = (ConfUnit){ begin / size * size, size, begin, stop, false };
            begin = stop;
        }
    }
    *out = units;
    *count = n;
    return true;
}

static bool classify(RtEmit *e, const ConfSignature *s, const RtType *t, bool opaque, ConfRepr *repr, ConfUnit **units,
                     size_t *n) {
    Walk w = { .e = e, .s = s };
    *units = NULL;
    *n = 0;
    walk_type(&w, t, 0, opaque);
    if (w.failed) return false;
    *repr = w.address_only ? CONF_REPR_ADDRESS_ONLY : w.count ? CONF_REPR_LOADABLE : CONF_REPR_EMPTY;
    return w.address_only || make_units(&w, units, n);
}

bool conf_repr(RtEmit *e, const RtType *t, const ConfSignature *s, bool opaque, ConfRepr *out) {
    ConfUnit *units;
    size_t n;
    return classify(e, s, t, opaque, out, &units, &n);
}

bool conf_units(RtEmit *e, const RtType *t, const ConfSignature *s, bool opaque, ConfUnit **units, size_t *n) {
    ConfRepr r;
    return classify(e, s, t, opaque, &r, units, n) && r != CONF_REPR_ADDRESS_ONLY;
}

/* ---- Assigning places ---- */

typedef struct {
    RtEmit *e;
    const ConfSignature *s;
    ConfAbi *abi;
    unsigned x, d;
    uint32_t stack;
} Assign;

static const ConfUnit kPointer = { 0, 8, 0, 8, false };

static ConfPlace place_unit(Assign *a, ConfUnit u) {
    ConfPlace p = { .unit = u, .where = CONF_ON_STACK };
    if (u.fp) {
        if (a->d < 8) { p.where = CONF_IN_D; p.reg = (uint8_t)a->d++; return p; }
    } else if (u.size == 16) {
        unsigned even = (a->x + 1u) & ~1u;
        a->x = even < 8 ? even + 2 : 8;
        if (even < 8) { p.where = CONF_IN_X; p.reg = (uint8_t)even; return p; }
    } else if (a->x < 8) {
        p.where = CONF_IN_X;
        p.reg = (uint8_t)a->x++;
        return p;
    }
    a->stack = align_to(a->stack, u.size);
    p.stack = a->stack;
    a->stack += u.size;
    return p;
}

/* A 16-byte integer counts as two registers. */
static size_t registers(const ConfUnit *u, size_t n) {
    size_t r = n;
    for (size_t i = 0; i < n; i++) r += !u[i].fp && u[i].size == 16;
    return r;
}

static bool one_place(Assign *a, ConfSlot *slot, ConfPlace p) {
    slot->places = ARENA_ALLOC(a->e->arena, ConfPlace);
    slot->places[0] = p;
    slot->nplaces = 1;
    return true;
}

static const RtType *variadic_type(RtEmit *e, const RtElem *p) {
    if (!p->variadic) return p->type;
    /* The value is an array: one reference that is managed like its buffer. */
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    t->kind = RT_TY_BUILTIN;
    t->name = "BB";
    return t;
}

typedef struct {
    ConfSlot *at;
    size_t count, cap;
} Slots;

static ConfSlot *new_slot(RtEmit *e, Slots *l) {
    if (!GROW(e, l->at, l->count, l->cap)) return NULL;
    ConfSlot *s = &l->at[l->count++];
    memset(s, 0, sizeof(*s));
    return s;
}

/* The leaves of a parameter or result. */
static bool add_leaves(RtEmit *e, const ConfSignature *s, Slots *l, const RtType *t, bool opaque, bool owned,
                       bool is_inout) {
    t = same_type_as(e, t, s);
    if (t->kind == RT_TY_TUPLE && !opaque && !is_inout) {
        for (size_t i = 0; i < t->nelems; i++)
            if (!add_leaves(e, s, l, t->elems[i].type, false, owned, false)) return false;
        return true;
    }
    ConfSlot *slot = new_slot(e, l);
    if (!slot) return false;
    slot->type = t;
    slot->opaque = opaque;
    slot->owned = owned;
    slot->is_inout = is_inout;
    return true;
}

/* Everything but the places. */
static bool classify_slot(RtEmit *e, const ConfSignature *s, ConfSlot *slot, ConfUnit **units, size_t *n) {
    ConfRepr r = CONF_REPR_ADDRESS_ONLY;
    *n = 0;
    if (!slot->is_inout && !s->opaque && !classify(e, s, slot->type, slot->opaque, &r, units, n)) return false;
    if (r == CONF_REPR_EMPTY) { slot->passing = CONF_PASS_NOTHING; return true; }
    slot->formal_address = r == CONF_REPR_ADDRESS_ONLY;
    slot->passing = slot->formal_address || registers(*units, *n) > 4 ? CONF_PASS_ADDRESS : CONF_PASS_DIRECT;
    return true;
}

static bool assign_param(Assign *a, ConfSlot *slot) {
    ConfUnit *units;
    size_t n;
    if (!classify_slot(a->e, a->s, slot, &units, &n)) return false;
    if (slot->passing == CONF_PASS_ADDRESS) return one_place(a, slot, place_unit(a, kPointer));
    slot->places = ARENA_ALLOC_N(a->e->arena, ConfPlace, n ? n : 1u);
    for (size_t i = 0; i < n; i++) slot->places[i] = place_unit(a, units[i]);
    slot->nplaces = n;
    return true;
}

/* Size and alignment of a loadable leaf. */
static bool leaf_layout(RtEmit *e, const ConfSignature *s, const ConfSlot *slot, uint32_t *size, uint32_t *align) {
    const RtType *t = slot->type;
    *size = 0;
    *align = 1;
    if (slot->passing == CONF_PASS_NOTHING && t->kind == RT_TY_METATYPE) return true;
    if (t->kind == RT_TY_NOMINAL || t->kind == RT_TY_TUPLE || t->kind == RT_TY_BUILTIN) {
        const RtLayout *l = layout_in(e, t, s);
        if (!l || !l->fixed) return rt_refuse(e, "calling convention: no fixed layout for a result");
        *size = l->size;
        *align = l->align ? l->align : 1;
        return true;
    }
    ConfUnit *u;
    size_t n;
    if (!conf_units(e, t, s, slot->opaque, &u, &n)) return false;
    *size = n ? u[n - 1].offset + u[n - 1].size : 0;
    *align = 8;
    return true;
}

/* Splits all direct results as one tuple. */
static bool assign_results(Assign *a, Slots *l) {
    ConfAbi *abi = a->abi;
    Walk all = { .e = a->e, .s = a->s };
    uint32_t end = 0, align = 1;
    size_t addresses = 0;
    for (size_t i = 0; i < l->count; i++) {
        ConfSlot *slot = &l->at[i];
        ConfUnit *units;
        size_t n;
        if (!classify_slot(a->e, a->s, slot, &units, &n)) return false;
        if (slot->formal_address) { addresses++; continue; }
        uint32_t size, by;
        if (!leaf_layout(a->e, a->s, slot, &size, &by)) return false;
        slot->offset = end = align_to(end, by);
        if (by > align) align = by;
        end += size;
        if (slot->passing != CONF_PASS_NOTHING) slot->passing = CONF_PASS_DIRECT;
        walk_type(&all, slot->type, slot->offset, slot->opaque);
        if (all.failed) return false;
    }
    abi->direct_size = end;
    abi->direct_align = align;
    ConfUnit *units;
    size_t n;
    if (!make_units(&all, &units, &n)) return false;
    ConfPlace x8 = { .unit = kPointer, .where = CONF_IN_X, .reg = 8 };
    if (registers(units, n) > 4) {
        if (a->s->async) return rt_refuse(a->e, "calling convention: a large async result");
        abi->buffered = true;
        abi->buffer = addresses > 1 ? place_unit(a, kPointer) : x8;
    } else {
        Assign ret = { .e = a->e, .s = a->s };
        abi->returned = ARENA_ALLOC_N(a->e->arena, ConfPlace, n ? n : 1u);
        for (size_t i = 0; i < n; i++) abi->returned[i] = place_unit(&ret, units[i]);
        abi->nreturned = n;
    }
    bool only = addresses == 1 && !n && !a->s->async;
    for (size_t i = 0; i < l->count; i++)
        if (l->at[i].formal_address) one_place(a, &l->at[i], only ? x8 : place_unit(a, kPointer));
    return true;
}

/* A coroutine returns its continuation in x0, then each yielded value for itself. */
static bool assign_yields(Assign *a, Slots *l) {
    Assign ret = { .e = a->e, .s = a->s, .x = 1 };
    size_t used = 1;
    for (size_t i = 0; i < l->count; i++) {
        if (!assign_param(&ret, &l->at[i])) return false;
        for (size_t k = 0; k < l->at[i].nplaces; k++) used += registers(&l->at[i].places[k].unit, 1);
    }
    if (used > 4) return rt_refuse(a->e, "calling convention: a coroutine that yields more than three registers");
    return true;
}

/* ---- Generic arguments ---- */

/* What a callee can find in its arguments: metadata of parameters and tables of requirements. */
typedef struct {
    const ConfSignature *s;
    bool *params, *reqs;
    size_t nparams;
    bool used;
} Known;

static void know_type(Known *k, const RtType *t);

static void know_table(Known *k, const RtType *t, const RtDecl *proto) {
    for (size_t i = 0; i < k->s->sig->nreqs; i++) {
        const RtRequirement *r = &k->s->sig->reqs[i];
        if (r->kind == RT_REQ_CONFORMS && r->proto == proto && !k->reqs[i] && conf_same_type(r->subject, t))
            k->reqs[i] = k->used = true;
    }
    for (size_t i = 0; i < proto->ninherited; i++) know_table(k, t, proto->inherited[i]);
}

/* The metadata of a nominal type leads to that of its arguments and to the tables that its declaration requires. */
static void know_nominal(Known *k, const RtType *t, RtEmit *e) {
    const RtGenericSig *sig = &t->decl->sig;
    for (size_t i = 0; i < t->nargs; i++) {
        const RtType *arg = same_type_as(e, t->args[i], k->s);
        if (arg->kind == RT_TY_NOMINAL) know_nominal(k, arg, e);
        else know_type(k, arg);
    }
    for (size_t i = 0; i < sig->nreqs; i++)
        if (sig->reqs[i].kind == RT_REQ_CONFORMS && conf_has_table(sig->reqs[i].proto))
            know_table(k, same_type_as(e, conf_substitute(e, sig->reqs[i].subject, sig, t->args, t->nargs), k->s),
                       sig->reqs[i].proto);
}

static void know_type(Known *k, const RtType *t) {
    size_t i;
    if (t->kind == RT_TY_PARAM && param_ordinal(k->s->sig, t, &i) && !k->params[i]) k->params[i] = k->used = true;
}

static void know_param(Known *k, const ConfSlot *slot, ConfSelf self, RtEmit *e, bool *self_value) {
    const RtType *t = slot->type;
    if (slot->formal_address || slot->passing == CONF_PASS_ADDRESS) {
        if (self == CONF_SELF_NONE || t->kind != RT_TY_NOMINAL) return;
        k->used = false;
        know_nominal(k, t, e);
        *self_value = k->used;
    } else if (t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_CLASS) {
        know_nominal(k, t, e);
    } else if (t->kind == RT_TY_METATYPE && slot->passing == CONF_PASS_DIRECT) {
        const RtType *of = same_type_as(e, t->result, k->s);
        /* The metatype of a parameter may be that of a subclass, so it does not say what the parameter is. */
        if (of->kind == RT_TY_NOMINAL) know_nominal(k, of, e);
    }
}

static const RtType *root_of(const RtType *t) {
    while (t->kind == RT_TY_ASSOC) t = t->result;
    return t;
}

static bool add_generic(Assign *a, size_t *cap, ConfGenericKind kind, const RtType *t, const RtDecl *proto) {
    ConfAbi *abi = a->abi;
    if (!GROW(a->e, abi->generics, abi->ngenerics, *cap)) return false;
    abi->generics[abi->ngenerics++] = (ConfGenericArg){ kind, t, proto, place_unit(a, kPointer) };
    return true;
}

static bool assign_generics(Assign *a, size_t *cap) {
    const ConfSignature *s = a->s;
    const RtGenericSig *sig = s->sig;
    size_t n = param_count(sig);
    if (!n || s->rep == CONF_REP_CLOSURE) return true;
    Known k = { .s = s, .nparams = n };
    k.params = ARENA_ALLOC_N(a->e->arena, bool, n);
    k.reqs = ARENA_ALLOC_N(a->e->arena, bool, sig->nreqs ? sig->nreqs : 1u);
    if (s->rep == CONF_REP_WITNESS) {
        k.params[0] = true;     /* Self and all that its table leads to */
        for (size_t i = 0; i < sig->nreqs; i++) {
            const RtType *root = root_of(sig->reqs[i].subject);
            k.reqs[i] = root->kind == RT_TY_PARAM && !root->depth && !root->index;
        }
    } else {
        bool self_value = false, ignored;
        if (a->abi->self || (s->self_kind != CONF_SELF_NONE && a->abi->nparams))
            know_param(&k, &a->abi->params[a->abi->nparams - 1u], s->self_kind, a->e, &self_value);
        for (size_t i = 0; i < a->abi->nparams - (s->self_kind != CONF_SELF_NONE); i++)
            know_param(&k, &a->abi->params[i], CONF_SELF_NONE, a->e, &ignored);
        if (self_value && !add_generic(a, cap, CONF_G_SELF_VALUE, s->self, NULL)) return false;
    }
    size_t at = 0;
    for (unsigned depth = 0; depth < sig->ndepths; depth++) {
        for (unsigned i = 0; i < sig->params_per_depth[depth]; i++, at++) {
            RtType *t = ARENA_ALLOC(a->e->arena, RtType);
            t->kind = RT_TY_PARAM;
            t->depth = depth;
            t->index = i;
            if (k.params[at] || same_type_as(a->e, t, s) != t) continue;
            if (!add_generic(a, cap, CONF_G_METADATA, t, NULL)) return false;
        }
    }
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (r->kind != RT_REQ_CONFORMS || k.reqs[i] || !conf_has_table(r->proto)) continue;
        if (!add_generic(a, cap, CONF_G_TABLE, r->subject, r->proto)) return false;
    }
    return true;
}

/* ---- The whole function ---- */

/* self is passed in x20 if one pointer says it all. */
static bool self_in_x20(const ConfSignature *s, const ConfSlot *slot) {
    if (slot->passing == CONF_PASS_ADDRESS) return true;
    if (slot->passing != CONF_PASS_DIRECT) return false;
    const RtType *t = slot->type;
    return t->kind == RT_TY_METATYPE || (t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_CLASS) ||
           conf_is_class_bound(t, s);
}

static bool owned_param(const ConfSignature *s, RtOwnership o) {
    return o == RT_OWN_OWNED || (o == RT_OWN_DEFAULT && s->default_owned);
}

bool conf_abi(RtEmit *e, const ConfSignature *given, ConfAbi *out) {
    ConfSignature *s = ARENA_ALLOC(e->arena, ConfSignature);
    *s = *given;
    conf_resolve(e, s);
    memset(out, 0, sizeof(*out));
    Assign a = { .e = e, .s = s, .abi = out };
    ConfUnit *units;
    size_t n;
    out->async = s->async;
    out->coroutine = s->yields != NULL;
    if (s->async && out->coroutine) return rt_refuse(e, "calling convention: async coroutine");

    Slots results = { 0 }, params = { 0 };
    const RtType *result = out->coroutine ? s->yields : s->result;
    if (result && !add_leaves(e, s, &results, result, s->opaque, !out->coroutine,
                              out->coroutine && s->yields_inout)) return false;
    if (out->coroutine) a.x = 1;
    if (out->coroutine ? !assign_yields(&a, &results) : !assign_results(&a, &results)) return false;
    out->results = results.at;
    out->nresults = results.count;

    for (size_t i = 0; i < s->nparams; i++) {
        const RtElem *p = &s->params[i];
        if (!add_leaves(e, s, &params, variadic_type(e, p), s->opaque, owned_param(s, p->ownership),
                        p->ownership == RT_OWN_INOUT)) return false;
    }
    for (size_t i = 0; i < params.count; i++)
        if (!assign_param(&a, &params.at[i])) return false;
    if (s->self_kind != CONF_SELF_NONE) {
        const RtType *t = s->self;
        if (s->self_kind == CONF_SELF_METATYPE) {
            RtType *m = ARENA_ALLOC(e->arena, RtType);
            m->kind = RT_TY_METATYPE;
            m->result = t;
            t = m;
        }
        ConfSlot *slot = new_slot(e, &params);
        if (!slot) return false;
        slot->type = t;
        slot->owned = s->self_kind == CONF_SELF_OWNED;
        slot->is_inout = s->self_kind == CONF_SELF_INOUT;
        if (!classify_slot(e, s, slot, &units, &n)) return false;
        if (self_in_x20(s, slot)) {
            one_place(&a, slot, (ConfPlace){ .unit = kPointer, .where = CONF_IN_X, .reg = 20 });
            out->self = slot;
        } else if (!assign_param(&a, slot)) {
            return false;
        }
    }
    out->params = params.at;
    out->nparams = params.count;
    if (out->self) out->self = &params.at[params.count - 1u];
    size_t cap = 0;
    if (!assign_generics(&a, &cap)) return false;

    if (s->throws && s->error) {
        /* In registers only if it is made of integers and no result has an address. */
        ConfSlot *slot = &out->error;
        slot->type = s->error;
        slot->opaque = s->opaque;
        slot->owned = true;
        if (!classify_slot(e, s, slot, &units, &n)) return false;
        bool direct = !s->opaque && slot->passing != CONF_PASS_ADDRESS && !out->buffered;
        for (size_t i = 0; i < n; i++) direct = direct && !units[i].fp;
        for (size_t i = 0; i < out->nresults; i++) direct = direct && !out->results[i].formal_address;
        out->error_passing = direct ? CONF_ERR_DIRECT : CONF_ERR_ADDRESS;
        const RtType *t = same_type_as(e, s->error, s);
        if (t->kind == RT_TY_EXISTENTIAL && exists_error(t)) {
            out->error_passing = CONF_ERR_ANY;
        } else if (direct) {
            Assign ret = { .e = e, .s = s };
            slot->places = ARENA_ALLOC_N(e->arena, ConfPlace, n ? n : 1u);
            for (size_t i = 0; i < n; i++) slot->places[i] = place_unit(&ret, units[i]);
            slot->nplaces = n;
        } else {
            slot->passing = CONF_PASS_ADDRESS;
            one_place(&a, slot, place_unit(&a, kPointer));
        }
    } else if (s->throws) {
        out->error_passing = CONF_ERR_ANY;
    }
    if (s->rep == CONF_REP_WITNESS) {
        RtType *self = ARENA_ALLOC(e->arena, RtType);
        self->kind = RT_TY_PARAM;
        if (!add_generic(&a, &cap, CONF_G_WITNESS_SELF, self, NULL) ||
            !add_generic(&a, &cap, CONF_G_WITNESS_TABLE, self, NULL)) return false;
    }
    out->context = s->rep == CONF_REP_CLOSURE;
    if (out->context && out->self) return rt_refuse(e, "calling convention: a closure with self");
    out->stack_bytes = align_to(a.stack, 16);
    return true;
}

/* ---- Declarations ---- */

void conf_closure_signature(const RtType *t, const RtGenericSig *sig, bool opaque, ConfSignature *out) {
    memset(out, 0, sizeof(*out));
    out->rep = CONF_REP_CLOSURE;
    out->sig = sig;
    out->params = t->elems;
    out->nparams = t->nelems;
    out->result = t->result;
    out->throws = t->throws;
    out->async = t->async;
    out->error = t->error;
    out->opaque = opaque;
}

static const RtType *self_param(RtEmit *e) {
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    t->kind = RT_TY_PARAM;
    return t;
}

/* The type of self in a declaration's context, or NULL outside of types. */
static const RtType *context_self(RtEmit *e, const RtDecl *d) {
    const RtDecl *c = d->kind == RT_DECL_EXTENSION ? d->extended : d;
    if (c->kind == RT_DECL_PROTOCOL) return self_param(e);
    if (c->kind != RT_DECL_STRUCT && c->kind != RT_DECL_ENUM && c->kind != RT_DECL_CLASS) return NULL;
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    size_t n = param_count(&c->sig), k = 0;
    const RtType **args = ARENA_ALLOC_N(e->arena, const RtType *, n ? n : 1u);
    for (unsigned depth = 0; depth < c->sig.ndepths; depth++) {
        for (unsigned i = 0; i < c->sig.params_per_depth[depth]; i++) {
            RtType *p = ARENA_ALLOC(e->arena, RtType);
            p->kind = RT_TY_PARAM;
            p->depth = depth;
            p->index = i;
            args[k++] = p;
        }
    }
    t->kind = RT_TY_NOMINAL;
    t->decl = c;
    t->args = args;
    t->nargs = n;
    return t;
}

bool conf_signature(RtEmit *e, const RtDecl *d, RtMethodKind kind, ConfSignature *out) {
    memset(out, 0, sizeof(*out));
    if (!d->type) return rt_refuse(e, "calling convention: %s has no type", d->name ? d->name : "a member");
    const RtType *t = d->type;
    out->sig = &d->sig;
    if (d->parent && d->parent->kind == RT_DECL_PROTOCOL) out->rep = CONF_REP_WITNESS;
    const RtType *self = d->parent ? context_self(e, d->parent) : NULL;
    bool is_class = self && self->kind == RT_TY_NOMINAL && self->decl->kind == RT_DECL_CLASS;
    out->self = self;

    bool indexed = d->kind == RT_DECL_SUBSCRIPT;
    const RtType *value = indexed ? t->result : t;
    switch (kind) {
    case RT_M_METHOD:
    case RT_M_INIT:
        if (t->kind != RT_TY_FUNC) return rt_refuse(e, "calling convention: %s is not a function", d->name);
        out->params = t->elems;
        out->nparams = t->nelems;
        out->result = t->result;
        out->throws = t->throws;
        out->async = t->async;
        out->error = t->error;
        out->default_owned = kind == RT_M_INIT;
        break;
    case RT_M_GETTER:
        if (indexed) { out->params = t->elems; out->nparams = t->nelems; }
        out->result = value;
        if (indexed) { out->throws = t->throws; out->async = t->async; out->error = t->error; }
        break;
    case RT_M_SETTER: {
        size_t n = indexed ? t->nelems : 0;
        RtElem *p = ARENA_ALLOC_N(e->arena, RtElem, n + 1u);
        p[0].type = value;
        if (n) memcpy(p + 1, t->elems, n * sizeof(*p));
        out->params = p;
        out->nparams = n + 1u;
        out->default_owned = true;
        break;
    }
    case RT_M_MODIFY:
    case RT_M_READ:
        if (indexed) { out->params = t->elems; out->nparams = t->nelems; }
        out->yields = value;
        out->yields_inout = kind == RT_M_MODIFY;
        break;
    }
    if (!self) return true;
    bool writes = kind == RT_M_SETTER || kind == RT_M_MODIFY;
    if (d->is_static || kind == RT_M_INIT) out->self_kind = CONF_SELF_METATYPE;
    else if ((d->is_mutating || writes) && !is_class) out->self_kind = CONF_SELF_INOUT;
    else out->self_kind = CONF_SELF_BORROWED;
    /* A class-bound protocol passes the reference itself, unless the member can replace it. */
    if (writes && !d->is_static && conf_is_class_bound(self, out)) out->self_kind = CONF_SELF_BORROWED;
    return true;
}
