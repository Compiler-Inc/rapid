/* build_conform.c: superclasses and conformances. See build_resolve.h.
 *
 * Every type gets one entry for each protocol, in this order of preference: stated, derived for
 * an enum, implied by a stated one, added by the language or by importing. What a superclass
 * conforms to is not repeated unless the class states it again. */
#include "build_resolve.h"

#include <stdlib.h>

typedef struct Entry {
    SdkDeclId protocol, by, source;     /* `source`: the stated protocol that implies this one */
    bool conditional, unavailable, implied;
    bool listed;                        /* the text of a header type lists it, wherever it is stated */
} Entry;

typedef struct Known {                  /* protocols that the rules below name */
    SdkDeclId copyable, escapable, bitwise, sendable, equatable, hashable, raw;
    SdkDeclId newtype, stored_error, error_code, cf_object, actor;
} Known;

typedef struct Conform {
    Resolver *r;
    Known k;
    NumMap pairs;                       /* (type or protocol, protocol) */
    uint32_t *slot, *slot_owner;        /* of protocols: entry of the type at hand */
    uint8_t *state;
    Entry *entries;
    uint32_t count, cap;
} Conform;

static uint64_t pair(SdkDeclId a, SdkDeclId b) { return (uint64_t)a << 32 | b; }

static void *need(void *p) {
    if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    return p;
}

/* ---- Protocols ---- */

static const IdList no_ids = { NULL, 0, 0 };

const IdList *protocol_closure(const Resolver *r, SdkDeclId p) {
    return r->closure ? &r->closure[p] : &no_ids;
}

bool protocol_inherits(const Resolver *r, SdkDeclId p, SdkDeclId q) {
    uint32_t v = 0;
    return num_get(&r->inherits, pair(p, q), &v);
}

static void close_protocol(Resolver *r, SdkDeclId p) {
    IdList *all = &r->closure[p];
    uint32_t now = ++r->stamp_now;
    r->stamp[p] = now;
    for (uint32_t i = 0; i <= all->count; i++) {
        const IdList *up = decl_supers(r, i ? all->items[i - 1] : p);
        for (uint32_t k = 0; k < up->count; k++) {
            SdkDeclId q = up->items[k];
            if (r->b->decls[q].kind != DECL_PROTOCOL || r->stamp[q] == now) continue;
            r->stamp[q] = now;
            sdk_build_push(&all->items, &all->count, &all->cap, q);
            num_put(&r->inherits, pair(p, q), 1);
        }
    }
}

static void close_protocols(Resolver *r) {
    uint32_t n = r->b->decl_count;
    r->closure = need(calloc(n, sizeof(IdList)));
    for (uint32_t i = 1; i < n; i++)
        if (decl_is_nominal(r->b->decls[i].kind)) decl_supers(r, i);
    for (uint32_t i = 1; i < n; i++)
        if (r->b->decls[i].kind == DECL_PROTOCOL) close_protocol(r, i);
}

/* ---- Entries of one type ---- */

static Entry *find_entry(const Conform *c, SdkDeclId n, SdkDeclId protocol) {
    return c->slot_owner[protocol] == n ? &c->entries[c->slot[protocol]] : NULL;
}

static void add_entry(Conform *c, SdkDeclId n, Entry e) {
    if (c->count == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->entries = need(realloc(c->entries, c->cap * sizeof(Entry)));
    }
    c->slot_owner[e.protocol] = n;
    c->slot[e.protocol] = c->count;
    c->entries[c->count++] = e;
}

enum { PAIR_KNOWN = 1, PAIR_UNAVAILABLE = 2 };

static bool super_conforms(const Conform *c, SdkDeclId n, SdkDeclId protocol) {
    uint32_t v = 0;
    for (SdkDeclId s = c->r->b->decls[n].superclass; s; s = c->r->b->decls[s].superclass)
        if (num_get(&c->pairs, pair(s, protocol), &v)) return true;
    return false;
}

/* `class B: A, @unchecked Sendable`, and A is Sendable: B only inherits it. */
static bool repeats_sendable(const Conform *c, SdkDeclId n, SdkDeclId protocol) {
    uint32_t v = 0;
    if (protocol != c->k.sendable) return false;
    for (SdkDeclId s = c->r->b->decls[n].superclass; s; s = c->r->b->decls[s].superclass)
        if (num_get(&c->pairs, pair(s, protocol), &v)) return v == PAIR_KNOWN;
    return false;
}

/* Added by the language or by importing, when nothing else gives it. */
static void add_implicit(Conform *c, SdkDeclId n, SdkDeclId protocol) {
    if (!protocol || protocol == n || find_entry(c, n, protocol) || super_conforms(c, n, protocol)) return;
    add_entry(c, n, (Entry){ .protocol = protocol, .by = n });
}

/* One that is implied counts as implied, whatever order they are added in. */
static void add_implicit_all(Conform *c, SdkDeclId n, SdkDeclId protocol) {
    if (!protocol) return;
    add_implicit(c, n, protocol);
    const IdList *up = protocol_closure(c->r, protocol);
    for (uint32_t i = 0; i < up->count; i++) {
        SdkDeclId q = up->items[i];
        if (q == n || find_entry(c, n, q) || super_conforms(c, n, q)) continue;
        add_entry(c, n, (Entry){ .protocol = q, .by = n, .source = protocol, .implied = true });
    }
}

/* ---- Conditions ---- */

static bool only_suppressed(const AstType *t) {
    if (t->kind == TYPE_SUPPRESSED) return true;
    if (t->kind != TYPE_COMPOSITION) return false;
    for (uint32_t i = 0; i < t->as.comp.type_count; i++)
        if (!only_suppressed(t->as.comp.types[i])) return false;
    return true;
}

static uint32_t count_suppressed(const AstType *t) {
    if (!t) return 0;
    if (t->kind == TYPE_SUPPRESSED) return 1;
    uint32_t n = 0;
    if (t->kind == TYPE_COMPOSITION)
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) n += count_suppressed(t->as.comp.types[i]);
    return n;
}

static uint32_t suppressed_in_where(const AstWhereClause *w) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < w->req_count; i++)
        if (w->reqs[i].kind == REQ_CONFORM) n += count_suppressed(w->reqs[i].rhs);
    return n;
}

/* A type that allows arguments without Copyable demands it in each extension that does not
 * allow the same again: then the conformance has a condition that is not written. */
static bool is_conditional(const Resolver *r, SdkDeclId n, SdkDeclId by) {
    const SdkBuildDecl *d = &r->b->decls[n], *e = &r->b->decls[by];
    if (e->kind != DECL_EXTENSION || !e->ast) return false;
    const AstWhereClause *w = &e->ast->as.type_decl.where_clause;
    for (uint32_t i = 0; i < w->req_count; i++)
        if (w->reqs[i].kind != REQ_CONFORM || !only_suppressed(w->reqs[i].rhs)) return true;
    const AstType *t = e->ast->as.type_decl.ext_type;
    if (t && t->kind == TYPE_NAMED && t->as.named.generic_arg_count) return true;
    if (!d->ast || d->kind == DECL_PROTOCOL) return false;
    uint32_t allowed = suppressed_in_where(&d->ast->as.type_decl.where_clause);
    const AstGenericClause *g = &d->ast->as.type_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) allowed += count_suppressed(g->params[i].constraint);
    return allowed > suppressed_in_where(w);
}

/* ---- Stated and implied ---- */

typedef struct Stated { bool no_copyable, no_escapable, no_sendable, no_bitwise; } Stated;

static void add_stated(Conform *c, SdkDeclId n, SdkDeclId by, Stated *out) {
    Resolver *r = c->r;
    const SdkBuildDecl *d = &r->b->decls[by];
    if (!d->ast) return;
    Scope s;
    Ctx ctx;
    ConstraintList list = { 0 };
    inherit_ctx(r, by, &s, &ctx);
    for (uint32_t i = 0; i < d->ast->as.type_decl.inherit_count; i++)
        expand_constraint(r, &ctx, d->ast->as.type_decl.inherits[i], false, 0, &list);
    bool conditional = is_conditional(r, n, by), unavailable = d->flags & SDK_DECL_UNAVAILABLE;
    for (uint32_t i = 0; i < list.count; i++) {
        SdkDeclId p = list.items[i].decl;
        if (list.items[i].suppressed) {
            out->no_copyable |= p == c->k.copyable;
            out->no_escapable |= p == c->k.escapable;
            out->no_sendable |= p == c->k.sendable;
            out->no_bitwise |= p == c->k.bitwise;
            continue;
        }
        if (r->b->decls[p].kind != DECL_PROTOCOL || p == n || repeats_sendable(c, n, p)) continue;
        Entry *old = find_entry(c, n, p), e = { p, by, SDK_NONE, conditional, unavailable && by != n, false,
                                               by == n && d->from_clang_text && !r->b->decls[p].from_clang_text };
        if (!old) add_entry(c, n, e);
        else if ((old->unavailable && !e.unavailable) || (old->listed && !e.listed)) *old = e;
    }
    free(list.items);
}

static bool is_own(const Conform *c, SdkDeclId n, const Entry *e) {
    return c->r->b->decls[e->by].module == c->r->b->decls[n].module;
}

/* Does another stated entry for `q` rule out entry `i`: is its protocol inherited by that of `i`? */
static bool is_ruled_out(const Conform *c, SdkDeclId n, uint32_t i, uint32_t stated, SdkDeclId q) {
    const Entry *e = &c->entries[i];
    for (uint32_t k = 0; k < stated; k++) {
        const Entry *o = &c->entries[k];
        if (k != i && (is_own(c, n, o) || !is_own(c, n, e)) && (e->unavailable || !o->unavailable) && protocol_inherits(c->r, o->protocol, q) &&
            protocol_inherits(c->r, e->protocol, o->protocol)) return true;
    }
    return false;
}

/* Of two sources that are not ruled out: that of the type's own module, which does not know the
 * other one; without conditions; the first in the file. */
static bool better_source(const Conform *c, SdkDeclId n, const Entry *a, const Entry *b) {
    const SdkBuildDecl *x = &c->r->b->decls[a->by], *y = &c->r->b->decls[b->by];
    if (is_own(c, n, a) != is_own(c, n, b)) return is_own(c, n, a);
    if (a->unavailable != b->unavailable) return b->unavailable;
    if (a->conditional != b->conditional) return b->conditional;
    return x->module == y->module && x->from_clang_text == y->from_clang_text && x->src_start < y->src_start;
}

/* What a header type gets by importing is not implied by an extension. */
static bool from_import(const Conform *c, SdkDeclId n, SdkDeclId p) {
    const SdkForeign *f = c->r->b->decls[n].foreign;
    const Known *k = &c->k;
    if (f && (f->kind == SDK_FOREIGN_NEWTYPE || f->kind == SDK_FOREIGN_ERROR_ENUM || f->kind == SDK_FOREIGN_CF_CLASS)) return true;
    return p == k->equatable || p == k->hashable || p == k->raw || p == k->sendable || p == k->bitwise;
}

static void add_implied(Conform *c, SdkDeclId n) {
    uint32_t stated = c->count;
    for (uint32_t i = 0; i < stated; i++) {
        const IdList *up = protocol_closure(c->r, c->entries[i].protocol);
        for (uint32_t k = 0; k < up->count; k++) {
            SdkDeclId q = up->items[k];
            Entry *old = find_entry(c, n, q), src = c->entries[i];
            bool replace = old && old->listed && !src.listed && !from_import(c, n, q);
            if (q == n || (old && !old->implied && !replace) || is_ruled_out(c, n, i, stated, q)) continue;
            Entry e = { q, src.by, src.protocol, src.conditional, src.unavailable, true, false };
            if (!old) {
                if (!super_conforms(c, n, q)) add_entry(c, n, e);
            } else if (replace || better_source(c, n, &e, old)) {
                *old = e;
            }
        }
    }
}

/* ---- Added by the language ---- */

static bool has_payload(const SdkBuildDecl *d) {
    return d->ast && d->element < d->ast->as.enum_case.elem_count &&
           d->ast->as.enum_case.elems[d->element].has_assoc_params;
}

static bool has_raw_type(Resolver *r, SdkDeclId n) {
    const SdkBuildDecl *d = &r->b->decls[n];
    if (!d->ast || !d->ast->as.type_decl.inherit_count) return false;
    Scope s;
    Ctx c;
    inherit_ctx(r, n, &s, &c);
    SdkDeclId t = ref_nominal(r, resolve_type(r, &c, d->ast->as.type_decl.inherits[0], false));
    return t && r->b->decls[t].kind != DECL_PROTOCOL;
}

static void add_for_enum(Conform *c, SdkDeclId n) {
    const SdkBuildDecl *d = &c->r->b->decls[n];
    uint32_t cases = 0, payloads = 0;
    for (uint32_t i = 0; i < d->member_count; i++) {
        const SdkBuildDecl *m = &c->r->b->decls[d->members[i]];
        if (m->kind != DECL_ENUM_CASE) continue;
        cases++;
        payloads += has_payload(m);
    }
    bool raw = has_raw_type(c->r, n);
    if (raw) add_implicit(c, n, c->k.raw);
    if (!raw && (!cases || payloads)) return;
    add_implicit(c, n, c->k.equatable);
    add_implicit(c, n, c->k.hashable);
}

static void add_for_foreign(Conform *c, SdkDeclId n) {
    const SdkBuildDecl *d = &c->r->b->decls[n];
    if (!d->foreign) return;
    switch (d->foreign->kind) {
        case SDK_FOREIGN_NEWTYPE: add_implicit_all(c, n, c->k.newtype); break;
        case SDK_FOREIGN_ERROR_ENUM:
            add_implicit_all(c, n, d->kind == DECL_ENUM ? c->k.error_code : c->k.stored_error);
            break;
        case SDK_FOREIGN_CF_CLASS: add_implicit_all(c, n, c->k.cf_object); break;
        default: break;
    }
}

/* What the symbol graph lists for a type of a header and nothing above gives: Sendable of main actor
 * classes, BitwiseCopyable of C structs, protocols that the interface hides. */
static void add_listed(Conform *c, SdkDeclId n) {
    const SdkBuildDecl *d = &c->r->b->decls[n];
    uint32_t from = c->count;
    for (const char *s = d->from_clang_text && d->conformances ? d->conformances : ""; *s;) {
        size_t len = strcspn(s, " ");
        const char *colon = memchr(s, ':', len);
        StrView usr = colon ? sv_make(colon + 1, (uint32_t)(s + len - colon - 1)) : sv_empty();
        uint32_t p = SDK_NONE;
        if (sdk_map_get(&c->r->usrs, usr, &p) && c->r->b->decls[p].kind == DECL_PROTOCOL) add_implicit(c, n, p);
        else sdk_build_report(c->r->b, d->module, "conformance", arena_copy_sv(&c->r->b->arena, usr).ptr, "no protocol has this usr");
        s += len + (s[len] == ' ');
    }
    for (uint32_t i = from; i < c->count; i++)
        for (uint32_t k = from; k < c->count && !c->entries[i].implied; k++)
            if (protocol_inherits(c->r, c->entries[k].protocol, c->entries[i].protocol)) {
                c->entries[i].implied = true;
                c->entries[i].source = c->entries[k].protocol;
            }
}

static void add_language(Conform *c, SdkDeclId n, const Stated *s) {
    const SdkBuildDecl *d = &c->r->b->decls[n];
    if (d->kind == DECL_ACTOR) add_implicit_all(c, n, c->k.actor);
    add_for_foreign(c, n);
    if (n == c->k.copyable || n == c->k.escapable) return;
    if (!s->no_copyable) add_implicit(c, n, c->k.copyable);
    if (!s->no_escapable) add_implicit(c, n, c->k.escapable);
}

/* ---- All types ---- */

static void find_superclass(Conform *c, SdkDeclId n) {
    SdkBuildDecl *d = &c->r->b->decls[n];
    if (d->kind != DECL_CLASS && d->kind != DECL_ACTOR) return;
    const IdList *up = decl_supers(c->r, n);
    for (uint32_t i = 0; i < up->count && !d->superclass; i++)
        if (c->r->b->decls[up->items[i]].kind == DECL_CLASS && up->items[i] != n) d->superclass = up->items[i];
}

static void emit(Conform *c, SdkDeclId n) {
    for (uint32_t i = 0; i < c->count; i++) {
        const Entry *e = &c->entries[i];
        SdkConformance out = { .nominal = n, .protocol = e->protocol, .decl = e->by, .witness_table = "",
                               .descriptor = "", .is_conditional = e->conditional, .is_implied = e->implied,
                               .is_unavailable = e->unavailable };
        sdk_build_add_conformance(c->r->b, &out);
        num_put(&c->pairs, pair(n, e->protocol), e->unavailable ? PAIR_UNAVAILABLE : PAIR_KNOWN);
    }
}

/* Superclasses first: what they conform to is not repeated. */
static void conform(Conform *c, SdkDeclId n) {
    if (c->state[n]) return;
    c->state[n] = 1;
    find_superclass(c, n);
    SdkDeclId up = c->r->b->decls[n].superclass;
    if (up && c->state[up] == 1) {
        sdk_build_report(c->r->b, c->r->b->decls[n].module, "class", c->r->b->decls[n].name, "is its own superclass");
        c->r->b->decls[n].superclass = SDK_NONE;
    } else if (up) {
        conform(c, up);
    }
    Stated s = { false, false, false, false };
    c->count = 0;
    add_stated(c, n, n, &s);
    for (SdkDeclId e = c->r->first_ext[n]; e; e = c->r->next_ext[e]) add_stated(c, n, e, &s);
    if (c->r->b->decls[n].kind == DECL_ENUM) add_for_enum(c, n);
    add_implied(c, n);
    add_language(c, n, &s);
    add_listed(c, n);
    emit(c, n);
    c->state[n] = 2;
}

static void sort_by_nominal(SdkBuild *b) {
    uint32_t *start = need(calloc((size_t)b->decl_count + 1, sizeof(uint32_t)));
    SdkConformance *out = need(malloc(((size_t)b->conformance_count + 1) * sizeof(*out)));
    for (uint32_t i = 0; i < b->conformance_count; i++) start[b->conformances[i].nominal + 1]++;
    for (uint32_t i = 0; i < b->decl_count; i++) start[i + 1] += start[i];
    for (uint32_t i = 0; i < b->conformance_count; i++) out[start[b->conformances[i].nominal]++] = b->conformances[i];
    memcpy(b->conformances, out, b->conformance_count * sizeof(*out));
    free(out);
    free(start);
}

static Known find_known(Resolver *r) {
    return (Known){
        .copyable = module_type(r, "Swift", "Copyable"), .escapable = module_type(r, "Swift", "Escapable"),
        .bitwise = module_type(r, "Swift", "BitwiseCopyable"), .sendable = module_type(r, "Swift", "Sendable"),
        .equatable = module_type(r, "Swift", "Equatable"), .hashable = module_type(r, "Swift", "Hashable"),
        .raw = module_type(r, "Swift", "RawRepresentable"),
        .newtype = module_type(r, "Swift", "_SwiftNewtypeWrapper"),
        .stored_error = module_type(r, "Foundation", "_BridgedStoredNSError"),
        .error_code = module_type(r, "Foundation", "_ErrorCodeProtocol"),
        .cf_object = module_type(r, "CoreFoundation", "_CFObject"),
        .actor = module_type(r, "_Concurrency", "Actor"),
    };
}

void conformances_build(Resolver *r) {
    close_protocols(r);
    Conform c = { .r = r, .k = find_known(r) };
    uint32_t n = r->b->decl_count;
    c.slot = need(calloc(n, sizeof(uint32_t)));
    c.slot_owner = need(calloc(n, sizeof(uint32_t)));
    c.state = need(calloc(n, 1));
    for (uint32_t i = 1; i < n; i++)
        if (decl_is_nominal(r->b->decls[i].kind)) conform(&c, i);
    if (r->b->conformance_count) sort_by_nominal(r->b);
    free(c.slot);
    free(c.slot_owner);
    free(c.state);
    free(c.entries);
    num_free(&c.pairs);
}
