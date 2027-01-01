/*
 * conf_proto.c - protocol descriptors with their requirements, reflection record and, for a protocol that evolves,
 * the symbols, thunks and default witnesses that other modules use.
 */
#include "conf.h"

#include <stdio.h>

/* ---- Small helpers ---- */

static const char *text_of(RtEmit *e, const char *prefix, const char *middle, const char *suffix) {
    size_t a = strlen(prefix), b = strlen(middle), c = strlen(suffix);
    char *t = (char *)arena_alloc(e->arena, a + b + c + 1, 1);
    if (!t) { rt_refuse(e, "out of memory"); return NULL; }
    memcpy(t, prefix, a);
    memcpy(t + a, middle, b);
    memcpy(t + a + b, suffix, c + 1);
    return t;
}

static bool defined(const MeBuilder *m, const char *symbol) {
    int i = me_find_sym(m, symbol);
    return i >= 0 && m->syms[i].sec_idx >= 0;
}

/* A string that only this object uses. */
static const char *local_string(RtEmit *e, const char *text) {
    char prefix[48];
    snprintf(prefix, sizeof(prefix), "l_.str.%zu.", strlen(text));
    const char *symbol = text_of(e, prefix, text, "");
    int section = e->mod->secs.text_const;
    if (!symbol) return NULL;
    if (!defined(&e->mod->me, symbol)) {
        me_def_here(&e->mod->me, symbol, section, false, false, false);
        me_emit_cstr(&e->mod->me, section, text);
    }
    return symbol;
}

typedef struct { bool external, hidden; } Linkage;

static const RtDecl *module_of(const RtDecl *d) {
    while (d && d->kind != RT_DECL_MODULE) d = d->parent;
    return d;
}

/* A declaration is visible as far as all its contexts are. */
static RtAccess visible_access(const RtDecl *d) {
    RtAccess a = d->access == RT_ACCESS_OPEN ? RT_ACCESS_PUBLIC : d->access;
    if (d->usable_from_inline && a == RT_ACCESS_INTERNAL) a = RT_ACCESS_PUBLIC;
    if (d->kind == RT_DECL_MODULE) return RT_ACCESS_PUBLIC;
    for (d = d->parent; d && d->kind != RT_DECL_MODULE; d = d->kind == RT_DECL_EXTENSION ? d->extended : d->parent) {
        if (d->kind != RT_DECL_EXTENSION) {
            RtAccess own = d->usable_from_inline && d->access == RT_ACCESS_INTERNAL ? RT_ACCESS_PUBLIC : d->access;
            if (own < a) a = own;
        }
    }
    return a;
}

static Linkage linkage_of(const RtEmit *e, const RtDecl *d) {
    RtAccess a = visible_access(d);
    if (a < RT_ACCESS_INTERNAL) return (Linkage){ false, false };
    return (Linkage){ true, a == RT_ACCESS_INTERNAL && !e->exported };
}

static void define(MeBuilder *m, const char *symbol, int section, size_t at, Linkage l, bool inside) {
    int i = me_def(m, symbol, section, at, l.external, false, l.external && l.hidden);
    if (i >= 0) m->syms[i].is_alt_entry = inside;
}

/* ---- Requirements ---- */

/* Low four bits: the kind. 0x10: called on an instance. 0x20: async. */
enum { REQ_BASE = 0, REQ_METHOD = 1, REQ_INIT = 2, REQ_GETTER = 3, REQ_SETTER = 4, REQ_READ = 5, REQ_MODIFY = 6,
       REQ_ASSOC_TYPE = 7, REQ_ASSOC_CONFORMANCE = 8, REQ_INSTANCE = 0x10, REQ_ASYNC = 0x20 };

static uint32_t member_flags(const ConfRequirement *r) {
    static const uint32_t kinds[] = {
        [RT_M_METHOD] = REQ_METHOD, [RT_M_INIT] = REQ_INIT, [RT_M_GETTER] = REQ_GETTER,
        [RT_M_SETTER] = REQ_SETTER, [RT_M_MODIFY] = REQ_MODIFY, [RT_M_READ] = REQ_READ,
    };
    uint32_t f = kinds[r->kind];
    if (r->kind != RT_M_INIT && !r->member->is_static) f |= REQ_INSTANCE;
    /* The type of a property is that of its value: an async function in it does not make the getter async. */
    if (r->member->kind != RT_DECL_VAR && r->member->type && r->member->type->async) f |= REQ_ASYNC;
    if (r->kind == RT_M_GETTER && r->async) f |= REQ_ASYNC;
    return f;
}

static uint32_t entry_flags(const ConfProtocol *p, const ConfEntry *x) {
    switch (x->kind) {
    case CONF_E_BASE: return REQ_BASE;
    case CONF_E_ASSOC_TYPE: return REQ_ASSOC_TYPE;
    case CONF_E_ASSOC_CONFORMANCE: return REQ_ASSOC_CONFORMANCE;
    case CONF_E_MEMBER: return member_flags(&p->members[x->index]);
    }
    return 0;
}

/* The names of the associated types in table order, joined by spaces. */
static const char *assoc_names(RtEmit *e, const ConfProtocol *p, const ConfEntry *entries, size_t count) {
    size_t len = 0;
    for (size_t i = 0; i < count; i++)
        if (entries[i].kind == CONF_E_ASSOC_TYPE) len += strlen(p->assocs[entries[i].index].name) + 1;
    if (!len) return NULL;
    char *text = (char *)arena_alloc(e->arena, len, 1), *at = text;
    if (!text) { rt_refuse(e, "out of memory"); return NULL; }
    for (size_t i = 0; i < count; i++) {
        if (entries[i].kind != CONF_E_ASSOC_TYPE) continue;
        const char *name = p->assocs[entries[i].index].name;
        if (at != text) *at++ = ' ';
        memcpy(at, name, strlen(name));
        at += strlen(name);
    }
    *at = '\0';
    return local_string(e, text);
}

/* ---- Default associated types and conformances ---- */

static const RtRequirement *self_requirement(RtEmit *e, const RtDecl *p) {
    RtType *self = ARENA_ALLOC(e->arena, RtType);
    RtRequirement *r = ARENA_ALLOC(e->arena, RtRequirement);
    if (!self || !r) { rt_refuse(e, "out of memory"); return NULL; }
    self->kind = RT_TY_PARAM;
    r->kind = RT_REQ_CONFORMS;
    r->subject = self;
    r->proto = p;
    return r;
}

/* Self: P. */
static const RtGenericSig *self_signature(RtEmit *e, const RtDecl *p) {
    RtGenericSig *s = ARENA_ALLOC(e->arena, RtGenericSig);
    static const unsigned one = 1;
    const RtRequirement *r = self_requirement(e, p);
    if (!s || !r) { rt_refuse(e, "out of memory"); return NULL; }
    s->params_per_depth = &one;
    s->ndepths = 1;
    s->reqs = r;
    s->nreqs = 1;
    return s;
}

/* The length of a type reference in `s` that starts at `at`, without the final zero. */
static bool typeref_length(const MeSec *s, size_t at, size_t *len) {
    size_t i = at;
    while (i < s->len && s->data[i]) i += s->data[i] < 0x18 ? s->data[i] < 0x20 && s->data[i] ? 5 : 1
                                        : s->data[i] < 0x20 ? 9 : 1;
    if (i >= s->len) return false;
    *len = i - at;
    return true;
}

/* A type in terms of the protocol's Self is marked by a first byte 0xFF. References inside it are relative to their
 * own place, so the copy gets relocations of its own. */
static const char *protocol_typeref(RtEmit *e, const RtType *t, const RtGenericSig *sig) {
    MeBuilder *m = &e->mod->me;
    const char *plain = rt_typeref(e, t, sig);
    if (!plain) return NULL;
    static const char prefix[] = "_symbolic ";
    bool known = strncmp(plain, prefix, sizeof(prefix) - 1) == 0;
    const char *name = text_of(e, "_default assoc type ", known ? plain + sizeof(prefix) - 1 : plain, "");
    if (!name || defined(m, name)) return name;
    int from = me_find_sym(m, plain);
    size_t len = 0;
    if (from < 0 || m->syms[from].sec_idx < 0 ||
        !typeref_length(&m->secs[m->syms[from].sec_idx], m->syms[from].sec_off, &len)) {
        rt_refuse(e, "cannot read the type reference %s", plain);
        return NULL;
    }
    int section = m->syms[from].sec_idx;
    size_t start = m->syms[from].sec_off, nrels = m->secs[section].nrels;
    me_align(m, section, 1);
    int base = me_def_here(m, name, section, true, true, true);
    me_emit_u8(m, section, 0xFF);
    size_t copy = me_emit(m, section, m->secs[section].data + start, len + 1);
    if (base < 0 || !me_ok(m)) { rt_refuse(e, "cannot write a type reference"); return NULL; }
    for (size_t i = 0; i < nrels; i++) {
        struct relocation_info r = m->secs[section].rels[i];
        size_t at = (size_t)r.r_address;
        if (at < start || at >= start + len) continue;
        uint32_t sym = r.r_symbolnum;
        if (r.r_type == ARM64_RELOC_SUBTRACTOR) {
            /* target - base + addend: the addend is minus the place inside the string, which moves by one. */
            int32_t addend;
            if (sym != (uint32_t)from || r.r_length != 2) {
                rt_refuse(e, "type reference %s is not relative to itself", plain);
                return NULL;
            }
            memcpy(&addend, m->secs[section].data + copy + (at - start), 4);
            addend -= 1;
            memcpy(m->secs[section].data + copy + (at - start), &addend, 4);
            sym = (uint32_t)base;
        } else if (r.r_type != ARM64_RELOC_UNSIGNED) {
            rt_refuse(e, "type reference %s has an unknown relocation", plain);
            return NULL;
        }
        me_add_reloc(m, section, (uint32_t)(copy + (at - start)), (int)sym, r.r_pcrel, r.r_length, r.r_extern, r.r_type);
    }
    return name;
}

static const RtType *default_of(const ConfProtocol *p, const RtType *assoc) {
    for (size_t i = 0; i < p->nassocs; i++)
        if (strcmp(p->assocs[i].name, assoc->name) == 0) return p->assocs[i].default_type;
    return NULL;
}

/* The accessor for the table of a default associated type: (type, Self, Self: P) -> table. *symbol stays NULL if the
 * associated type has no default. */
static bool default_conformance(RtEmit *e, const ConfProtocol *p, const ConfEntry *x, const RtGenericSig *sig,
                                const ConfProtocolCode *code, const char **symbol) {
    const RtRequirement *r = &p->reqs[x->index];
    const RtType *root = r->subject;
    *symbol = NULL;
    while (root->result && root->result->kind == RT_TY_ASSOC) root = root->result;
    const RtType *t = default_of(p, root);
    if (!t) return true;
    if (root != r->subject) return rt_refuse(e, "default conformance of a nested associated type");
    size_t len = strlen(x->descriptor);
    char *name = arena_copy_cstr(e->arena, x->descriptor);
    if (!name) return rt_refuse(e, "out of memory");
    name[len - 1] = 'N';
    MeBuilder *m = &e->mod->me;
    /* The descriptor points to a string that only holds a reference to the accessor. */
    *symbol = text_of(e, "_default associated conformance ", name, "");
    if (!*symbol) return false;
    if (defined(m, *symbol)) return true;
    int section = me_sec(m, "__TEXT", "__swift5_typeref", 1, S_REGULAR);
    me_align(m, section, 1);
    me_def_here(m, *symbol, section, true, true, true);
    me_emit_u8(m, section, 0xFF);
    me_emit_u8(m, section, 8);
    me_emit_rel32(m, section, name, *symbol, -2);
    me_emit_u8(m, section, 0);
    if (code) return code->accessor(code->with, name, x->index);
    int text = e->mod->secs.text;
    cg_emit_align_text(e->mod);
    me_def_here(m, name, text, false, false, false);
    me_emit_u32(m, text, 0xA9BE7BFDu);      /* stp x29, x30, [sp, #-32]! */
    me_emit_u32(m, text, 0x910003FDu);      /* mov x29, sp */
    me_emit_u32(m, text, 0xA9010BA1u);      /* stp x1, x2, [x29, #16] */
    RtEnv env = { sig, RT_ENV_FRAME, 29, 16, NULL };
    if (!rt_emit_witness_table(e, t, r->proto, &env)) return false;
    me_emit_u32(m, text, 0xA8C27BFDu);      /* ldp x29, x30, [sp], #32 */
    me_emit_u32(m, text, 0xD65F03C0u);      /* ret */
    return true;
}

/* ---- The descriptor ---- */

/* Bits 0-4: protocol. 0x40: no other copy exists. The rest belongs to protocols. */
enum { PROTO_CONTEXT = 0x43, PROTO_ANY_TYPE = 0x10000, PROTO_RESILIENT = 0x20000 };

/* The class that Self must be or inherit from, also if an inherited protocol asks for it. */
static const RtType *superclass_of(const RtDecl *p, const RtRequirement *reqs, size_t nreqs) {
    for (size_t i = 0; i < nreqs; i++)
        if (reqs[i].kind == RT_REQ_SUPERCLASS && reqs[i].subject->kind == RT_TY_PARAM) return reqs[i].type;
    if (p->superclass) return p->superclass;
    for (size_t i = 0; i < p->ninherited; i++) {
        const RtDecl *b = p->inherited[i];
        const RtType *t = superclass_of(b, b->sig.reqs, b->sig.nreqs);
        if (t) return t;
    }
    return NULL;
}

/* "$s1M1PP": reflection names a protocol by its whole name, without a symbolic reference. */
static const char *protocol_name(RtEmit *e, const char *mp) {
    MeBuilder *m = &e->mod->me;
    char *text = arena_copy_cstr(e->arena, mp + 1);
    if (!text) { rt_refuse(e, "out of memory"); return NULL; }
    size_t len = strlen(text);
    text[len - 2] = 'P';
    text[len - 1] = '\0';
    const char *symbol = text_of(e, "_symbolic ", text, "");
    if (!symbol || defined(m, symbol)) return symbol;
    int section = me_sec(m, "__TEXT", "__swift5_typeref", 1, S_REGULAR);
    me_align(m, section, 1);
    me_def_here(m, symbol, section, true, true, true);
    me_emit_cstr(m, section, text);
    return symbol;
}

/* The context of a private protocol: names in it cannot be looked up from outside. It is generic over Self. */
static const char *anonymous_context(RtEmit *e, const RtDecl *d, const char *mp, const char *parent,
                                     const RtGenericSig *sig) {
    MeBuilder *m = &e->mod->me;
    int section = e->mod->secs.constg_swiftt;
    char *symbol = arena_copy_cstr(e->arena, mp);
    if (!symbol) { rt_refuse(e, "out of memory"); return NULL; }
    symbol[strlen(symbol) - 2] = '\0';
    if (!(symbol = (char *)(uintptr_t)text_of(e, symbol, "PMXX", "")) || defined(m, symbol)) return symbol;
    const RtRequirement *self = self_requirement(e, d);
    if (!self) return NULL;
    me_align(m, section, 2);
    size_t start = m->secs[section].len;
    me_def_here(m, symbol, section, true, true, true);
    me_emit_u32(m, section, 0xC2);                          /* anonymous, unique, generic */
    me_emit_rel32(m, section, parent, symbol, -4);
    me_emit_u16(m, section, 1);                             /* parameters */
    me_emit_u16(m, section, 1);                             /* requirements */
    me_emit_u16(m, section, 2);                             /* arguments: the type and its table */
    me_emit_u16(m, section, 0);
    me_emit_u32(m, section, 0x80);                          /* a type that is an argument, and padding */
    if (!rt_emit_requirements(e, section, symbol, start, self, 1, sig)) return NULL;
    if (m->secs[section].len != start + 32) {
        rt_refuse(e, "%s: unexpected size of a context (needs %s)", d->name, mp);
        return NULL;
    }
    return symbol;
}

static bool emit_reflection(RtEmit *e, const ConfProtocol *p, const char *mp) {
    MeBuilder *m = &e->mod->me;
    int section = e->mod->secs.fieldmd;
    const RtDecl **list = ARENA_ALLOC(e->arena, const RtDecl *);
    RtType *any = ARENA_ALLOC(e->arena, RtType);
    if (!list || !any) return rt_refuse(e, "out of memory");
    list[0] = p->decl;
    any->kind = RT_TY_EXISTENTIAL;
    any->protos = list;
    any->nprotos = 1;
    const char *symbol = rt_type_symbol(e, any, "MF"), *type = protocol_name(e, mp), *super = NULL;
    if (!symbol || !type) return false;
    const RtType *superclass = superclass_of(p->decl, p->reqs, p->nreqs);
    if (superclass && !(super = rt_typeref(e, superclass, NULL))) return false;
    if (defined(m, symbol)) return true;
    me_align(m, section, 2);
    me_def_here(m, symbol, section, false, false, false);
    me_emit_rel32(m, section, type, symbol, 0);
    if (super) me_emit_rel32(m, section, super, symbol, -4);
    else me_emit_u32(m, section, 0);
    me_emit_u16(m, section, p->decl->class_bound ? 5 : 4);  /* class protocol, protocol */
    me_emit_u16(m, section, 12);                            /* size of a field record */
    me_emit_u32(m, section, 0);                             /* no fields */
    return true;
}

static bool in_code(const RtDecl *d) { return d->parent->kind == RT_DECL_BODY; }

static bool check(RtEmit *e, const ConfProtocol *p) {
    const RtDecl *d = p->decl;
    if (d->kind != RT_DECL_PROTOCOL || !d->name || !d->parent) return rt_refuse(e, "not a protocol of a module");
    if (d->is_objc) return rt_refuse(e, "%s: Objective-C protocols have another form", d->name);
    if (d->is_marker) return rt_refuse(e, "%s: marker protocols do not exist at run time", d->name);
    if (visible_access(d) < RT_ACCESS_INTERNAL && !d->discriminator && d->access < RT_ACCESS_INTERNAL && !in_code(d))
        return rt_refuse(e, "%s: private protocol without a discriminator", d->name);
    for (size_t i = 0; i < p->nreqs; i++)
        if (!p->reqs[i].subject) return rt_refuse(e, "%s: requirement without a subject", d->name);
    for (size_t i = 0; i < p->nmembers; i++) {
        const ConfRequirement *r = &p->members[i];
        if (!r->member || r->member->parent != d) return rt_refuse(e, "%s: member of another declaration", d->name);
    }
    return true;
}

bool conf_emit_protocol(RtEmit *e, const ConfProtocol *p) {
    return conf_emit_protocol_using(e, p, NULL);
}

bool conf_emit_protocol_using(RtEmit *e, const ConfProtocol *p, const ConfProtocolCode *code) {
    const RtDecl *d = p->decl;
    MeBuilder *m = &e->mod->me;
    int section = e->mod->secs.constg_swiftt;
    if (!check(e, p)) return false;
    const char *mp = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!mp) return false;
    if (defined(m, mp)) return true;

    /* Only what other modules can see has to stay compatible and may grow with defaults. */
    bool resilient = p->evolves && visible_access(d) >= RT_ACCESS_PACKAGE;
    size_t count = 0;
    const ConfEntry *entries = conf_entries(e, p, &count);
    const RtGenericSig *sig = self_signature(e, d);
    if (!entries || !sig) return false;
    if (count > UINT32_MAX / 8 - 64) return rt_refuse(e, "%s: too many requirements", d->name);

    /* Whatever the descriptor points to comes first, because the descriptor has to be in one piece. */
    cg_mod_ensure_header(e->mod);
    const RtDecl *parent = d->parent;
    /* Nested protocols are never generic, so an extension in the module of the type adds nothing to it. */
    while (parent->kind == RT_DECL_EXTENSION && module_of(parent) == module_of(parent->extended)) parent = parent->extended;
    const char *context = rt_emit_context(e, parent);
    if (context && (in_code(d) || (d->access < RT_ACCESS_INTERNAL && visible_access(parent) >= RT_ACCESS_INTERNAL)))
        context = anonymous_context(e, d, mp, context, sig);
    const char *name = local_string(e, d->name);
    const char *names = assoc_names(e, p, entries, count);
    const char *self_ref = p->inverse ? rt_typeref(e, sig->reqs[0].subject, NULL) : NULL;
    const char **defaults = ARENA_ALLOC_N(e->arena, const char *, count + 1);
    if (!context || !name || (p->inverse && !self_ref) || !defaults || e->error) return rt_refuse(e, "out of memory");
    for (size_t i = 0; i < count; i++) {
        const ConfEntry *x = &entries[i];
        if (!resilient) continue;
        if (x->kind == CONF_E_ASSOC_TYPE && p->assocs[x->index].default_type) {
            defaults[i] = protocol_typeref(e, p->assocs[x->index].default_type, sig);
            if (!defaults[i]) return false;
        } else if (x->kind == CONF_E_ASSOC_CONFORMANCE) {
            if (!default_conformance(e, p, x, sig, code, &defaults[i])) return false;
        } else if (x->kind == CONF_E_MEMBER) {
            defaults[i] = p->members[x->index].resilient_default;
        }
    }

    Linkage l = linkage_of(e, d);
    uint32_t flags = PROTO_CONTEXT;
    if (!d->class_bound) flags |= PROTO_ANY_TYPE;
    if (resilient) flags |= PROTO_RESILIENT;
    me_align(m, section, 2);
    size_t start = m->secs[section].len;
    define(m, mp, section, start, l, false);
    me_emit_u32(m, section, flags);
    me_emit_rel32(m, section, context, mp, -4);
    me_emit_rel32(m, section, name, mp, -8);
    me_emit_u32(m, section, 0);                             /* number of requirement signature records, below */
    me_emit_u32(m, section, (uint32_t)count);
    if (names) me_emit_rel32(m, section, names, mp, -20);
    else me_emit_u32(m, section, 0);

    size_t records = m->secs[section].len;
    if (p->nreqs && !rt_emit_requirements(e, section, mp, start, p->reqs, p->nreqs, sig)) return false;
    if (p->inverse) {
        me_emit_u32(m, section, 5u);
        me_emit_rel32(m, section, self_ref, mp, -(int32_t)(m->secs[section].len - start));
        me_emit_u16(m, section, 0);
        me_emit_u16(m, section, (uint16_t)p->inverse);
    }
    size_t bytes = m->secs[section].len - records;
    if (!me_ok(m)) return rt_refuse(e, "%s", me_error(m));
    if (bytes % 12 || bytes / 12 > p->nreqs + (p->inverse ? 1u : 0u))
        return rt_refuse(e, "%s: requirement signature is not in one piece", d->name);
    uint32_t nrecords = (uint32_t)(bytes / 12);
    memcpy(m->secs[section].data + start + 12, &nrecords, 4);

    /* Other modules find a requirement as the distance from here, one record before the first. */
    if (count) {
        const char *base = rt_symbol(e, d, RT_SYM_PROTOCOL_REQS_BASE);
        if (!base) return false;
        define(m, base, section, m->secs[section].len - 8, l, true);
    }
    for (size_t i = 0; i < count; i++) {
        size_t at = m->secs[section].len;
        if (entries[i].kind != CONF_E_MEMBER || p->evolves) define(m, entries[i].descriptor, section, at, l, true);
        me_emit_u32(m, section, entry_flags(p, &entries[i]));
        /* The low bit tells that it is a string and not a function. */
        int32_t tag = entries[i].kind != CONF_E_MEMBER;
        if (defaults[i]) me_emit_rel32(m, section, defaults[i], mp, tag - (int32_t)(at + 4 - start));
        else me_emit_u32(m, section, 0);
    }

    /* The list by which the runtime finds protocols by name. */
    int list = me_sec(m, "__TEXT", "__swift5_protos", 2, S_REGULAR);
    char *stem = arena_copy_cstr(e->arena, mp + 1);
    if (!stem) return rt_refuse(e, "out of memory");
    stem[strlen(stem) - 2] = '\0';
    const char *record = text_of(e, "l_", stem, "Hr");
    if (!record) return false;
    me_align(m, list, 2);
    me_def_here(m, record, list, false, false, false);
    me_emit_rel32(m, list, mp, record, 0);

    if (!emit_reflection(e, p, mp)) return false;
    if (p->evolves && visible_access(d) >= RT_ACCESS_INTERNAL) {
        for (size_t i = 0; i < count; i++) {
            if (entries[i].kind != CONF_E_MEMBER) continue;
            if (code ? !code->dispatch(code->with, entries[i].index) : !conf_emit_dispatch_thunk(e, p, i)) return false;
        }
    }
    return me_ok(m) || rt_refuse(e, "%s", me_error(m));
}
