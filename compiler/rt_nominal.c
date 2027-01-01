/*
 * rt_nominal.c — descriptors, field records, metadata and accessors of structs and enums (rt_type.h).
 *
 * All records are written through Rec: a symbol, and 4-byte fields that hold plain values or distances to other symbols.
 * What a record refers to is written first, so that no two records of one section are mixed.
 */
#include "rt_record.h"
#include "rt_shape.h"
#include "rt_source.h"

#include <stdio.h>
#include <string.h>

/* A C string in a read-only section, once per object. */
static const char *string_symbol(RtEmit *e, int sec, const char *prefix, const char *text) {
    size_t n = strlen(prefix) + strlen(text) + 1u;
    char *sym = (char *)arena_alloc(e->arena, n, 1);
    snprintf(sym, n, "%s%s", prefix, text);
    if (!defined(e, sym)) {
        me_def_here(&e->mod->me, sym, sec, false, false, false);
        me_emit_cstr(&e->mod->me, sec, text);
    }
    return sym;
}

const char *rt_name_text(RtEmit *e, const char *text) {
    char prefix[40];
    snprintf(prefix, sizeof(prefix), "l_.str.%zu.", strlen(text));     /* as codegen_abi.c names them */
    return string_symbol(e, e->mod->secs.text_const, prefix, text);
}
static const char *field_name(RtEmit *e, const char *text) { return string_symbol(e, e->mod->secs.reflstr, "l_reflstr.", text); }

Link rt_link_of(const RtEmit *e, const RtDecl *d) {
    RtAccess a = RT_ACCESS_OPEN;
    for (const RtDecl *p = d; p && p->kind != RT_DECL_MODULE;) {
        if (p->kind == RT_DECL_EXTENSION) {
            p = p->extended;
            continue;
        }
        if (p->kind == RT_DECL_FUNC || p->kind == RT_DECL_VAR || p->kind == RT_DECL_SUBSCRIPT || p->kind == RT_DECL_BODY)
            return LINK_LOCAL;
        RtAccess own = p->usable_from_inline && p->access == RT_ACCESS_INTERNAL ? RT_ACCESS_PUBLIC : p->access;
        if (own < a) a = own;
        p = p->parent;
    }
    if (a >= RT_ACCESS_PACKAGE) return LINK_PUBLIC;
    return a < RT_ACCESS_INTERNAL ? LINK_LOCAL : e->exported ? LINK_PUBLIC : LINK_HIDDEN;
}

RtReach rt_reach(const RtEmit *e, const RtDecl *d) {
    const Link link = rt_link_of(e, d);
    return link == LINK_PUBLIC ? RT_REACH_ALL : link == LINK_LOCAL ? RT_REACH_FILE : RT_REACH_MODULE;
}

/* ---- Generic signatures ---- */

/* A parameter that is equal to a concrete type or to an earlier parameter needs no argument. */
static bool is_key(const RtGenericSig *sig, unsigned depth, unsigned index) {
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *q = &sig->reqs[i];
        if (q->kind != RT_REQ_SAME_TYPE) continue;
        if (q->type->kind == RT_TY_PARAM && q->subject->kind == RT_TY_PARAM && q->type->depth == depth && q->type->index == index)
            return false;
        if (q->type->kind != RT_TY_PARAM && q->type->kind != RT_TY_ASSOC && q->subject->kind == RT_TY_PARAM &&
            q->subject->depth == depth && q->subject->index == index) return false;
    }
    return true;
}

static bool about_pack(const RtGenericSig *sig, const RtType *t) {
    while (t && t->kind == RT_TY_ASSOC) t = t->result;
    return t && t->kind == RT_TY_PARAM && t->depth < sig->ndepths && rt_sig_is_pack(sig, rt_sig_param_ordinal(sig, t->depth, t->index));
}

/* The runtime must compare integers for both N == 3 and N == M. Without this flag it reads them as metadata pointers. */
static bool same_value(const RtGenericSig *sig, const RtRequirement *q) {
    const RtType *p = q->subject;
    return q->kind == RT_REQ_SAME_TYPE && sig && sig->params && p->kind == RT_TY_PARAM && p->depth < sig->ndepths &&
           p->index < sig->params_per_depth[p->depth] && sig->params[rt_sig_param_ordinal(sig, p->depth, p->index)].is_value;
}

/* Conformances to these have a witness table at run time. */
static bool has_table(const RtRequirement *q) { return q->kind == RT_REQ_CONFORMS && !q->proto->is_marker && !q->proto->is_objc; }

/* The number that the shape of each pack has, in order of first use; returns how many there are. shape[i] is SIZE_MAX
 * for a parameter that is no pack. */
static size_t shape_classes(RtEmit *e, const RtGenericSig *sig, size_t **out) {
    size_t n = rt_sig_param_count(sig), count = 0;
    size_t *shape = e ? ARENA_ALLOC_N(e->arena, size_t, n + 1u) : NULL;
    for (size_t i = 0; i < n; i++) {
        if (shape) shape[i] = SIZE_MAX;
        if (!rt_sig_is_pack(sig, i)) continue;
        bool same = false;
        for (size_t k = 0; !same && k < sig->nreqs; k++) {
            const RtRequirement *q = &sig->reqs[k];
            if (q->kind != RT_REQ_SAME_SHAPE || rt_sig_param_ordinal(sig, q->type->depth, q->type->index) != i) continue;
            same = true;
            if (shape) shape[i] = shape[rt_sig_param_ordinal(sig, q->subject->depth, q->subject->index)];
        }
        if (same) continue;
        if (shape) shape[i] = count;
        count++;
    }
    if (out) *out = shape;
    return count;
}

size_t rt_key_arguments(const RtGenericSig *sig) {
    size_t n = shape_classes(NULL, sig, NULL);
    for (unsigned d = 0; d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++) n += is_key(sig, d, i);
    for (size_t i = 0; i < sig->nreqs; i++) n += has_table(&sig->reqs[i]);
    return n;
}

/* A descriptor of another module is reached through a pointer; bit 0 says so. A protocol of Objective-C has no descriptor:
 * the pointer is to what Objective-C has of it, and bit 1 says that. */
static const char *descriptor_ref(RtEmit *e, const RtDecl *d, int32_t *flags) {
    if (d->is_objc) {
        const char *slot = e->objc_protocol ? e->objc_protocol(e->objc_protocol_cx, d) : NULL;
        *flags = 3;
        if (!slot) rt_refuse(e, "requirement for the Objective-C protocol '%s'", d->name);
        return slot;
    }
    const char *s = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    *flags = d->origin != RT_ORIGIN_FILE && d->origin != RT_ORIGIN_MODULE;
    return s && *flags ? rt_indirect_symbol(e, s) : s;
}

static bool is_record(const RtRequirement *q) { return q->kind != RT_REQ_INVERSE && !(q->kind == RT_REQ_CONFORMS && q->proto->is_marker); }

bool rt_emit_requirements(RtEmit *e, int section, const char *base, size_t base_off, const RtRequirement *reqs,
                          size_t nreqs, const RtGenericSig *sig) {
    typedef struct { const char *subject, *target; int32_t flags; } Refs;
    Refs *refs = ARENA_ALLOC_N(e->arena, Refs, nreqs + 1u);
    /* type references go first: `section` may be where they are */
    for (size_t i = 0; i < nreqs; i++) {
        const RtRequirement *q = &reqs[i];
        if (!is_record(q)) continue;
        if (!(refs[i].subject = rt_typeref(e, q->subject, NULL))) return false;
        if (q->kind == RT_REQ_CONFORMS) refs[i].target = descriptor_ref(e, q->proto, &refs[i].flags);
        else if (q->kind != RT_REQ_ANY_OBJECT) refs[i].target = rt_typeref(e, q->type, NULL);
        if (!refs[i].target && q->kind != RT_REQ_ANY_OBJECT) return false;
    }
    Rec r = { e, &e->mod->me, section, base, base_off };
    for (size_t i = 0; i < nreqs; i++) {
        static const uint32_t kKind[] = { [RT_REQ_CONFORMS] = 0, [RT_REQ_SAME_TYPE] = 1, [RT_REQ_SUPERCLASS] = 2,
                                          [RT_REQ_ANY_OBJECT] = 0x1F, [RT_REQ_SAME_SHAPE] = 4, [RT_REQ_INVERSE] = 5 };
        const RtRequirement *q = &reqs[i];
        if (!is_record(q)) continue;
        put32(&r, kKind[q->kind] | (has_table(q) ? 0x80u : 0) | (sig && about_pack(sig, q->subject) ? 0x20u : 0) |
                  (same_value(sig, q) ? 0x100u : 0));
        put_ref(&r, refs[i].subject, 0);
        if (q->kind == RT_REQ_ANY_OBJECT) put32(&r, 0);
        else put_ref(&r, refs[i].target, refs[i].flags);
    }
    return done(e);
}

static unsigned inverse_set(const RtGenericParam *p) { return (p->not_copyable ? 1u : 0u) | (p->not_escapable ? 2u : 0u); }

bool rt_emit_generic_params(RtEmit *e, int section, const char *base, size_t base_off, const RtGenericSig *sig) {
    size_t n = rt_sig_param_count(sig), nreqs = 0, npacks = 0, nvalues = 0, *shape;
    size_t nshapes = shape_classes(e, sig, &shape), key = nshapes;
    const char **inverse = ARENA_ALLOC_N(e->arena, const char *, n + 1u);
    for (size_t i = 0; i < sig->nreqs; i++) {
        if (sig->reqs[i].kind == RT_REQ_INVERSE) return rt_refuse(e, "member type that need not be copyable");
        nreqs += is_record(&sig->reqs[i]);
    }
    for (size_t i = 0, k = 0; sig->params && i < sig->ndepths; i++)
        for (unsigned j = 0; j < sig->params_per_depth[i]; j++, k++) {
            npacks += sig->params[k].is_pack;
            /* Only independent values have an argument and a corresponding entry in the trailing value table. */
            if (sig->params[k].is_value && is_key(sig, (unsigned)i, j)) nvalues++;
            const RtType *p = rt_type_param(e, (unsigned)i, j);
            if (!inverse_set(&sig->params[k]) || rt_sig_reduced(sig, p) != p) continue;     /* said of the equal one */
            nreqs++;
            if (!(inverse[k] = rt_typeref(e, rt_type_param(e, (unsigned)i, j), NULL))) return false;
        }
    /* what the requirements refer to must not end up inside this record */
    for (size_t i = 0; i < sig->nreqs; i++)
        if (is_record(&sig->reqs[i]) && !rt_typeref(e, sig->reqs[i].subject, NULL)) return false;
    Rec r = { e, &e->mod->me, section, base, base_off };
    put16(&r, n);
    put16(&r, nreqs);
    put16(&r, rt_key_arguments(sig));
    put16(&r, (npacks ? 1u : 0u) | (nvalues ? 4u : 0u));
    /* the packs with their number among the key arguments */
    typedef struct { size_t kind, index, shape; } Pack;
    Pack *packs = ARENA_ALLOC_N(e->arena, Pack, npacks + sig->nreqs + 1u);
    size_t np = 0, k = 0;
    for (unsigned d = 0; d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++, k++) {
            bool is = is_key(sig, d, i);
            unsigned kind = rt_sig_is_pack(sig, k) ? 1u : sig->params && sig->params[k].is_value ? 2u : 0u;
            me_emit_u8(r.me, section, (uint8_t)((is ? 0x80u : 0u) | kind));
            if (kind == 1u && is) packs[np++] = (Pack){ 0, key, shape[k] };
            key += is;
        }
    me_align(r.me, section, 2);
    if (!rt_emit_requirements(e, section, base, base_off, sig->reqs, sig->nreqs, sig)) return false;
    for (size_t i = 0; i < n; i++) {
        if (!inverse[i]) continue;
        put32(&r, 5u | (rt_sig_is_pack(sig, i) ? 0x20u : 0u));
        put_ref(&r, inverse[i], 0);
        put16(&r, i);
        put16(&r, inverse_set(&sig->params[i]));
    }
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *q = &sig->reqs[i];
        if (!has_table(q)) continue;
        if (npacks && about_pack(sig, q->subject)) {
            const RtType *t = q->subject;
            while (t->kind == RT_TY_ASSOC) t = t->result;
            packs[np++] = (Pack){ 1, key, shape[rt_sig_param_ordinal(sig, t->depth, t->index)] };
        }
        key++;
    }
    if (npacks) {
        put16(&r, np);
        put16(&r, nshapes);
        for (size_t i = 0; i < np; i++) {
            put16(&r, packs[i].kind);
            put16(&r, packs[i].index);
            put16(&r, packs[i].shape);
            put16(&r, 0);
        }
    }
    if (nvalues) {
        put32(&r, (uint32_t)nvalues);
        for (size_t i = 0; i < nvalues; i++) put32(&r, 0);      /* Int */
    }
    return done(e);
}

/* ---- Contexts ---- */

static const RtDecl *module_of(const RtDecl *d) {
    while (d->kind != RT_DECL_MODULE) d = d->parent;
    return d;
}

static const char *anonymous_context(RtEmit *e, const RtDecl *d);

const char *rt_emit_context(RtEmit *e, const RtDecl *d) {
    const char *name = NULL, *type = NULL, *up = NULL, *sym;
    int sec = e->mod->secs.constg_swiftt;
    const RtGenericSig *sig = NULL;
    uint32_t flags = 0;
    switch (d->kind) {
    case RT_DECL_MODULE:
        if (!(sym = rt_symbol(e, d, RT_SYM_MODULE)) || defined(e, sym)) return sym;
        name = rt_name_text(e, d->name);
        break;
    case RT_DECL_EXTENSION:
        /* in the type's own module an extension without further requirements is no context of its own */
        if (!rt_extension_is_context(d)) return rt_emit_context(e, d->extended);
        if (!(sym = rt_symbol(e, d, RT_SYM_EXTENSION)) || defined(e, sym)) return sym;
        flags = 0x41u;
        sig = &d->sig;
        /* An extension of a protocol extends each Self, not the type `any P` (measured). */
        const RtType *self = d->extended->kind == RT_DECL_PROTOCOL ? rt_type_param(e, 0, 0) : rt_type_of_decl(e, d->extended);
        if (!(up = rt_emit_context(e, module_of(d))) || !(type = rt_typeref(e, self, sig))) return NULL;
        break;
    case RT_DECL_STRUCT:
    case RT_DECL_ENUM:
    case RT_DECL_CLASS:
    case RT_DECL_PROTOCOL:
        if (d->origin != RT_ORIGIN_FILE && d->origin != RT_ORIGIN_MODULE)
            return rt_refuse(e, "context in the module of '%s'", d->name), NULL;
        return rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    case RT_DECL_BODY: return anonymous_context(e, d);
    default: return rt_refuse(e, "declarations inside '%s'", d->name), NULL;
    }
    bool generic = sig && sig->ndepths;
    Rec r = begin(e, sec, 2, sym, LINK_SHARED);
    put32(&r, flags | (generic ? 0x80u : 0u));
    put_ref(&r, up, 0);
    put_ref(&r, name ? name : type, 0);
    if (generic && !rt_emit_generic_params(e, sec, sym, r.start, sig)) return NULL;
    return done(e) ? sym : NULL;
}

/* What stands between a private type and its parent: it makes the type's identity private to the file. A type that code
 * declares has one too, and so has each function and closure around it. */
static const char *anonymous_context(RtEmit *e, const RtDecl *d) {
    const char *sym = rt_symbol(e, d, RT_SYM_ANONYMOUS), *up = rt_emit_context(e, d->parent);
    if (!sym || !up || defined(e, sym)) return up ? sym : NULL;
    Rec r = begin(e, e->mod->secs.constg_swiftt, 2, sym, LINK_SHARED);
    put32(&r, 0x42u | (d->sig.ndepths ? 0x80u : 0u));
    put_ref(&r, up, 0);
    if (d->sig.ndepths && !rt_emit_generic_params(e, r.sec, sym, r.start, &d->sig)) return NULL;
    return done(e) ? sym : NULL;
}

const char *rt_parent_context(RtEmit *e, const RtDecl *d) {
    return d->discriminator || d->parent->kind == RT_DECL_BODY ? anonymous_context(e, d) : rt_emit_context(e, d->parent);
}

/* ---- Field records ---- */

enum { FIELD_VAR = 2, FIELD_MADE_UP = 4 };

bool rt_emit_fields(RtEmit *e, const RtDecl *d, const char *sym, unsigned kind, Link link) {
    typedef struct { const char *type, *name; uint32_t flags; } Field;
    const size_t own = d->is_default_actor ? 1u : 0u;      /* the storage of a default actor comes first */
    const size_t n = d->kind == RT_DECL_ENUM ? d->ncases : d->nfields + own;
    Field *fs = ARENA_ALLOC_N(e->arena, Field, n + 1u);
    const RtEnumLayout *cases = d->kind == RT_DECL_ENUM ? rt_enum_layout(e, d) : NULL;
    if (d->kind == RT_DECL_ENUM && !cases) return false;
    const RtType storage = { .kind = RT_TY_BUILTIN, .name = "BD" };
    if (own) fs[0] = (Field){ rt_typeref(e, &storage, NULL), field_name(e, "$defaultActor"), FIELD_VAR | FIELD_MADE_UP };
    if (own && !fs[0].type) return false;
    for (size_t i = 0; i < n - own; i++) {
        Field *f = &fs[cases ? cases->order[i] : own + i];
        f->name = field_name(e, cases ? d->cases[i].name : d->fields[i].name);
        if (!cases) f->type = rt_field_typeref(e, &d->fields[i], &d->sig);
        else if (d->cases[i].payload) f->type = rt_typeref(e, d->cases[i].payload, &d->sig);
        if (!f->type && (!cases || d->cases[i].payload)) return false;
        f->flags = !cases ? (d->fields[i].is_var ? FIELD_VAR : 0u) : d->cases[i].indirect && d->cases[i].payload ? 1u : 0u;
    }
    const char *self = rt_descriptor_typeref(e, d), *up = d->superclass ? rt_typeref(e, d->superclass, &d->sig) : NULL;
    if (!self || (d->superclass && !up)) return false;
    Rec r = begin(e, e->mod->secs.fieldmd, 2, sym, link);
    put_ref(&r, self, 0);
    put_ref(&r, up, 0);
    put16(&r, kind);
    put16(&r, 12);
    if (n > UINT32_MAX) return rt_refuse(e, "too many fields in '%s'", d->name);
    put32(&r, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        put32(&r, fs[i].flags);
        put_ref(&r, fs[i].type, 0);
        put_ref(&r, fs[i].name, 0);
    }
    return done(e);
}

/* ---- Structs and enums ---- */

/* Words of metadata in front of the field offsets or the payload size: kind, descriptor, generic arguments. */
static size_t fixed_words(const RtDecl *d) { return 2u + (d->sig.ndepths ? rt_key_arguments(&d->sig) : 0); }

bool rt_lists_type(RtEmit *e, const RtDecl *d, const char *descriptor) {
    size_t n = strlen(descriptor) + 2u;
    char *sym = (char *)arena_alloc(e->arena, n, 1);
    snprintf(sym, n, "l%.*sHn", (int)(strlen(descriptor) - 2u), descriptor);
    if (defined(e, sym)) return true;
    /* older runtimes do not look at the second list, where they would find types that they cannot handle;
     * conditionally Copyable types stay in __swift5_types like swiftc 6.4.4 */
    const bool noncopy = d->not_copyable && !d->maybe_copyable;
    int sec = noncopy || d->not_escapable ? me_sec(&e->mod->me, "__TEXT", "__swift5_types2", 2, S_REGULAR) : e->mod->secs.types;
    Rec r = begin(e, sec, 2, sym, LINK_LOCAL);
    put_ref(&r, descriptor, 0);
    return done(e);
}

bool rt_emit_type_records(RtEmit *e, const RtDecl *d) {
    const char *sym = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!sym || (d->kind != RT_DECL_STRUCT && d->kind != RT_DECL_ENUM)) return sym && rt_refuse(e, "records of '%s'", d->name);
    if (defined(e, sym)) return true;
    const RtLayout *l = rt_decl_layout(e, d);
    const bool number = d->kind == RT_DECL_ENUM && d->layout.known;     /* @objc: held as its raw value */
    const RtEnumLayout by_number = { .nempty = d->ncases };
    const RtEnumLayout *cases = number ? &by_number : d->kind == RT_DECL_ENUM ? rt_enum_layout(e, d) : NULL;
    const char *fields = number ? NULL : rt_symbol(e, d, RT_SYM_FIELDS), *accessor = rt_symbol(e, d, RT_SYM_ACCESSOR);
    if (!l || (d->kind == RT_DECL_ENUM && !cases) || (!fields && !number) || !accessor) return false;
    const bool noncopy = d->not_copyable && !d->maybe_copyable;
    bool generic = d->sig.ndepths > 0, inverse = noncopy || d->not_escapable, multi = cases && cases->npayload > 1;
    if (d->maybe_escapable) return rt_refuse(e, "'%s' is escapable under conditions", d->name);
    if (d->maybe_copyable && d->has_deinit) return rt_refuse(e, "'%s' is copyable under conditions and has a deinit", d->name);
    if (number ? !rt_emit_builtin_record(e, d, l, LINK_LOCAL)
               : !rt_emit_fields(e, d, fields, !cases ? 0u : multi && l->fixed ? 3u : 2u, LINK_LOCAL)) return false;
    const char *up = rt_parent_context(e, d);
    const char *name = rt_name_text(e, d->name);
    const char *a = NULL, *b = NULL, *c = NULL;
    bool singleton = !generic && !l->fixed;     /* one instance that the runtime has to finish */
    if (generic) {
        a = rt_symbol(e, d, RT_SYM_CACHE);
        b = rt_symbol(e, d, RT_SYM_PATTERN);
    } else if (singleton) {
        a = rt_symbol(e, d, RT_SYM_SINGLETON_CACHE);
        b = rt_symbol(e, d, RT_SYM_FULL_METADATA);
        c = rt_symbol(e, d, RT_SYM_COMPLETION);
    }
    if (!up || ((generic || singleton) && (!a || !b)) || (singleton && !c)) return false;
    size_t words = fixed_words(d);
    if (words > (cases ? 0xFFu : UINT32_MAX)) return rt_refuse(e, "too many generic arguments of '%s'", d->name);
    Rec r = begin(e, e->mod->secs.constg_swiftt, 2, sym, rt_link_of(e, d));
    put32(&r, (d->kind == RT_DECL_STRUCT ? 17u : 18u) | 0x40u | (generic ? 0x80u : 0u) | (inverse ? 0x20u : 0u) |
              (singleton ? 0x10000u : 0u));
    put_ref(&r, up, 0);
    put_ref(&r, name, 0);
    put_ref(&r, accessor, 0);
    put_ref(&r, fields, 0);
    if (cases) {
        if (cases->npayload > 0xFFFFFFu || cases->nempty > UINT32_MAX) return rt_refuse(e, "too many cases in '%s'", d->name);
        put32(&r, (uint32_t)cases->npayload | (multi && !l->fixed ? (uint32_t)words << 24 : 0u));
        put32(&r, (uint32_t)cases->nempty);
    } else {
        put32(&r, (uint32_t)d->nfields);
        put32(&r, (uint32_t)words);
    }
    if (generic) {
        put_ref(&r, a, 0);
        put_ref(&r, b, 0);
        if (!rt_emit_generic_params(e, r.sec, sym, r.start, &d->sig)) return false;
    } else if (singleton) {
        put_ref(&r, a, 0);
        put_ref(&r, b, 16);
        put_ref(&r, c, 0);
    }
    if (inverse) {
        put16(&r, (noncopy ? 1u : 0u) | (d->not_escapable ? 2u : 0u));
        me_align(r.me, r.sec, 2);
    }
    return rt_lists_type(e, d, sym) && done(e);
}

/* As metadata gives it: a field without a size is said to be at 0. */
static uint32_t field_offset(RtEmit *e, const RtDecl *d, const RtLayout *l, size_t i) {
    const RtLayout *f = l->offsets[i] ? rt_field_layout(e, d, i) : NULL;
    return f && f->fixed && !f->size ? 0 : l->offsets[i];
}

/* Metadata of a type whose layout is known, and the function that returns it. */
bool rt_emit_static_metadata(RtEmit *e, const RtDecl *d) {
    const char *full = rt_symbol(e, d, RT_SYM_FULL_METADATA), *meta = rt_symbol(e, d, RT_SYM_METADATA);
    const char *accessor = rt_symbol(e, d, RT_SYM_ACCESSOR), *descriptor = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    const RtLayout *l = rt_decl_layout(e, d);
    if (!full || !meta || !accessor || !descriptor || !l) return false;
    if (d->sig.ndepths || !l->fixed) return rt_refuse(e, "'%s' has no static metadata", d->name);
    if (defined(e, meta)) return true;
    const char *witnesses = rt_value_witness_symbol(e, d);
    if (!witnesses) return false;
    MeBuilder *me = &e->mod->me;
    Link link = rt_link_of(e, d);
    int sec = e->mod->secs.data_const;
    begin(e, sec, 3, full, LINK_LOCAL);
    me_emit_u64(me, sec, 0);
    me_emit_ptr(me, sec, witnesses);
    me_def_here_alt(me, meta, sec, link != LINK_LOCAL, false, link == LINK_HIDDEN);
    me_emit_u64(me, sec, d->kind == RT_DECL_STRUCT ? 0x200u : 0x201u);
    me_emit_ptr(me, sec, descriptor);
    for (size_t i = 0; d->kind == RT_DECL_STRUCT && i < d->nfields; i++) me_emit_u32(me, sec, field_offset(e, d, l, i));
    me_align(me, sec, 3);
    int text = e->mod->secs.text;
    Rec code = begin(e, text, 2, accessor, link);
    me_emit_adr_sym(me, text, 0, meta);
    me_emit_u32(me, text, me_movz_x(1, 0));     /* complete */
    me_emit_u32(me, text, 0xD65F03C0u);         /* ret */
    rt_wrote(e, accessor, code.start);
    return done(e);
}

static bool emit_whole(RtEmit *e, const RtDecl *d) {
    const RtLayout *l = rt_decl_layout(e, d);
    if (!l) return false;
    if (d->origin != RT_ORIGIN_FILE) return rt_refuse(e, "'%s' is not declared in this file: its records", d->name);
    if (!l->fixed) return rt_refuse(e, "'%s' has a size that only the runtime knows: its accessor", d->name);
    if (d->sig.ndepths) {
        return rt_emit_value_witnesses(e, d) && rt_emit_type_records(e, d) && rt_emit_generic_pattern(e, d) &&
               rt_emit_generic_accessor(e, d);
    }
    return rt_emit_value_witnesses(e, d) && rt_emit_type_records(e, d) && rt_emit_static_metadata(e, d);
}
bool rt_emit_struct(RtEmit *e, const RtDecl *d) { return emit_whole(e, d); }
bool rt_emit_enum(RtEmit *e, const RtDecl *d) { return emit_whole(e, d); }

/* The part of a generic type's metadata that does not depend on the arguments. */
bool rt_emit_generic_pattern(RtEmit *e, const RtDecl *d) {
    const char *sym = rt_symbol(e, d, RT_SYM_PATTERN), *make = rt_symbol(e, d, RT_SYM_INSTANTIATION);
    const char *complete = rt_symbol(e, d, RT_SYM_COMPLETION), *cache = rt_symbol(e, d, RT_SYM_CACHE);
    const RtLayout *l = rt_decl_layout(e, d);
    if (!sym || !make || !complete || !cache || !l) return false;
    if (!d->sig.ndepths) return rt_refuse(e, "'%s' is not generic", d->name);
    if (defined(e, sym)) return true;
    const char *witnesses = rt_value_witness_symbol(e, d), *offsets = NULL;
    if (!witnesses) return false;
    bool own = strcmp(witnesses + strlen(witnesses) - 2u, "WV") == 0 && strcmp(witnesses, rt_symbol(e, d, RT_SYM_VALUE_WITNESSES)) == 0;
    if (!own) witnesses = rt_indirect_symbol(e, witnesses);
    size_t words = d->kind == RT_DECL_STRUCT && l->fixed ? (d->nfields + 1u) / 2u : 0;
    if (words) {
        size_t n = strlen(sym) + 16u;
        char *name = (char *)arena_alloc(e->arena, n, 1);
        snprintf(name, n, "l_rt_offsets.%s", sym);
        Rec o = begin(e, e->mod->secs.text_const, 2, offsets = name, LINK_LOCAL);
        for (size_t i = 0; i < d->nfields; i++) put32(&o, field_offset(e, d, l, i));
        if (d->nfields & 1u) put32(&o, 0);
    }
    Rec r = begin(e, e->mod->secs.text_const, 2, sym, LINK_LOCAL);
    put_ref(&r, make, 0);
    put_ref(&r, l->fixed ? NULL : complete, 0);
    put32(&r, (d->kind == RT_DECL_STRUCT ? 0x40000000u : 0x40200000u) | (words ? 1u : 0u));
    put_ref(&r, witnesses, own ? 0 : 1);
    if (words) {
        put_ref(&r, offsets, 0);
        put16(&r, fixed_words(d) - 2u);
        put16(&r, words);
    }
    /* behind kind and descriptor: arguments, then the offsets of the fields, or the size of the payload if there are several */
    const RtEnumLayout *cases = d->kind == RT_DECL_ENUM ? rt_enum_layout(e, d) : NULL;
    if (d->kind == RT_DECL_ENUM && !cases) return false;
    const size_t behind = cases ? (cases->npayload > 1 && !l->fixed ? 1u : 0u) : (d->nfields + 1u) / 2u;
    if (!rt_emit_value_instantiation(e, make, 8u * (fixed_words(d) - 2u + behind))) return false;
    rt_reserve(e, cache, 128, 4);
    return done(e);
}
