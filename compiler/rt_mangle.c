/*
 * rt_mangle.c — symbol names and type references for descriptions (rt_type.h).
 *
 * One mangler writes both: a symbol is plain text, a type reference may also hold symbolic references, five bytes that
 * point at the descriptor of a type or protocol. Substitutions, words and names have no fixed limits, apart from the 26
 * words that the language's own mangling remembers.
 */
#include "rt_shape.h"
#include "rt_source.h"

#include <stdio.h>

/* ---- State ---- */

typedef struct {
    const char *text;
    size_t len;
} Word;

typedef struct {
    size_t offset;                  /* of the five bytes in the text */
    const RtDecl *decl;             /* its descriptor, or */
    const char *symbol;             /* this one, which is no type's, or */
    const RtType *shaped;           /* the shape of this type */
} SymRef;

/* What a substitution stands for: a declaration, a name or a type. */
typedef struct {
    const RtDecl *decl;
    const char *name;
    const RtType *type;
} Sub;

typedef struct {
    RtEmit *e;
    char *buf;
    size_t len, cap;
    Word words[26];
    size_t nwords;
    Sub *subs;
    size_t nsubs, subs_cap;
    uint32_t *sub_ht;               /* 1-based indices for decl/name subs when nsubs >= 8 */
    size_t sub_ht_cap;
    uint32_t *type_subs;            /* indices of type subs in subs[] */
    size_t ntype_subs, type_subs_cap;
    SymRef *refs;
    size_t nrefs, refs_cap;
    bool is_key;                    /* for rt_type_key */
    bool symbolic;                  /* write symbolic references where the runtime takes them */
    bool no_markers;                /* leave out protocols that the runtime does not know */
    bool no_inverse;                /* leave out inverse context on parent nominal types */
    const RtGenericSig *sig;        /* that dependent types belong to, or NULL */
    bool in_signature;              /* types are written as they are, not as what `sig` makes of them */
    size_t merge_at, merge_len;     /* the last one-letter substitution, for writing AB as AbC and AA as A2A */
    unsigned merge_count;
    bool merge_std;
    bool in_body;                   /* gave up: it names what code declares or gives, see RtEmit.spell */
} Mangler;

static void *grow(Mangler *m, void *old, size_t n, size_t *cap, size_t size) {
    if (n < *cap) return old;
    size_t want = *cap ? *cap * 2u : 16u;
    void *p = arena_alloc_zero(m->e->arena, want * size, 16);
    if (n) memcpy(p, old, n * size);
    *cap = want;
    return p;
}

static void put_bytes(Mangler *m, const char *s, size_t n) {
    if (m->len + n + 1u > m->cap) {
        size_t cap = m->cap ? m->cap * 2u : 128u;
        while (cap < m->len + n + 1u) cap *= 2u;
        char *p = (char *)arena_alloc(m->e->arena, cap, 1);
        if (m->len) memcpy(p, m->buf, m->len);
        m->buf = p;
        m->cap = cap;
    }
    memcpy(m->buf + m->len, s, n);
    m->len += n;
    m->buf[m->len] = '\0';
}

static void put(Mangler *m, const char *s) { put_bytes(m, s, strlen(s)); }

static void put_number(Mangler *m, size_t n) {
    char t[24];
    size_t i = sizeof(t);
    do {
        t[--i] = (char)('0' + (n % 10u));
        n /= 10u;
    } while (n);
    put_bytes(m, t + i, sizeof(t) - i);
}

/* 0 is "_", 1 is "0_", 2 is "1_" */
static void put_index(Mangler *m, size_t i) {
    if (i) put_number(m, i - 1u);
    put(m, "_");
}

/* ---- Identifiers ---- */

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool is_plain(char c) { return c == '_' || c == '$' || is_digit(c) || (c >= 'a' && c <= 'z') || is_upper(c); }

/* Punycode with the letters of the mangling: a-z for 0-25 and A-J for 26-35, '_' as delimiter. */
static bool put_punycode(Mangler *m, const char *s, size_t n) {
    uint32_t *cp = ARENA_ALLOC_N(m->e->arena, uint32_t, n);
    size_t count = 0;
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i];
        unsigned more = c < 0x80 ? 0 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        uint32_t v = c < 0x80 ? c : c >= 0xF0 ? c & 7u : c >= 0xE0 ? c & 15u : c & 31u;
        if (i + more >= n + (more == 0)) return rt_refuse(m->e, "name that is not valid UTF-8");
        i++;
        while (more--) v = v << 6 | ((unsigned char)s[i++] & 63u);
        cp[count++] = v < 0x80 && !is_plain((char)v) ? v + 0xD800u : v;   /* a symbol cannot hold it */
    }
    char *out = (char *)arena_alloc(m->e->arena, n * 8u + 16u, 1);
    size_t len = 0;
    for (size_t i = 0; i < count; i++)
        if (cp[i] < 0x80) out[len++] = (char)cp[i];
    size_t basic = len, h = len;
    if (basic) out[len++] = '_';
    uint32_t next = 128, delta = 0, bias = 72;
    while (h < count) {
        uint32_t min = 0x10FFFF;
        for (size_t i = 0; i < count; i++)
            if (cp[i] >= next && cp[i] < min) min = cp[i];
        delta += (min - next) * (uint32_t)(h + 1u);
        next = min;
        for (size_t i = 0; i < count; i++) {
            if (cp[i] < next) delta++;
            if (cp[i] != next) continue;
            uint32_t q = delta;
            for (uint32_t k = 36;; k += 36) {
                uint32_t t = k <= bias ? 1u : k >= bias + 26u ? 26u : k - bias;
                uint32_t digit = q < t ? q : t + (q - t) % (36u - t);
                out[len++] = (char)(digit < 26u ? 'a' + digit : 'A' + digit - 26u);
                if (q < t) break;
                q = (q - t) / (36u - t);
            }
            delta = h == basic ? delta / 700u : delta / 2u;
            delta += delta / (uint32_t)(h + 1u);
            uint32_t k = 0;
            while (delta > 455u) {
                delta /= 35u;
                k += 36u;
            }
            bias = k + 36u * delta / (delta + 38u);
            delta = 0;
            h++;
        }
        delta++;
        next++;
    }
    put(m, "00");
    put_number(m, len);
    if (is_digit(out[0]) || out[0] == '_') put(m, "_");
    put_bytes(m, out, len);
    return true;
}

/* A name, with words that occurred before replaced by letters. */
static bool put_new_ident(Mangler *m, const char *s) {
    size_t n = strlen(s);
    bool plain = n > 0;
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)s[i] >= 0x80) return put_punycode(m, s, n);
        plain &= is_plain(s[i]);
    }
    if (n > 2 && s[0] == '`' && s[n - 1u] == '`') return put_punycode(m, s, n);     /* `two words`, `2nd` */
    if (!plain || is_digit(s[0])) return rt_refuse(m->e, "name '%s' that is no plain identifier", s);
    struct Use { size_t at; int word; };
    struct Use stack_uses[32];
    const size_t need_uses = n / 2u + 2u;
    struct Use *uses = need_uses <= 32u ? stack_uses : ARENA_ALLOC_N(m->e->arena, struct Use, need_uses);
    size_t nuses = 0, start = 0;
    bool inside = false;
    for (size_t i = 0; i <= n; i++) {
        char c = s[i];      /* NUL at the end */
        if (inside && (c == '_' || c == '\0' || (!is_upper(s[i - 1u]) && is_upper(c)))) {
            size_t len = i - start;
            int found = -1;
            for (size_t w = 0; w < m->nwords && found < 0; w++)
                if (m->words[w].len == len && memcmp(m->words[w].text, s + start, len) == 0) found = (int)w;
            if (found >= 0) {
                /* one-letter words are never remembered, so a use covers two or more characters */
                uses[nuses].at = start;
                uses[nuses++].word = found;
            } else if (len >= 2 && m->nwords < 26) {
                m->words[m->nwords].text = arena_copy_bytes(m->e->arena, s + start, len);
                m->words[m->nwords++].len = len;
            }
            inside = false;
        }
        if (!inside && c != '\0' && c != '_' && !is_digit(c)) {
            inside = true;
            start = i;
        }
    }
    if (nuses) put(m, "0");
    size_t at = 0;
    for (size_t u = 0; u <= nuses; u++) {
        size_t stop = u < nuses ? uses[u].at : n;
        if (at < stop) {
            put_number(m, stop - at);
            /* a piece that starts with a digit could not be told from its length */
            if (is_digit(s[at])) return rt_refuse(m->e, "name '%s' with a digit after a repeated word", s);
            put_bytes(m, s + at, stop - at);
            at = stop;
        }
        if (u == nuses) break;
        at += m->words[uses[u].word].len;
        char letter = (char)((u + 1u < nuses ? 'a' : 'A') + uses[u].word);
        put_bytes(m, &letter, 1);
        if (u + 1u == nuses && at == n) put(m, "0");
    }
    return true;
}

/* ---- Substitutions ---- */

/* Write a one-letter substitution, joined with the one before it if that is possible. `lead` is 'A' or 'S'. */
static void put_sub_letter(Mangler *m, char letter, char lead) {
    bool std = lead == 'S';
    if (m->merge_count && m->merge_count < 2048u && m->len == m->merge_at + m->merge_len && m->merge_std == std) {
        char last = m->buf[m->len - 1u];
        if (last != letter && !std) {
            m->buf[m->len - 1u] = (char)(last - 'A' + 'a');
            m->merge_at = m->len;
            m->merge_len = 1;
            m->merge_count = 1;
            put_bytes(m, &letter, 1);
            return;
        }
        if (last == letter) {
            m->merge_count++;
            m->len = m->merge_at;
            put_number(m, m->merge_count);
            put_bytes(m, &letter, 1);
            m->merge_len = m->len - m->merge_at;
            return;
        }
    }
    put_bytes(m, &lead, 1);
    m->merge_at = m->len;
    m->merge_len = 1;
    m->merge_count = 1;
    m->merge_std = std;
    put_bytes(m, &letter, 1);
}

static void put_sub(Mangler *m, size_t i) {
    if (i < 26) {
        put_sub_letter(m, (char)('A' + i), 'A');
        return;
    }
    put(m, "A");
    put_index(m, i - 26u);
}

static uint32_t sub_hash(const Sub *s) {
    if (s->decl) {
        uint64_t v = (uint64_t)(uintptr_t)s->decl;
        return (uint32_t)((v >> 4) * 2654435761u) ^ 0x517cc1b7u;
    }
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s->name; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static void sub_ht_insert(Mangler *m, size_t idx) {
    const Sub *s = &m->subs[idx];
    if (!s->decl && !s->name) {
        m->type_subs = grow(m, m->type_subs, m->ntype_subs, &m->type_subs_cap, sizeof(*m->type_subs));
        m->type_subs[m->ntype_subs++] = (uint32_t)idx;
        return;
    }
    if (!m->sub_ht_cap) return;
    uint32_t mask = (uint32_t)m->sub_ht_cap - 1u;
    uint32_t slot = sub_hash(s) & mask;
    while (m->sub_ht[slot]) slot = (slot + 1u) & mask;
    m->sub_ht[slot] = (uint32_t)(idx + 1u);
}

static void sub_ht_ensure(Mangler *m) {
    if (m->nsubs < 8u || m->nsubs * 2u < m->sub_ht_cap) return;
    size_t ncap = m->sub_ht_cap ? m->sub_ht_cap * 2u : 64u;
    while (ncap < m->nsubs * 2u) ncap *= 2u;
    m->sub_ht = ARENA_ALLOC_N(m->e->arena, uint32_t, ncap);
    m->sub_ht_cap = ncap;
    m->ntype_subs = 0;
    for (size_t i = 0; i < m->nsubs; i++) sub_ht_insert(m, i);
}

static bool same_sub(const Sub *a, const Sub *b) {
    if (a->decl || b->decl) return a->decl == b->decl;
    if (a->name || b->name) return a->name && b->name && strcmp(a->name, b->name) == 0;
    return rt_type_equal(a->type, b->type);
}

static bool try_sub(Mangler *m, Sub s) {
    if (m->sub_ht_cap) {
        if (s.decl || s.name) {
            uint32_t mask = (uint32_t)m->sub_ht_cap - 1u;
            uint32_t slot = sub_hash(&s) & mask;
            for (; m->sub_ht[slot]; slot = (slot + 1u) & mask) {
                size_t i = (size_t)(m->sub_ht[slot] - 1u);
                if (same_sub(&m->subs[i], &s)) { put_sub(m, i); return true; }
            }
            return false;
        }
        for (size_t k = 0; k < m->ntype_subs; k++) {
            size_t i = m->type_subs[k];
            if (rt_type_equal(m->subs[i].type, s.type)) { put_sub(m, i); return true; }
        }
        return false;
    }
    for (size_t i = 0; i < m->nsubs; i++)
        if (same_sub(&m->subs[i], &s)) {
            put_sub(m, i);
            return true;
        }
    return false;
}

static void add_sub(Mangler *m, Sub s) {
    size_t idx = m->nsubs;
    m->subs = grow(m, m->subs, m->nsubs, &m->subs_cap, sizeof(*m->subs));
    m->subs[m->nsubs++] = s;
    if (m->sub_ht_cap) {
        if (m->nsubs * 2u >= m->sub_ht_cap) sub_ht_ensure(m);
        else sub_ht_insert(m, idx);
    } else if (m->nsubs >= 8u) {
        sub_ht_ensure(m);
    }
}

/* Whole names count as substitutions too. */
static bool put_ident(Mangler *m, const char *s) {
    Sub sub = { NULL, s, NULL };
    if (try_sub(m, sub)) return true;
    add_sub(m, sub);
    return put_new_ident(m, s);
}

static Sub decl_sub(const RtDecl *d) { return (Sub){ d, NULL, NULL }; }
static Sub type_sub(const RtType *t) { return (Sub){ NULL, NULL, t }; }

/* ---- Declarations ---- */

static bool put_type(Mangler *m, const RtType *t);
static bool put_decl(Mangler *m, const RtDecl *d);
static bool put_signature(Mangler *m, const RtGenericSig *sig, const RtGenericSig *outer, size_t inverse_depth);
static bool has_inverse(const RtGenericSig *sig, size_t from_depth);
static void put_inverses(Mangler *m, const RtGenericParam *p, unsigned depth, unsigned index);

static const RtType *root_of(const RtType *t) {
    while (t->kind == RT_TY_ASSOC) t = t->result;
    return t;
}

static bool is_std(const RtDecl *module) { return strcmp(module->name, "Swift") == 0; }

static bool put_module(Mangler *m, const RtDecl *d) {
    if (is_std(d)) put(m, "s");
    else if (strcmp(d->name, "__C") == 0) put(m, "So");
    else if (strcmp(d->name, "__C_Synthesized") == 0) put(m, "SC");
    else return put_ident(m, d->name);
    return true;
}

static const RtDecl *module_of(const RtDecl *d) {
    while (d->kind != RT_DECL_MODULE) d = d->parent;
    return d;
}

/* Members of a type with a parameter that need not be copyable are named as if they were in an extension that says so. */
static bool put_inverse_context(Mangler *m, const RtDecl *p) {
    if (m->no_inverse || p->kind == RT_DECL_PROTOCOL) return true;
    for (const RtDecl *cur = p; cur && cur->kind != RT_DECL_MODULE; cur = cur->parent)
        if (cur->kind == RT_DECL_EXTENSION) return true;
    bool any = false;
    for (size_t i = 0, n = p->sig.params ? rt_sig_param_count(&p->sig) : 0; i < n; i++)
        any |= p->sig.params[i].not_copyable || p->sig.params[i].not_escapable;
    if (!any) return true;
    if (!put_module(m, module_of(p))) return false;
    size_t k = 0;
    for (unsigned d = 0; d < p->sig.ndepths; d++)
        for (unsigned i = 0; i < p->sig.params_per_depth[d]; i++, k++) put_inverses(m, &p->sig.params[k], d, i);
    put(m, "rlE");
    return true;
}

/* Whether the signature around already demands it. */
static bool holds_in(const RtRequirement *r, const RtGenericSig *outer) {
    if (!outer || root_of(r->subject)->depth >= outer->ndepths) return false;
    const RtType *subject = rt_sig_reduced(outer, r->subject);
    for (size_t i = 0; i < outer->nreqs; i++) {
        const RtRequirement *o = &outer->reqs[i];
        if (o->kind == r->kind && o->proto == r->proto && rt_type_equal(o->type, r->type) &&
            (rt_type_equal(o->subject, r->subject) || (r->kind == RT_REQ_CONFORMS && rt_type_equal(o->subject, subject)))) return true;
    }
    if (r->kind == RT_REQ_CONFORMS) return rt_sig_implies(outer, subject, r->proto);
    return r->kind == RT_REQ_SAME_TYPE && rt_type_equal(subject, rt_sig_reduced(outer, r->type));
}

static bool adds_requirement(const RtGenericSig *sig, const RtGenericSig *outer) {
    for (size_t i = 0; i < sig->nreqs; i++)
        if (!holds_in(&sig->reqs[i], outer)) return true;
    return false;
}

static bool is_at_home(const RtDecl *ext) { return strcmp(module_of(ext)->name, module_of(ext->extended)->name) == 0; }

bool rt_extension_is_context(const RtDecl *ext) {
    const RtGenericSig *a = &ext->sig, *b = &ext->extended->sig;
    if (!is_at_home(ext) || ext->extended->kind == RT_DECL_PROTOCOL || adds_requirement(a, b)) return true;
    /* an extension that says nothing asks for parameters that can be copied, which is a requirement without a name */
    for (size_t i = 0, n = a->params || b->params ? rt_sig_param_count(a) : 0; i < n; i++)
        for (int k = 0; k < 2; k++) {
            const RtGenericParam *p = a->params ? &a->params[i] : NULL, *q = b->params ? &b->params[i] : NULL;
            if ((p && (k ? p->not_escapable : p->not_copyable)) != (q && (k ? q->not_escapable : q->not_copyable))) return true;
        }
    return false;
}

/* An extension in the type's own module that adds no requirement is not mentioned. */
static bool put_extension(Mangler *m, const RtDecl *ext) {
    static const unsigned one = 1;
    const bool proto = ext->extended->kind == RT_DECL_PROTOCOL;     /* always mentioned; its Self conforms to it */
    const RtRequirement self = { .kind = RT_REQ_CONFORMS, .subject = rt_type_param(m->e, 0, 0), .proto = ext->extended };
    const RtGenericSig of_self = { .ndepths = 1, .params_per_depth = &one, .reqs = &self, .nreqs = 1 };
    const RtGenericSig *of = proto ? &of_self : &ext->extended->sig;
    const bool adds = adds_requirement(&ext->sig, of) || has_inverse(&ext->sig, 0);
    const bool saved = m->no_inverse;
    m->no_inverse = true;
    const bool ok = put_decl(m, ext->extended);
    m->no_inverse = saved;
    if (!ok) return false;
    if (!adds && !proto && is_at_home(ext)) return true;
    if (!put_module(m, module_of(ext)) || (adds && !put_signature(m, &ext->sig, of, 0))) return false;
    put(m, "E");
    return true;
}

static bool put_context(Mangler *m, const RtDecl *d) {
    const RtDecl *p = d->parent;
    if (!p) return rt_refuse(m->e, "'%s' without a context", d->name);
    switch (p->kind) {
    case RT_DECL_MODULE: return put_module(m, p);
    case RT_DECL_EXTENSION: return put_extension(m, p);
    case RT_DECL_FUNC:
    case RT_DECL_VAR:
    case RT_DECL_SUBSCRIPT: return rt_refuse(m->e, "local type '%s'", d->name);
    case RT_DECL_BODY: m->in_body = true; return false;
    default: {
        const bool saved = m->no_inverse;
        m->no_inverse = true;
        const bool ok = put_decl(m, p);
        m->no_inverse = saved;
        return ok && put_inverse_context(m, p);
    }
    }
}

static bool put_name(Mangler *m, const RtDecl *d) {
    if (!put_ident(m, d->name)) return false;
    if (d->discriminator) {
        if (!put_ident(m, d->discriminator)) return false;
        put(m, "LL");
    }
    return true;
}

/* S and one or two letters. */
static bool put_standard(Mangler *m, const RtDecl *d) {
    if (!d->mangled || d->mangled[0] != 'S') return false;
    if (d->mangled[1] && !d->mangled[2]) put_sub_letter(m, d->mangled[1], 'S');
    else put(m, d->mangled);
    return true;
}

static void put_reference(Mangler *m, SymRef ref) {
    ref.offset = m->len;
    m->refs = grow(m, m->refs, m->nrefs, &m->refs_cap, sizeof(*m->refs));
    m->refs[m->nrefs++] = ref;
    put_bytes(m, "\1\0\0\0\0", 5);
}

/* `symbol`: of the descriptor, NULL for that of a type. */
static void put_symbolic(Mangler *m, const RtDecl *d, const char *symbol) {
    put_reference(m, (SymRef){ .decl = d, .symbol = symbol });
}

/* What comes from Objective-C has no descriptor to point at, and local types cannot be reached by the runtime's names. An
 * @objc protocol of Swift has none either: the runtime asks Objective-C for the protocol with that name. */
static bool may_be_symbolic(const Mangler *m, const RtDecl *d) {
    if (d->kind == RT_DECL_PROTOCOL && d->is_objc) return false;
    return d->origin == RT_ORIGIN_C ? m->e->foreign != NULL : d->origin != RT_ORIGIN_OBJC;
}

/* What code declares has no name here, but a key only has to tell one record from another. */
static bool put_key_in_body(Mangler *m, const RtDecl *d) {
    char t[32];
    if (!m->is_key || !d->parent || d->parent->kind != RT_DECL_BODY) return false;
    put_bytes(m, t, (size_t)snprintf(t, sizeof(t), "@%p", (const void *)d));
    return true;
}

static bool put_protocol_name(Mangler *m, const RtDecl *p) {
    if (put_standard(m, p) || put_key_in_body(m, p)) return true;
    if (m->symbolic && may_be_symbolic(m, p)) {
        /* the runtime counts every reference to a descriptor when it looks up a repeated part */
        if (try_sub(m, decl_sub(p))) return true;
        put_symbolic(m, p, NULL);
        add_sub(m, decl_sub(p));
        return true;
    }
    return put_context(m, p) && put_name(m, p);
}

static bool put_decl(Mangler *m, const RtDecl *d) {
    if (d->kind == RT_DECL_MODULE) return put_module(m, d);
    if (put_standard(m, d) || try_sub(m, decl_sub(d)) || put_key_in_body(m, d)) return true;
    if (m->symbolic && may_be_symbolic(m, d)) {
        put_symbolic(m, d, NULL);
        add_sub(m, decl_sub(d));
        return true;
    }
    if (!put_context(m, d) || !put_name(m, d)) return false;
    if (d->letters) {
        put(m, d->letters);
        add_sub(m, decl_sub(d));
        return true;
    }
    switch (d->kind) {
    case RT_DECL_STRUCT: put(m, "V"); break;
    case RT_DECL_ENUM: put(m, "O"); break;
    case RT_DECL_CLASS: put(m, "C"); break;
    case RT_DECL_PROTOCOL: put(m, "P"); break;
    default: return rt_refuse(m->e, "'%s' is no type", d->name);
    }
    add_sub(m, decl_sub(d));
    return true;
}

/* ---- Types ---- */

static void put_param_index(Mangler *m, unsigned depth, unsigned index) {
    if (depth) {
        put(m, "d");
        put_index(m, depth - 1u);
        put_index(m, index);
    } else if (index) {
        put_index(m, index - 1u);
    } else {
        put(m, "z");
    }
}

/* The protocols that a parameter or member type conforms to, for a base in question and all types they follow from. */
typedef struct {
    const RtType *t;
    const RtDecl **protos;
    size_t n, cap;
} Class;

typedef struct {
    Class *v;
    size_t n, cap;
} Classes;

static bool add_proto(Mangler *m, Class *c, const RtDecl *p) {
    if (p->is_marker) return false;
    for (size_t i = 0; i < c->n; i++)
        if (c->protos[i] == p) return false;
    c->protos = grow(m, c->protos, c->n, &c->cap, sizeof(*c->protos));
    c->protos[c->n++] = p;
    return true;
}

static size_t class_of(const Classes *all, const RtType *t) {
    size_t i = 0;
    while (i < all->n && !rt_type_equal(all->v[i].t, t)) i++;
    return i;
}

static void add_class(Mangler *m, Classes *all, const RtType *t) {
    if (root_of(t)->kind != RT_TY_PARAM || class_of(all, t) < all->n) return;
    all->v = grow(m, all->v, all->n, &all->cap, sizeof(*all->v));
    all->v[all->n++] = (Class){ .t = t };
}

/* Whether `t` is `base` followed by the names of `path`, a type under the Self of a protocol. */
static bool same_path(const RtType *t, const RtType *base, const RtType *path) {
    for (; path->kind == RT_TY_ASSOC; path = path->result, t = t->result)
        if (t->kind != RT_TY_ASSOC || strcmp(t->name, path->name) != 0) return false;
    return path->kind == RT_TY_PARAM && rt_type_equal(t, base);
}

/* What the protocols of `base`, inherited ones included, demand of `t`, a member of it. The list grows as we walk it. */
static bool add_demanded(Mangler *m, Class *base, Class *t) {
    bool grew = false;
    for (size_t i = 0; i < base->n; i++) {
        const RtDecl *p = base->protos[i];
        for (size_t k = 0; k < p->ninherited; k++) grew |= add_proto(m, base, p->inherited[k]);
        for (size_t k = 0; k < p->sig.nreqs; k++) {
            const RtRequirement *r = &p->sig.reqs[k];
            if (r->kind == RT_REQ_CONFORMS && same_path(t->t, base->t, r->subject)) grew |= add_proto(m, t, r->proto);
        }
    }
    return grew;
}

static bool share(Mangler *m, const Class *from, Class *to) {
    bool grew = false;
    for (size_t i = 0; i < from->n; i++) grew |= add_proto(m, to, from->protos[i]);
    return grew;
}

/* `t`, the bases it is a member of, and what the signature makes equal to one of them; then their protocols, until
 * nothing is new. True: more than one is left without those that another one inherits. */
static bool has_several_protocols(Mangler *m, const RtType *t) {
    const RtGenericSig *sig = m->sig;
    Classes all = { 0 };
    add_class(m, &all, t);
    for (size_t i = 0; i < all.n; i++) {
        const RtType *u = all.v[i].t;
        if (u->kind == RT_TY_ASSOC) add_class(m, &all, u->result);
        for (size_t k = 0; k < sig->nreqs; k++) {
            const RtRequirement *r = &sig->reqs[k];
            if (r->kind != RT_REQ_SAME_TYPE) continue;
            if (rt_type_equal(r->subject, u)) add_class(m, &all, r->type);
            if (rt_type_equal(r->type, u)) add_class(m, &all, r->subject);
        }
    }
    for (size_t k = 0; k < sig->nreqs; k++) {
        const size_t at = sig->reqs[k].kind == RT_REQ_CONFORMS ? class_of(&all, sig->reqs[k].subject) : all.n;
        if (at < all.n) add_proto(m, &all.v[at], sig->reqs[k].proto);
    }
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t i = 0; i < all.n; i++)
            for (const RtType *base = all.v[i].t; base->kind == RT_TY_ASSOC;) {
                base = base->result;
                grew |= add_demanded(m, &all.v[class_of(&all, base)], &all.v[i]);
            }
        for (size_t k = 0; k < sig->nreqs; k++) {
            if (sig->reqs[k].kind != RT_REQ_SAME_TYPE) continue;
            const size_t a = class_of(&all, sig->reqs[k].subject), b = class_of(&all, sig->reqs[k].type);
            if (a == all.n || b == all.n) continue;
            grew |= share(m, &all.v[a], &all.v[b]);
            grew |= share(m, &all.v[b], &all.v[a]);
        }
    }
    size_t left = 0;
    for (size_t i = 0; all.n && i < all.v[0].n; i++) {
        bool implied = false;
        for (size_t k = 0; k < all.v[0].n && !implied; k++)
            implied = k != i && rt_protocol_inherits(all.v[0].protos[k], all.v[0].protos[i]);
        left += !implied;
    }
    return left > 1u;
}

/* The protocol is left out if the signature at hand demands at most one of the base. The runtime does not know
 * signatures. */
static bool put_assoc_name(Mangler *m, const RtType *t) {
    if (!put_ident(m, t->name)) return false;
    return (m->sig && !m->symbolic && !has_several_protocols(m, t->result)) || put_decl(m, t->proto);
}

/* Writes the names of T.A.B; *base is T. */
static bool put_assoc_path(Mangler *m, const RtType *t, const RtType **base, bool *deep) {
    size_t n = 0;
    const RtType *p = t;
    for (; p->kind == RT_TY_ASSOC; p = p->result) n++;
    if (p->kind != RT_TY_PARAM) return rt_refuse(m->e, "member '%s' of a type that is no generic parameter", t->name);
    *base = p;
    *deep = n > 1;
    const RtType **path = ARENA_ALLOC_N(m->e->arena, const RtType *, n);
    p = t;
    for (size_t i = n; i-- > 0; p = p->result) path[i] = p;
    for (size_t i = 0; i < n; i++) {
        if (!put_assoc_name(m, path[i])) return false;
        if (*deep && i == 0) put(m, "_");
    }
    return true;
}

static bool put_func_parts(Mangler *m, const RtType *t);

static bool put_elem(Mangler *m, const RtElem *x) {
    if (x->autoclosure) {
        if (x->type->kind != RT_TY_FUNC || x->type->convention != RT_FN_THICK)
            return rt_refuse(m->e, "an autoclosure that is no function in a type name");
        if (!put_func_parts(m, x->type)) return false;
        put(m, x->type->escaping ? "XA" : "XK");
    } else if (!put_type(m, x->type)) {
        return false;
    }
    if (x->ownership == RT_OWN_INOUT) put(m, "z");
    /* what is sent is given away, unless it says `__shared`, which then leaves no trace */
    if (x->ownership == RT_OWN_SHARED && !x->sending) put(m, "h");
    if (x->ownership == RT_OWN_OWNED || (x->ownership == RT_OWN_DEFAULT && x->sending)) put(m, "n");
    if (x->isolated) put(m, "Yi");
    if (x->sending) put(m, "Yu");
    if (x->label && !put_ident(m, x->label)) return false;
    if (x->variadic) put(m, "d");
    return true;
}

static bool put_elems(Mangler *m, const RtElem *v, size_t n) {
    if (n == 0) put(m, "y");
    for (size_t i = 0; i < n; i++) {
        if (!put_elem(m, &v[i])) return false;
        if (i == 0) put(m, "_");
    }
    return true;
}

static bool is_unit(const RtType *t) { return t->kind == RT_TY_TUPLE && t->nelems == 0; }

/* Result, parameters and effects, without the letter of the convention. */
static bool put_func_parts(Mangler *m, const RtType *t) {
    if (is_unit(t->result)) put(m, "y");
    else if (!put_type(m, t->result)) return false;
    const RtElem *p = t->elems;
    if (t->nelems == 1 && !p->label && !p->variadic && p->type->kind != RT_TY_TUPLE) {
        if (!put_elem(m, p)) return false;
    } else {
        if (!put_elems(m, p, t->nelems)) return false;
        if (t->nelems) put(m, "t");
    }
    if (t->async) put(m, "Ya");
    if (t->sendable) put(m, "Yb");
    if (t->throws) {
        if (t->error) {
            if (!put_type(m, t->error)) return false;
            put(m, "YK");
        } else {
            put(m, "K");
        }
    }
    if (t->isolation == RT_ISO_GLOBAL_ACTOR) {
        if (!put_type(m, t->global_actor)) return false;
        put(m, "Yc");
    }
    if (t->isolation == RT_ISO_ANY) put(m, "YA");
    if (t->isolation == RT_ISO_NONISOLATED_NONSENDING) put(m, "YC");
    if (t->sending_result) put(m, "YT");
    return true;
}

static const RtDecl *decl_outer(const RtDecl *d) {
    const RtDecl *p = d ? d->parent : NULL;
    return p && p->kind == RT_DECL_EXTENSION ? p->extended : p;
}

static unsigned decl_depth(const RtDecl *d) {
    unsigned n = 0;
    for (const RtDecl *p = decl_outer(d); p && p->kind != RT_DECL_MODULE; p = decl_outer(p)) n++;
    return n;
}

/* The order of protocols in types and signatures (Swift TypeDecl::compare):
 * enclosing depth, module (or enclosing nominal), then Swift base name. */
int rt_proto_order(const RtDecl *a, const RtDecl *b) {
    if (a == b) return 0;
    const unsigned da = decl_depth(a), db = decl_depth(b);
    if (da != db) return da < db ? -1 : 1;
    if (!da) {
        const char *ma = a->order_module ? a->order_module : module_of(a)->name;
        const char *mb = b->order_module ? b->order_module : module_of(b)->name;
        int k = strcmp(ma, mb);
        if (k) return k;
    } else {
        const RtDecl *pa = decl_outer(a), *pb = decl_outer(b);
        if (pa && pb && pa != pb) {
            int k = rt_proto_order(pa, pb);
            if (k) return k;
        }
    }
    const char *na = a->swift_name ? a->swift_name : a->name;
    const char *nb = b->swift_name ? b->swift_name : b->name;
    return strcmp(na, nb);
}

/* What P<..> says about the members of the value. Their base is the first parameter, whatever that is in the signature at
 * hand: the protocol is left out if the signature does not name several for that one. */
static bool put_constraints(Mangler *m, const RtType *t) {
    for (size_t i = 0; i < t->nconstraints; i++) {
        const RtRequirement *c = &t->constraints[i];
        if (c->kind == RT_REQ_INVERSE) {            /* `any ~Copyable & ~Escapable`: what the value need not be */
            if (m->symbolic) return rt_refuse(m->e, "record of an existential that need not be copyable");
            put(m, strcmp(c->proto->name, "Copyable") == 0 ? "Ri_s" : "Ri0_s");
            if (i == 0) put(m, "_");
            continue;
        }
        const RtType *member = c->subject;
        if (!put_type(m, c->type)) return false;
        if (try_sub(m, type_sub(member))) {
            put(m, "RS");
        } else {
            if (member->result->kind != RT_TY_PARAM) return rt_refuse(m->e, "constraint on a member of a member");
            if (!put_ident(m, member->name)) return false;
            if ((!m->sig || has_several_protocols(m, member->result)) && !put_decl(m, member->proto)) return false;
            add_sub(m, type_sub(member));
            put(m, "Rts");
        }
        if (i == 0) put(m, "_");
    }
    put(m, "XP");
    return true;
}

static bool is_marker_only_superclass(const Mangler *m, const RtType *t) {
    if (!t || t->kind != RT_TY_EXISTENTIAL || !t->superclass || t->nconstraints) return false;
    if (!m->symbolic && !m->no_markers) return false;
    for (size_t i = 0; i < t->nprotos; i++) {
        if (!t->protos[i]->is_marker) return false;
    }
    return true;
}

static bool put_existential(Mangler *m, const RtType *t) {
    if (is_marker_only_superclass(m, t)) return put_type(m, t->superclass);
    const RtDecl **ps = ARENA_ALLOC_N(m->e->arena, const RtDecl *, t->nprotos + 1u);
    size_t n = 0;
    for (size_t i = 0; i < t->nprotos; i++) {
        if ((m->symbolic || m->no_markers) && t->protos[i]->is_marker) continue;    /* the runtime does not know these */
        if (rt_proto_is_implied(t, i)) continue;
        size_t k = n++;
        for (; k > 0 && rt_proto_order(t->protos[i], ps[k - 1u]) < 0; k--) ps[k] = ps[k - 1u];
        ps[k] = t->protos[i];
    }
    if (n == 0) put(m, "y");
    for (size_t i = 0; i < n; i++) {
        if (!put_protocol_name(m, ps[i])) return false;
        if (i == 0) put(m, "_");
    }
    if (t->superclass) {
        if (!put_type(m, t->superclass)) return false;
        put(m, "Xc");
    } else if (t->any_object) {
        put(m, "Xl");
    } else {
        put(m, "p");
    }
    return !t->nconstraints || put_constraints(m, t);
}

/* A reference to the shape, then the arguments. */
static bool put_shaped(Mangler *m, const RtType *t) {
    const RtOpenShape *s = rt_open_shape(m->e, t);
    if (!s) return false;
    put_reference(m, (SymRef){ .shaped = t });
    for (size_t i = 0; i < s->is.nargs; i++)
        if (!put_type(m, s->is.args[i])) return false;
    put(m, "Xj");
    return true;
}

/* One list of arguments per context that could be generic; those that declare no parameters give an empty one. */
static bool put_args(Mangler *m, const RtDecl *d, const RtType *t, size_t *used, size_t *depth, bool *first) {
    if (d->kind == RT_DECL_MODULE || d->kind == RT_DECL_BODY) return true;      /* no type in a body has parameters of others */
    if (d->kind == RT_DECL_EXTENSION) return put_args(m, d->extended, t, used, depth, first);
    if (d->parent && !put_args(m, d->parent, t, used, depth, first)) return false;
    put(m, *first ? "y" : "_");
    *first = false;
    if (d->kind == RT_DECL_PROTOCOL) {      /* around a member of an extension: Self */
        *depth = 1;
        return *used < t->nargs && put_type(m, t->args[(*used)++]);
    }
    size_t up = 0;
    for (const RtDecl *p = d->parent; p; p = p->parent) {
        if (p->kind == RT_DECL_EXTENSION) p = p->extended;
        if (p->kind != RT_DECL_MODULE) { up = p->kind == RT_DECL_PROTOCOL ? 1u : p->sig.ndepths; break; }
    }
    for (; *depth < d->sig.ndepths && d->sig.ndepths > up; (*depth)++)
        for (unsigned i = 0; i < d->sig.params_per_depth[*depth]; i++)
            if (!put_type(m, t->args[(*used)++])) return false;
    return true;
}

static bool put_nominal(Mangler *m, const RtType *t) {
    if (!t->nargs) return put_decl(m, t->decl);
    if (t->nargs != rt_sig_param_count(&t->decl->sig))
        return rt_refuse(m->e, "'%s' with %zu generic arguments", t->decl->name, t->nargs);
    if (try_sub(m, type_sub(t))) return true;
    if (t->decl->mangled && strcmp(t->decl->mangled, "Sq") == 0) {
        if (!put_type(m, t->args[0])) return false;
        put(m, "Sg");
    } else {
        if (!put_decl(m, t->decl)) return false;
        size_t used = 0, depth = 0;
        bool first = true;
        if (!put_args(m, t->decl, t, &used, &depth, &first)) return false;
        put(m, "G");
    }
    add_sub(m, type_sub(t));
    return true;
}

/* A result of a function or property that says no more than `some P`: the record of that declaration, the arguments of
 * everything around it, and which result it is. The record is no part that a later one refers back to. */
static bool put_opaque(Mangler *m, const RtType *t) {
    size_t used = 0, depth = 0;
    bool first = true;
    if (!m->symbolic && !m->is_key) {      /* the function that gives it is part of the name */
        m->in_body = true;
        return false;
    }
    if (!t->name) return rt_refuse(m->e, "an opaque type without a record");
    if (try_sub(m, type_sub(t))) return true;
    if (m->is_key) put(m, t->name);
    else put_symbolic(m, t->decl, t->name);
    if (!put_args(m, t->decl, t, &used, &depth, &first)) return false;
    if (used != t->nargs) return rt_refuse(m->e, "opaque type with %zu generic arguments", t->nargs);
    put(m, "Qo");
    put_index(m, t->ordinal);
    add_sub(m, type_sub(t));
    return true;
}

/* The pack that stands for the length of an expansion: the first in the pattern, or the one it has its shape from. */
static const RtType *pack_in(const Mangler *m, const RtType *t) {
    if (!t) return NULL;
    if (t->kind == RT_TY_PARAM) {
        size_t i = m->sig && t->depth < m->sig->ndepths ? rt_sig_param_ordinal(m->sig, t->depth, t->index) : 0;
        if (m->sig && t->depth < m->sig->ndepths && !rt_sig_is_pack(m->sig, i)) return NULL;
        for (size_t k = 0; m->sig && k < m->sig->nreqs; k++)
            if (m->sig->reqs[k].kind == RT_REQ_SAME_SHAPE && rt_type_equal(m->sig->reqs[k].type, t))
                return m->sig->reqs[k].subject;
        return t;
    }
    const RtType *p = NULL;
    for (size_t i = 0; !p && i < t->nargs; i++) p = pack_in(m, t->args[i]);
    for (size_t i = 0; !p && i < t->nelems; i++) p = pack_in(m, t->elems[i].type);
    return p ? p : pack_in(m, t->result);
}

static bool put_type(Mangler *m, const RtType *t) {
    if (m->e->error) return false;
    if (m->symbolic && rt_has_shape(t)) return put_shaped(m, t);
    switch (t->kind) {
    case RT_TY_NOMINAL: return put_nominal(m, t);
    case RT_TY_BUILTIN: put(m, t->name); return true;
    case RT_TY_PARAM: {
        const RtType *same = m->in_signature ? t : rt_sig_reduced(m->sig, t);
        if (same != t) return put_type(m, same);
        if (t->depth == 0 && t->index == 0) put(m, "x");
        else {
            put(m, "q");
            put_param_index(m, t->depth, t->index);
        }
        return true;
    }
    case RT_TY_TUPLE:
        if (t->nelems == 1 && !t->elems[0].label && t->elems[0].type->kind != RT_TY_PACK_EXPANSION)
            return put_type(m, t->elems[0].type);
        if (!put_elems(m, t->elems, t->nelems)) return false;
        put(m, "t");
        return true;
    case RT_TY_FUNC:
        if (!put_func_parts(m, t)) return false;
        switch (t->convention) {
        case RT_FN_THICK: put(m, t->escaping ? "c" : "XE"); break;
        case RT_FN_BLOCK: put(m, "XB"); break;
        case RT_FN_THIN: put(m, "Xf"); break;
        case RT_FN_C: put(m, "XC"); break;
        }
        return true;
    case RT_TY_EXISTENTIAL: return put_existential(m, t);
    case RT_TY_METATYPE:
    case RT_TY_EXIST_METATYPE:
        if (!put_type(m, t->result)) return false;
        put(m, t->kind == RT_TY_METATYPE || is_marker_only_superclass(m, t->result) ? "m" : "Xp");
        return true;
    case RT_TY_ASSOC: {
        const RtType *same = m->in_signature ? t : rt_sig_reduced(m->sig, t);
        if (same != t) return put_type(m, same);
        if (try_sub(m, type_sub(t))) return true;
        const RtType *base = t;
        bool deep;
        while (base->kind == RT_TY_ASSOC) base = base->result;
        if (base->kind == RT_TY_OPAQUE) {
            if (!put_type(m, t->result) || !put_assoc_name(m, t)) return false;
            put(m, "Qx");
            add_sub(m, type_sub(t));
            return true;
        }
        if (m->is_key && base->kind != RT_TY_PARAM) {
            if (!put_type(m, t->result) || !put_assoc_name(m, t)) return false;
            put(m, "Qk");
            add_sub(m, type_sub(t));
            return true;
        }
        if (!put_assoc_path(m, t, &base, &deep)) return false;
        if (base->depth == 0 && base->index == 0) put(m, deep ? "QZ" : "Qz");
        else {
            put(m, deep ? "QY" : "Qy");
            put_param_index(m, base->depth, base->index);
        }
        add_sub(m, type_sub(t));
        return true;
    }
    case RT_TY_OPAQUE: return put_opaque(m, t);
    case RT_TY_PACK:
        if (!t->nargs) put(m, "y");
        for (size_t i = 0; i < t->nargs; i++) {
            if (!put_type(m, t->args[i])) return false;
            if (i == 0) put(m, "_");
        }
        put(m, "QP");
        return true;
    case RT_TY_PACK_EXPANSION: {
        const RtType *shape = pack_in(m, t->result);
        if (!shape) return rt_refuse(m->e, "expansion without a pack");
        if (!put_type(m, t->result) || !put_type(m, shape)) return false;
        put(m, "Qp");
        return true;
    }
    case RT_TY_INTEGER:
        put(m, t->integer < 0 ? "$n" : "$");
        if (t->integer == INT64_MIN || t->integer > INT32_MAX || t->integer < -INT32_MAX)
            return rt_refuse(m->e, "generic argument with a large value");
        put_index(m, (unsigned)(t->integer < 0 ? -t->integer : t->integer));
        return true;
    }
    return rt_refuse(m->e, "type of an unknown kind");
}

/* ---- Generic signatures ---- */

static bool put_requirement(Mangler *m, const RtRequirement *r) {
    /* protocols with an associated type that is not copyable say so themselves; other uses are not known here */
    if (r->kind == RT_REQ_INVERSE) return rt_refuse(m->e, "member type that need not be copyable");
    const RtType *base = r->subject;
    bool deep = false, assoc = r->subject->kind == RT_TY_ASSOC;
    if (r->kind == RT_REQ_CONFORMS) {
        if (m->symbolic && r->proto->is_marker) return true;
        if (!put_protocol_name(m, r->proto)) return false;
    } else if (r->type && !put_type(m, r->type)) {
        return false;
    }
    if (assoc) {
        if (try_sub(m, type_sub(r->subject))) {
            static const char *const kRepeated[] = { [RT_REQ_CONFORMS] = "RQ", [RT_REQ_SAME_TYPE] = "RS",
                                                     [RT_REQ_SUPERCLASS] = "RB", [RT_REQ_ANY_OBJECT] = "RLC",
                                                     [RT_REQ_SAME_SHAPE] = "" };
            if (r->kind == RT_REQ_SAME_SHAPE) return rt_refuse(m->e, "shape of a member type");
            put(m, kRepeated[r->kind]);
            return true;
        }
        if (!put_assoc_path(m, r->subject, &base, &deep)) return false;
        add_sub(m, type_sub(r->subject));
    } else if (r->subject->kind != RT_TY_PARAM) {
        return rt_refuse(m->e, "requirement on a type that is no parameter");
    }
    static const char *const kLetters[5][3] = {
        [RT_REQ_CONFORMS] = { "R", "Rp", "RP" },
        [RT_REQ_SAME_TYPE] = { "Rs", "Rt", "RT" },
        [RT_REQ_SUPERCLASS] = { "Rb", "Rc", "RC" },
        [RT_REQ_ANY_OBJECT] = { "Rl", "Rm", "RM" },
        [RT_REQ_SAME_SHAPE] = { "Rh", "Rh", "Rh" },
    };
    put(m, kLetters[r->kind][deep ? 2 : assoc ? 1 : 0]);
    put_param_index(m, base->depth, base->index);
    if (r->kind == RT_REQ_ANY_OBJECT) put(m, "C");
    return true;
}

static void put_inverses(Mangler *m, const RtGenericParam *p, unsigned depth, unsigned index) {
    if (p->not_copyable) {
        put(m, "Ri_");
        put_param_index(m, depth, index);
    }
    if (p->not_escapable) {
        put(m, "Ri0_");
        put_param_index(m, depth, index);
    }
}

static bool has_inverse(const RtGenericSig *sig, size_t from_depth) {
    if (!sig->params || from_depth >= sig->ndepths) return false;
    for (size_t i = rt_sig_param_ordinal(sig, (unsigned)from_depth, 0), n = rt_sig_param_count(sig); i < n; i++)
        if (sig->params[i].not_copyable || sig->params[i].not_escapable) return true;
    return false;
}

/* What a signature says beyond the one around it, `outer`, if there is one. What need not be copyable is said of the
 * parameters from `inverse_depth` on. */
static bool put_signature(Mangler *m, const RtGenericSig *sig, const RtGenericSig *outer, size_t inverse_depth) {
    const bool inverse = has_inverse(sig, inverse_depth);
    size_t first = outer ? outer->ndepths : 0, k;
    /* One parameter around, about which nothing is said: the whole signature is shorter than the difference. */
    if (outer && !outer->nreqs && !inverse && rt_sig_param_count(sig) == 1u) first = 0;
    const RtGenericSig *before = m->sig;
    const bool was_in = m->in_signature;
    m->sig = sig;
    m->in_signature = true;
    k = sig->params && first < sig->ndepths ? rt_sig_param_ordinal(sig, (unsigned)first, 0) : 0;
    for (size_t d = first; sig->params && d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++, k++) {
            if (sig->params[k].is_pack) put(m, "Rv");
            else if (sig->params[k].is_value) put(m, "SiRV");
            else continue;
            put_param_index(m, (unsigned)d, i);
        }
    for (size_t i = 0; i < sig->nreqs; i++)
        if (!holds_in(&sig->reqs[i], outer) && !put_requirement(m, &sig->reqs[i])) return false;
    k = inverse ? rt_sig_param_ordinal(sig, (unsigned)inverse_depth, 0) : 0;
    for (size_t d = inverse_depth; inverse && d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++, k++) put_inverses(m, &sig->params[k], (unsigned)d, i);
    m->sig = before;
    m->in_signature = was_in;
    if (sig->ndepths != first + 1u || sig->params_per_depth[first] != 1u) {
        put(m, "r");
        for (size_t i = first; i < sig->ndepths; i++) {
            if (sig->params_per_depth[i]) put_index(m, sig->params_per_depth[i] - 1u);
            else put(m, "z");
        }
    }
    put(m, "l");
    return true;
}

/* ---- Shapes ---- */

static bool put_shape(Mangler *m, const RtOpenShape *s) {
    const RtGenericSig *around = m->sig;
    m->sig = &s->sig;
    const bool ok = put_signature(m, &s->sig, 0, 0) && put_type(m, s->open);
    m->sig = around;
    put(m, s->is.shared ? "XGMq" : "XG");
    return ok;
}

/* ---- Entry points ---- */

static const char *finish(Mangler *m) { return m->e->error ? NULL : m->buf; }

const char *rt_spell(RtEmit *e, const char *prefix, const RtSpell *what, const char *suffix) {
    const char *name = e->spell && !e->error ? e->spell(e->spell_cx, prefix, what, suffix) : NULL;
    if (!name) rt_refuse(e, "the name of something that is declared inside a function, or of what one gives");
    return name;
}

/* The end of a name that could not be written here. */
static const char *spelled(const Mangler *m, const char *prefix, RtSpell what, const char *suffix) {
    return m->in_body ? rt_spell(m->e, prefix, &what, suffix) : NULL;
}

const char *rt_shape_symbol(RtEmit *e, const RtOpenShape *s) {
    Mangler m = { .e = e };
    put(&m, "_$s");
    return put_shape(&m, s) ? finish(&m) : NULL;
}

const char *rt_shape_text(RtEmit *e, const RtOpenShape *s) {
    Mangler m = { .e = e, .no_markers = true };
    return put_type(&m, s->open) ? finish(&m) : NULL;
}

const char *rt_symbol(RtEmit *e, const RtDecl *d, RtSymKind kind) {
    static const char *const kSuffix[] = {
        [RT_SYM_DESCRIPTOR] = "Mn", [RT_SYM_METADATA] = "N", [RT_SYM_FULL_METADATA] = "Mf", [RT_SYM_ACCESSOR] = "Ma",
        [RT_SYM_PATTERN] = "MP", [RT_SYM_INSTANTIATION] = "Mi", [RT_SYM_COMPLETION] = "Mr", [RT_SYM_CACHE] = "MI",
        [RT_SYM_SINGLETON_CACHE] = "Ml", [RT_SYM_FIELDS] = "MF", [RT_SYM_VALUE_WITNESSES] = "WV",
        [RT_SYM_WITNESS_COPY_BUFFER] = "wCP", [RT_SYM_WITNESS_DESTROY] = "wxx", [RT_SYM_WITNESS_COPY] = "wcp",
        [RT_SYM_WITNESS_ASSIGN_COPY] = "wca", [RT_SYM_WITNESS_TAKE] = "wtk", [RT_SYM_WITNESS_ASSIGN_TAKE] = "wta",
        [RT_SYM_WITNESS_GET_SINGLE] = "wet", [RT_SYM_WITNESS_STORE_SINGLE] = "wst", [RT_SYM_WITNESS_GET_TAG] = "wug",
        [RT_SYM_WITNESS_PROJECT] = "wup", [RT_SYM_WITNESS_INJECT] = "wui", [RT_SYM_METACLASS] = "Mm",
        [RT_SYM_CLASS_BASE_OFFSET] = "Mo", [RT_SYM_METHOD_LOOKUP] = "Mu", [RT_SYM_DEALLOC] = "fD", [RT_SYM_FIELD_DESTROYER] = "fE",
        [RT_SYM_UPDATE] = "MU", [RT_SYM_STUB] = "Mt", [RT_SYM_STUB_CLASS] = "Ms", [RT_SYM_DEINIT] = "fd",
        [RT_SYM_PROTOCOL_REQS_BASE] = "TL", [RT_SYM_OPAQUE_DESCRIPTOR] = "QOMQ", [RT_SYM_MODULE] = "MXM",
        [RT_SYM_EXTENSION] = "MXE", [RT_SYM_ANONYMOUS] = "MXX",
    };
    const bool proto = d->kind == RT_DECL_PROTOCOL;
    const char *suffix = proto && kind == RT_SYM_DESCRIPTOR ? "Mp" : proto && kind == RT_SYM_ANONYMOUS ? "PMXX" : kSuffix[kind];
    const RtSpell whole = { .decl = d };
    Mangler m = { .e = e, .in_body = d->kind == RT_DECL_BODY };
    put(&m, "_$s");
    if (m.in_body) return spelled(&m, "_$s", whole, suffix);
    if (kind == RT_SYM_OPAQUE_DESCRIPTOR) {
        rt_refuse(e, "name of an opaque type descriptor");
        return NULL;
    }
    if (kind == RT_SYM_EXTENSION) {
        if (d->kind != RT_DECL_EXTENSION || !put_extension(&m, d)) return NULL;
    } else if (kind == RT_SYM_MODULE) {
        if (!put_module(&m, module_of(d))) return NULL;
    } else if (d->kind == RT_DECL_PROTOCOL) {
        if (!put_protocol_name(&m, d)) return spelled(&m, "_$s", whole, suffix);
    } else if (!put_decl(&m, d)) {
        return spelled(&m, "_$s", whole, suffix);
    }
    put(&m, suffix);
    return finish(&m);
}

const char *rt_type_symbol(RtEmit *e, const RtType *t, const char *suffix) {
    Mangler m = { .e = e };
    put(&m, "_$s");
    if (!put_type(&m, t)) return spelled(&m, "_$s", (RtSpell){ .type = t }, suffix);
    put(&m, suffix);
    return finish(&m);
}

const char *rt_mangled_type(RtEmit *e, const RtType *t) {
    Mangler m = { .e = e };
    return put_type(&m, t) ? finish(&m) : spelled(&m, "", (RtSpell){ .type = t }, "");
}

const char *rt_type_key(RtEmit *e, const RtType *t) {
    Mangler m = { .e = e, .is_key = true };
    return put_type(&m, t) ? finish(&m) : NULL;
}

/* A variable of function type gets the list of argument labels that a function has: "y", there are none. */
static bool put_var_type(Mangler *m, const RtType *t) {
    if (t->kind == RT_TY_FUNC && t->nelems) put(m, "y");
    return put_type(m, t);
}

const char *rt_field_offset_symbol(RtEmit *e, const RtDecl *d, const RtField *f) {
    Mangler m = { .e = e, .sig = d->sig.ndepths ? &d->sig : NULL };
    put(&m, "_$s");
    const RtSpell whole = { .field = f->name, .decl = d };
    if (f->hides_concurrency) return rt_spell(e, "_$s", &whole, "Wvd");
    m.no_inverse = true;
    const bool ok = put_decl(&m, d);
    m.no_inverse = false;
    if (!ok || !put_inverse_context(&m, d) || !put_ident(&m, f->name))
        return spelled(&m, "_$s", whole, "Wvd");
    if (f->discriminator) {
        if (!put_ident(&m, f->discriminator)) return NULL;
        put(&m, "LL");
    }
    if (!put_var_type(&m, f->type)) return spelled(&m, "_$s", whole, "Wvd");
    put(&m, "vpWvd");
    return finish(&m);
}

const char *rt_case_symbol(RtEmit *e, const RtDecl *d, const RtCase *c) {
    Mangler m = { .e = e, .sig = d->sig.ndepths ? &d->sig : NULL };
    put(&m, "_$s");
    if (!put_decl(&m, d) || !put_ident(&m, c->name)) return NULL;
    put(&m, "y");       /* argument labels are not part of the name */
    /* (Self.Type) -> Self, or (Self.Type) -> (payload) -> Self */
    const RtType *p = c->payload, *self = rt_type_of_decl(e, d);
    RtType meta = { .kind = RT_TY_METATYPE, .result = self };
    RtElem one = { .type = p };
    RtType make = { .kind = RT_TY_FUNC, .result = self, .escaping = true, .elems = &one, .nelems = 1 };
    if (p && p->kind == RT_TY_TUPLE && p->nelems && !c->tuple_value) {
        RtElem *bare = ARENA_ALLOC_N(e->arena, RtElem, p->nelems);
        for (size_t i = 0; i < p->nelems; i++) bare[i].type = p->elems[i].type;
        make.elems = bare;
        make.nelems = p->nelems;
    }
    put_type(&m, p ? &make : self);
    /* A single labeled argument still forms a list. A tuple argument already got that list in put_func_parts. */
    if (p && p->kind == RT_TY_TUPLE && p->nelems == 1 && !c->tuple_value && p->elems[0].type->kind != RT_TY_TUPLE && !e->error) {
        m.len--;        /* the "c" */
        put(&m, "_tc");
    }
    put_type(&m, &meta);
    if (d->sig.ndepths) put_signature(&m, &d->sig, NULL, 0);
    put(&m, "FWC");
    if (m.in_body) rt_refuse(e, "a case whose value a function declares or gives");
    return finish(&m);
}

const char *rt_member_symbol(RtEmit *e, const RtDecl *d, const char *suffix) {
    Mangler m = { .e = e, .sig = d->sig.ndepths ? &d->sig : NULL };
    put(&m, "_$s");
    if (!put_context(&m, d) || !put_name(&m, d)) return NULL;
    const RtType *t = d->type;
    if (t->kind == RT_TY_FUNC && (d->kind == RT_DECL_FUNC || d->kind == RT_DECL_SUBSCRIPT)) {
        bool labels = false;
        for (size_t i = 0; i < d->nlabels; i++) labels |= d->labels[i] != NULL;
        if (!labels && t->nelems) put(&m, "y");
        for (size_t i = 0; labels && i < d->nlabels; i++) {
            if (!d->labels[i]) put(&m, "_");
            else if (!put_ident(&m, d->labels[i])) return NULL;
        }
        if (!put_func_parts(&m, t)) return NULL;
    } else if (!put_var_type(&m, t)) {
        return NULL;
    }
    const RtDecl *p = d->parent;
    while (p && p->kind == RT_DECL_EXTENSION && p->extended && !p->sig.ndepths) p = p->extended;
    const RtGenericSig *outer = p && p->kind != RT_DECL_MODULE && p->sig.ndepths ? &p->sig : NULL;
    const size_t up = outer ? outer->ndepths : 0;
    if ((d->sig.ndepths > up || adds_requirement(&d->sig, outer)) && !put_signature(&m, &d->sig, outer, up)) return NULL;
    put(&m, suffix);
    return finish(&m);
}

/* ---- Type references ---- */

/* The runtime finds external descriptors through a pointer that the linker fills in. */
const char *rt_indirect_symbol(RtEmit *e, const char *target) {
    MeBuilder *me = &e->mod->me;
    size_t n = strlen(target) + 8u;
    char *name = (char *)arena_alloc(e->arena, n, 1);
    snprintf(name, n, "_got.%s", target);
    int i = me_find_sym(me, name);
    if (i >= 0 && me->syms[i].sec_idx >= 0) return name;
    int sec = me_sec(me, "__DATA", "__const", 3, 0);
    me_align(me, sec, 3);
    me_def_here(me, name, sec, true, true, true);
    me_emit_ptr(me, sec, target);
    return name;
}

/* The names of what a type refers to, if code declares some of it. They come after the first `start` characters. */
static bool spell_refs(const Mangler *m, Mangler *name, size_t start) {
    const RtDecl **refs = ARENA_ALLOC_N(m->e->arena, const RtDecl *, m->nrefs);
    const char **texts = ARENA_ALLOC_N(m->e->arena, const char *, m->nrefs);
    for (size_t i = 0; i < m->nrefs; i++) {
        const char *symbol = m->refs[i].symbol;
        refs[i] = m->refs[i].decl;
        texts[i] = NULL;
        if (!symbol) continue;
        char *text = arena_copy_cstr(m->e->arena, symbol + 3);      /* without _$s and MQ */
        text[strlen(text) - 2u] = '\0';
        texts[i] = text;
    }
    name->buf[start] = '\0';
    const char *all = rt_spell(m->e, name->buf, &(RtSpell){ .refs = refs, .ref_names = texts, .nrefs = m->nrefs }, "");
    if (!all) return false;
    name->len = 0;
    put(name, all);
    return true;
}

static const char *typeref(RtEmit *e, const RtType *t, const RtGenericSig *sig, const char *storage) {
    Mangler m = { .e = e, .symbolic = true, .sig = sig };
    if (!put_type(&m, t)) return NULL;
    put(&m, storage);
    /* the name: the text with underscores for references, then what they refer to */
    Mangler name = { .e = e };
    put(&name, "_symbolic ");
    size_t at = 0;
    for (size_t i = 0; i < m.nrefs; i++) {
        put_bytes(&name, m.buf + at, m.refs[i].offset - at);
        put(&name, "_____");
        at = m.refs[i].offset + 5u;
    }
    put_bytes(&name, m.buf + at, m.len - at);
    const size_t before_refs = name.len;
    Mangler in = { .e = e };        /* one after the other: a later name refers back to parts of earlier ones */
    for (size_t i = 0; i < m.nrefs; i++) {
        const RtDecl *d = m.refs[i].decl;
        size_t from = in.len;
        in.merge_count = 0;     /* a space stands between two names, so their letters are not joined */
        if (m.refs[i].symbol) {
            put(&name, " ");
            put_bytes(&name, m.refs[i].symbol + 3, strlen(m.refs[i].symbol) - 5u);      /* without _$s and MQ */
            continue;
        }
        if (!d) {
            const RtOpenShape *s = rt_open_shape(e, m.refs[i].shaped);
            if (!s || !put_shape(&in, s)) return NULL;
        } else {
            in.no_inverse = true;
            const bool ok = put_decl(&in, d);
            in.no_inverse = false;
            if (!ok || !put_inverse_context(&in, d)) {
                /* a type with a parameter that need not be copyable is named like the place of its members */
                if (!in.in_body) return NULL;
                break;
            }
        }
        put(&name, " ");
        put_bytes(&name, in.buf + from, in.len - from);
    }
    if (in.in_body && !spell_refs(&m, &name, before_refs)) return NULL;
    MeBuilder *me = &e->mod->me;
    int found = me_find_sym(me, name.buf);
    if (found >= 0 && me->syms[found].sec_idx >= 0) return name.buf;
    /* pointers first: they go to another section and may themselves be new */
    const char **targets = ARENA_ALLOC_N(e->arena, const char *, m.nrefs + 1u);
    for (size_t i = 0; i < m.nrefs; i++) {
        const RtDecl *d = m.refs[i].decl;
        if (!d && m.refs[i].shaped) {
            const RtShape *shape = rt_shape(e, m.refs[i].shaped);
            if (!shape) return NULL;
            targets[i] = shape->symbol;
            m.buf[m.refs[i].offset] = shape->shared ? 11 : 10;
            continue;
        }
        const char *s = m.refs[i].symbol ? m.refs[i].symbol : rt_symbol(e, d, RT_SYM_DESCRIPTOR);
        bool direct = d->origin == RT_ORIGIN_FILE || d->origin == RT_ORIGIN_C;
        if (d->origin == RT_ORIGIN_C && !rt_need_foreign(e, d)) return NULL;
        targets[i] = direct ? s : rt_indirect_symbol(e, s);
        if (!direct) m.buf[m.refs[i].offset] = 2;
    }
    int sec = me_sec(me, "__TEXT", "__swift5_typeref", 1, 0);
    me_align(me, sec, 1);
    me_def_here(me, name.buf, sec, true, true, true);
    at = 0;
    for (size_t i = 0; i < m.nrefs; i++) {
        me_emit(me, sec, m.buf + at, m.refs[i].offset + 1u - at);
        me_emit_rel32(me, sec, targets[i], name.buf, -(int32_t)(m.refs[i].offset + 1u));
        at = m.refs[i].offset + 5u;
    }
    me_emit(me, sec, m.buf + at, m.len - at + 1u);
    return me_error(me) ? (rt_refuse(e, "%s", me_error(me)), NULL) : name.buf;
}

const char *rt_typeref(RtEmit *e, const RtType *t, const RtGenericSig *sig) { return typeref(e, t, sig, ""); }

const char *rt_descriptor_typeref(RtEmit *e, const RtDecl *d) {
    RtType t = { .kind = RT_TY_NOMINAL, .decl = d };
    return typeref(e, &t, NULL, "");
}

const char *rt_field_typeref(RtEmit *e, const RtField *f, const RtGenericSig *sig) {
    static const char *const kStorage[] = { [RT_REF_STRONG] = "", [RT_REF_WEAK] = "Xw", [RT_REF_UNOWNED] = "Xo",
                                            [RT_REF_UNMANAGED] = "Xu" };
    return typeref(e, f->type, sig, kStorage[f->ref]);
}

/* ---- Canonical signatures ---- */

static size_t assoc_depth(const RtType *t) {
    size_t n = 0;
    for (; t->kind == RT_TY_ASSOC; t = t->result) n++;
    return n;
}

/* Shorter paths first, then the parameters in order, then the names and the protocols that declare them. */
static int subject_order(const RtType *a, const RtType *b) {
    size_t x = assoc_depth(a), y = assoc_depth(b);
    if (x != y) return x < y ? -1 : 1;
    if (a->kind == RT_TY_ASSOC) {
        int c = subject_order(a->result, b->result);
        if (!c) c = strcmp(a->name, b->name);
        return c ? c : rt_proto_order(a->proto, b->proto);
    }
    if (a->depth != b->depth) return a->depth < b->depth ? -1 : 1;
    return a->index == b->index ? 0 : a->index < b->index ? -1 : 1;
}

static bool is_open(const RtType *t) { return t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC; }

static int req_order(const RtRequirement *a, const RtRequirement *b) {
    static const int kRank[] = { [RT_REQ_SUPERCLASS] = 0, [RT_REQ_ANY_OBJECT] = 1, [RT_REQ_CONFORMS] = 2,
                                 [RT_REQ_SAME_TYPE] = 3, [RT_REQ_SAME_SHAPE] = 4, [RT_REQ_INVERSE] = 5 };
    int c = subject_order(a->subject, b->subject);
    if (c) return c;
    if (kRank[a->kind] != kRank[b->kind]) return kRank[a->kind] < kRank[b->kind] ? -1 : 1;
    return a->kind == RT_REQ_CONFORMS ? rt_proto_order(a->proto, b->proto) : 0;
}

bool rt_sig_canonicalize(RtEmit *e, RtGenericSig *sig) {
    RtRequirement *v = ARENA_ALLOC_N(e->arena, RtRequirement, sig->nreqs + 1u);
    size_t n = 0;
    /* of two equal types the first stands for both: what is said about the other one is said about it */
    RtRequirement *turned = ARENA_ALLOC_N(e->arena, RtRequirement, sig->nreqs + 1u);
    size_t kept = 0;
    for (size_t i = 0; i < sig->nreqs; i++) {
        RtRequirement *q = &turned[kept];
        *q = sig->reqs[i];
        const RtType *a = q->subject, *b = q->type;
        if (q->kind == RT_REQ_SAME_TYPE && rt_type_equal(a, b)) continue;      /* T == T */
        kept++;
        if (q->kind != RT_REQ_SAME_TYPE || !is_open(b) || subject_order(a, b) <= 0) continue;
        q->subject = b;
        q->type = a;
    }
    sig->reqs = turned;
    sig->nreqs = kept;
    /* parameters that are equal are equally copyable; one that stands for a concrete type is not special */
    size_t np = sig->params ? rt_sig_param_count(sig) : 0;
    RtGenericParam *ps = ARENA_ALLOC_N(e->arena, RtGenericParam, np + 1u);
    for (size_t i = 0; i < np; i++) ps[i] = sig->params[i];
    for (size_t pass = 0; np && pass < 2; pass++)
        for (size_t i = 0; i < kept; i++) {
            const RtType *a = turned[i].subject, *b = turned[i].type;
            if (turned[i].kind != RT_REQ_SAME_TYPE || a->kind != RT_TY_PARAM) continue;
            RtGenericParam *p = &ps[rt_sig_param_ordinal(sig, a->depth, a->index)];
            if (!is_open(b)) p->not_copyable = p->not_escapable = false;
            if (b->kind != RT_TY_PARAM) continue;
            RtGenericParam *q = &ps[rt_sig_param_ordinal(sig, b->depth, b->index)];
            q->not_copyable = p->not_copyable |= q->not_copyable;
            q->not_escapable = p->not_escapable |= q->not_escapable;
        }
    if (np) sig->params = ps;
    for (size_t i = 0; i < sig->nreqs; i++) {
        if (turned[i].kind != RT_REQ_SAME_TYPE) continue;
        bool open = is_open(turned[i].type);
        const RtType *gone = open ? turned[i].type : turned[i].subject;
        for (size_t k = 0; k < sig->nreqs; k++) {
            if (k == i) continue;
            for (int side = 0; side < 2; side++)
                for (const RtType *t = side ? turned[k].type : turned[k].subject; t && t->kind == RT_TY_ASSOC; t = t->result)
                    if (rt_type_equal(t->result, gone)) return rt_refuse(e, "requirement on a member of an equal type");
            if (turned[k].kind == RT_REQ_SAME_TYPE && !rt_type_equal(turned[k].subject, turned[i].subject) && rt_type_equal(turned[k].type, gone))
                return rt_refuse(e, "same-type requirement that affects others");
            if (open && turned[k].kind == RT_REQ_SAME_TYPE && rt_type_equal(turned[k].subject, turned[i].subject) && !rt_type_equal(turned[k].type, gone))
                return rt_refuse(e, "more than two equal types");
            if (!rt_type_equal(turned[k].subject, gone)) continue;
            if (!open || turned[k].kind == RT_REQ_SAME_TYPE) return rt_refuse(e, "same-type requirement that affects others");
            turned[k].subject = turned[i].subject;
        }
    }
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        bool drop = r->kind == RT_REQ_CONFORMS && rt_sig_implies(sig, r->subject, r->proto);
        for (size_t k = 0; k < sig->nreqs && !drop && r->kind == RT_REQ_CONFORMS; k++)
            drop = sig->reqs[k].kind == RT_REQ_SAME_TYPE && is_open(sig->reqs[k].type) &&
                   rt_type_equal(sig->reqs[k].subject, r->subject) && rt_sig_implies(sig, sig->reqs[k].type, r->proto);
        for (size_t k = 0; k < sig->nreqs && !drop; k++) {
            const RtRequirement *o = &sig->reqs[k];
            if (k == i || o->kind != r->kind || !rt_type_equal(o->subject, r->subject)) continue;
            if (r->kind == RT_REQ_CONFORMS) drop = (o->proto == r->proto && k < i) || (o->proto != r->proto && rt_protocol_inherits(o->proto, r->proto));
            else if (r->kind == RT_REQ_ANY_OBJECT || rt_type_equal(o->type, r->type)) drop = k < i;
        }
        if (r->kind == RT_REQ_ANY_OBJECT)
            for (size_t k = 0; k < sig->nreqs; k++)
                drop |= rt_type_equal(sig->reqs[k].subject, r->subject) &&
                        (sig->reqs[k].kind == RT_REQ_SUPERCLASS || (sig->reqs[k].proto && sig->reqs[k].proto->class_bound));
        if (drop) continue;
        size_t at = n++;
        for (; at > 0 && req_order(r, &v[at - 1u]) < 0; at--) v[at] = v[at - 1u];
        v[at] = *r;
    }
    sig->reqs = v;
    sig->nreqs = n;
    return true;
}
