/*
 * conf_names.c - names of protocol entries, conformances and witnesses, and the order of a witness table.
 *
 * A name here joins several entities (type, protocol, module, requirement), and substitutions reach across all of
 * them. So this file writes whole names itself instead of joining the names that rt_mangle.c gives.
 */
#include "conf.h"
#include "lexer.h"

#include <stdio.h>

/* ---- Equality of descriptions ---- */

static bool same_text(const char *a, const char *b) {
    return a == b || (a && b && strcmp(a, b) == 0);
}

static bool same_decl(const RtDecl *a, const RtDecl *b) {
    for (;; a = a->parent, b = b->parent) {
        if (a == b) return true;
        if (!a || !b || a->kind != b->kind || a->local_index != b->local_index) return false;
        /* Extensions and overloaded functions have no name that tells them apart. */
        if (a->kind >= RT_DECL_EXTENSION) return false;
        if (!same_text(a->name, b->name) || !same_text(a->discriminator, b->discriminator)) return false;
    }
}

static bool same_type(const RtType *a, const RtType *b);

static bool same_requirement(const RtRequirement *a, const RtRequirement *b) {
    if (a->kind != b->kind || !same_type(a->subject, b->subject)) return false;
    if (a->kind == RT_REQ_CONFORMS || a->kind == RT_REQ_INVERSE) return same_decl(a->proto, b->proto);
    return a->kind == RT_REQ_ANY_OBJECT || same_type(a->type, b->type);
}

static bool has_proto(const RtType *t, const RtDecl *p) {
    for (size_t i = 0; i < t->nprotos; i++)
        if (same_decl(t->protos[i], p)) return true;
    return false;
}

static bool same_type(const RtType *a, const RtType *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
    case RT_TY_OPAQUE:
        if (a->ordinal != b->ordinal) return false;
        /* fallthrough */
    case RT_TY_NOMINAL:
        if (!same_decl(a->decl, b->decl) || a->nargs != b->nargs) return false;
        for (size_t i = 0; i < a->nargs; i++)
            if (!same_type(a->args[i], b->args[i])) return false;
        return true;
    case RT_TY_FUNC:
        if (a->convention != b->convention || a->isolation != b->isolation || a->escaping != b->escaping ||
            a->throws != b->throws || a->async != b->async || a->sendable != b->sendable ||
            a->sending_result != b->sending_result || !same_type(a->error, b->error) ||
            !same_type(a->global_actor, b->global_actor) || !same_type(a->result, b->result))
            return false;
        /* fallthrough */
    case RT_TY_TUPLE:
        if (a->nelems != b->nelems) return false;
        for (size_t i = 0; i < a->nelems; i++) {
            const RtElem *x = &a->elems[i], *y = &b->elems[i];
            if (x->ownership != y->ownership || x->variadic != y->variadic || x->autoclosure != y->autoclosure ||
                x->isolated != y->isolated || x->sending != y->sending || !same_type(x->type, y->type) ||
                (a->kind == RT_TY_TUPLE && !same_text(x->label, y->label)))
                return false;
        }
        return true;
    case RT_TY_EXISTENTIAL:
        if (a->nprotos != b->nprotos || a->any_object != b->any_object || a->nconstraints != b->nconstraints ||
            !same_type(a->superclass, b->superclass))
            return false;
        for (size_t i = 0; i < a->nprotos; i++)
            if (!has_proto(b, a->protos[i])) return false;
        for (size_t i = 0; i < a->nconstraints; i++)
            if (!same_requirement(&a->constraints[i], &b->constraints[i])) return false;
        return true;
    case RT_TY_METATYPE:
    case RT_TY_EXIST_METATYPE:
        return same_type(a->result, b->result);
    case RT_TY_PARAM:
        return a->depth == b->depth && a->index == b->index;
    case RT_TY_ASSOC:
        return same_text(a->name, b->name) && same_decl(a->proto, b->proto) && same_type(a->result, b->result);
    case RT_TY_BUILTIN:
        return same_text(a->name, b->name);
    case RT_TY_PACK:
        if (a->nargs != b->nargs) return false;
        for (size_t i = 0; i < a->nargs; i++)
            if (!same_type(a->args[i], b->args[i])) return false;
        return true;
    case RT_TY_PACK_EXPANSION:
        return same_type(a->result, b->result);
    case RT_TY_INTEGER:
        return a->integer == b->integer;
    }
    return false;
}

/* ---- The writer ---- */

/* What a substitution stands for: exactly one member is set. */
typedef struct {
    const char *ident;
    const RtDecl *decl;         /* a type or protocol without arguments */
    const RtType *type;
} Subst;

/* The scheme has one letter for each word, so only the first 26 can be referred to. */
#define NWORDS 26

typedef struct {
    RtEmit *e;
    bool ok;
    char *buf;
    size_t len, cap;
    struct { size_t at, len; } words[NWORDS];
    size_t nwords;
    Subst *subs;
    size_t nsubs, subcap;
    size_t merge_at, merge_len;     /* the last letter substitution, which the next one may join */
    unsigned merge_count;
    bool merge_std;
    const RtGenericSig *sig;        /* of the entity being named, or NULL */
    const ConfProtocol *proto;      /* tells what associated types conform to; may be NULL */
    const RtDecl *entity;           /* the function whose own opaque results are being named */
    bool in_existential;            /* PARAM(0,0) is the Self of a constrained existential */
    bool in_signature;              /* keep both sides of each same-type requirement */
    bool in_body;                   /* gave up: what it names is left to RtEmit.spell */
} Names;

static bool fail(Names *n, const char *why) {
    n->ok = false;
    return rt_refuse(n->e, "%s", why);
}

static void names_init(Names *n, RtEmit *e) {
    memset(n, 0, sizeof(*n));
    n->e = e;
    n->ok = true;
}

static void put(Names *n, const char *text, size_t len) {
    if (!n->ok) return;
    if (len >= n->cap - n->len) {
        size_t cap = n->cap ? n->cap * 2 : 128;
        while (cap - n->len <= len) cap *= 2;
        char *p = (char *)arena_alloc(n->e->arena, cap, 1);
        if (!p) { fail(n, "out of memory"); return; }
        if (n->len) memcpy(p, n->buf, n->len);
        n->buf = p;
        n->cap = cap;
    }
    memcpy(n->buf + n->len, text, len);
    n->len += len;
    n->buf[n->len] = '\0';
}

static void puts_(Names *n, const char *text) { put(n, text, strlen(text)); }

static void put_num(Names *n, size_t v) {
    char t[32];
    int w = snprintf(t, sizeof(t), "%zu", v);
    put(n, t, (size_t)w);
}

/* 0 is "_", 1 is "0_", 2 is "1_". */
static void put_index(Names *n, size_t v) {
    if (v) put_num(n, v - 1);
    puts_(n, "_");
}

/* ---- Substitutions ---- */

static void add_subst(Names *n, Subst s) {
    if (!n->ok) return;
    if (n->nsubs == n->subcap) {
        size_t cap = n->subcap ? n->subcap * 2 : 16;
        Subst *p = ARENA_ALLOC_N(n->e->arena, Subst, cap);
        if (!p) { fail(n, "out of memory"); return; }
        if (n->nsubs) memcpy(p, n->subs, n->nsubs * sizeof(*p));
        n->subs = p;
        n->subcap = cap;
    }
    n->subs[n->nsubs++] = s;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* Join `text` with the substitution written just before: "AB" + "B" is "A2B", "AB" + "C" is "AbC". */
static bool merge_subst(Names *n, const char *text, bool std) {
    size_t tl = strlen(text);
    if (n->merge_count > 0 && n->merge_count < 2048 && n->len == n->merge_at + n->merge_len && n->merge_std == std) {
        const char *last = n->buf + n->merge_at;
        size_t ll = n->merge_len;
        while (ll && is_digit(*last)) { last++; ll--; }
        bool same = ll == tl && memcmp(last, text, tl) == 0;
        if (!same && !std) {
            char low = (char)(last[ll - 1] - 'A' + 'a');
            n->merge_at = n->len;
            n->merge_count = 1;
            n->merge_len = tl;
            n->len--;
            put(n, &low, 1);
            put(n, text, tl);
            return true;
        }
        if (same) {
            n->merge_count++;
            n->len = n->merge_at;
            put_num(n, n->merge_count);
            put(n, text, tl);
            n->merge_len = n->len - n->merge_at;
            return true;
        }
    }
    n->merge_at = n->len + 1;
    n->merge_len = tl;
    n->merge_count = 1;
    n->merge_std = std;
    return false;
}

static void put_subst(Names *n, size_t index) {
    if (!n->ok) return;
    if (index >= 26) {
        puts_(n, "A");
        put_index(n, index - 26);
        return;
    }
    char t[2] = { (char)('A' + index), 0 };
    if (merge_subst(n, t, false)) return;
    puts_(n, "A");
    puts_(n, t);
}

/* "Si", "SS", "ScM": the letters after S merge when they repeat. */
static void put_standard(Names *n, const char *code) {
    if (!n->ok) return;
    if (code[0] != 'S' || !code[1]) { puts_(n, code); return; }
    if (merge_subst(n, code + 1, true)) return;
    puts_(n, code);
}

static bool same_subst(const Subst *a, const Subst *b) {
    if (a->ident || b->ident) return same_text(a->ident, b->ident);
    if (a->decl || b->decl) return a->decl && b->decl && same_decl(a->decl, b->decl);
    return a->type && b->type && same_type(a->type, b->type);
}

static bool try_subst(Names *n, Subst s) {
    for (size_t i = 0; i < n->nsubs; i++) {
        if (!same_subst(&n->subs[i], &s)) continue;
        put_subst(n, i);
        return true;
    }
    return false;
}

/* ---- Identifiers ---- */

static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool is_ident_start(char c) { return is_upper(c) || (c >= 'a' && c <= 'z') || c == '_' || c == '$'; }

/* Read one UTF-8 sequence. Returns its length, 0 if it is not valid. */
static size_t read_utf8(const char *s, uint32_t *out) {
    const unsigned char *p = (const unsigned char *)s;
    size_t len = p[0] < 0x80 ? 1 : p[0] >= 0xF0 && p[0] < 0xF8 ? 4 : p[0] >= 0xE0 ? 3 : p[0] >= 0xC2 ? 2 : 0;
    if (!len || p[0] >= 0xF8) return 0;
    uint32_t c = len == 1 ? p[0] : p[0] & (0x7Fu >> len);
    for (size_t i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        c = c << 6 | (p[i] & 0x3Fu);
    }
    *out = c;
    return len;
}

/* Punycode with the digits a-z, A-J. ASCII characters that a symbol cannot hold are moved to 0xD800 and up. */
static bool put_punycode(Names *n, const char *ident) {
    size_t bytes = strlen(ident), count = 0, basic = 0;
    uint32_t *cp = ARENA_ALLOC_N(n->e->arena, uint32_t, bytes + 1);
    Names out;
    names_init(&out, n->e);
    if (!cp) return fail(n, "out of memory");
    for (size_t i = 0; i < bytes;) {
        uint32_t c = 0;
        size_t len = read_utf8(ident + i, &c);
        if (!len) return fail(n, "identifier is not valid UTF-8");
        if (c < 0x80 && !is_ident_start((char)c) && !(is_digit((char)c) && i > 0)) c += 0xD800;
        if (c < 0x80) { char ch = (char)c; put(&out, &ch, 1); basic++; }
        cp[count++] = c;
        i += len;
    }
    if (basic) puts_(&out, "_");
    uint32_t next = 128, delta = 0, bias = 72;
    for (size_t done = basic; done < count;) {
        uint32_t low = UINT32_MAX;
        for (size_t i = 0; i < count; i++)
            if (cp[i] >= next && cp[i] < low) low = cp[i];
        if ((uint64_t)(low - next) * (done + 1) > UINT32_MAX - delta) return fail(n, "identifier is too long");
        delta += (low - next) * (uint32_t)(done + 1);
        next = low;
        for (size_t i = 0; i < count; i++) {
            if (cp[i] < next) delta++;
            if (cp[i] != next) continue;
            uint32_t q = delta;
            for (uint32_t k = 36;; k += 36) {
                uint32_t t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                uint32_t d = q < t ? q : t + (q - t) % (36 - t);
                char ch = (char)(d < 26 ? 'a' + d : 'A' + (d - 26));
                put(&out, &ch, 1);
                if (q < t) break;
                q = (q - t) / (36 - t);
            }
            uint32_t points = (uint32_t)done + 1, k = 0;
            delta = done == basic ? delta / 700 : delta / 2;
            delta += delta / points;
            for (; delta > 455; k += 36) delta /= 35;
            bias = k + 36 * delta / (delta + 38);
            delta = 0;
            done++;
        }
        delta++;
        next++;
    }
    if (!out.ok) return fail(n, "out of memory");
    puts_(n, "00");
    put_num(n, out.len);
    if (out.len && (is_digit(out.buf[0]) || out.buf[0] == '_')) puts_(n, "_");
    put(n, out.buf ? out.buf : "", out.len);
    return n->ok;
}

static bool word_ends(char c, char before) {
    return c == '_' || c == '\0' || (!is_upper(before) && is_upper(c));
}

static bool is_plain_ident(const char *s) {
    if (!is_ident_start(*s)) return false;
    for (s++; *s; s++)
        if (!is_ident_start(*s) && !is_digit(*s)) return false;
    return true;
}

static void put_spelled_ident(Names *n, const char *ident) {
    typedef struct { size_t at; size_t word; } Use;
    size_t len = strlen(ident), known = n->nwords, nuses = 0;
    if (!len) { fail(n, "empty identifier"); return; }
    if (!is_plain_ident(ident)) { put_punycode(n, ident); return; }
    Use *uses = ARENA_ALLOC_N(n->e->arena, Use, len + 1);
    if (!uses) { fail(n, "out of memory"); return; }
    size_t start = SIZE_MAX;
    for (size_t pos = 0; pos <= len; pos++) {
        char c = ident[pos];
        if (start != SIZE_MAX && word_ends(c, ident[pos - 1])) {
            size_t wl = pos - start, w = 0;
            for (; w < n->nwords; w++) {
                const char *base = w < known ? n->buf : ident;
                if (n->words[w].len == wl && memcmp(base + n->words[w].at, ident + start, wl) == 0) break;
            }
            if (w < n->nwords) {
                uses[nuses].at = start;
                uses[nuses++].word = w;
            } else if (wl >= 2 && n->nwords < NWORDS) {
                n->words[n->nwords].at = start;     /* in `ident` until it is written */
                n->words[n->nwords++].len = wl;
            }
            start = SIZE_MAX;
        }
        if (start == SIZE_MAX && c && !is_digit(c) && c != '_') start = pos;
    }
    if (nuses) puts_(n, "0");
    size_t pos = 0, fresh = known;
    for (size_t u = 0; u <= nuses; u++) {
        size_t stop = u < nuses ? uses[u].at : len;
        if (pos < stop) {
            put_num(n, stop - pos);
            size_t at = n->len;
            put(n, ident + pos, stop - pos);
            while (fresh < n->nwords && n->words[fresh].at < stop) {
                n->words[fresh].at = at + (n->words[fresh].at - pos);
                fresh++;
            }
            pos = stop;
        }
        if (u < nuses) {
            pos += n->words[uses[u].word].len;
            char c = (char)((u + 1 < nuses ? 'a' : 'A') + uses[u].word);
            put(n, &c, 1);
            if (u + 1 == nuses && pos == len) puts_(n, "0");
        }
    }
}

static void put_ident(Names *n, const char *ident) {
    Subst s = { .ident = ident };
    if (!n->ok || try_subst(n, s)) return;
    put_spelled_ident(n, ident);
    add_subst(n, s);
}

/* "_<32 hex digits>"; the length in front of it is optional in a description. */
static void put_discriminator(Names *n, const char *text) {
    while (is_digit(*text)) text++;
    put_ident(n, text);
}

/* ---- Declarations ---- */

static void put_type(Names *n, const RtType *t);
static void put_context(Names *n, const RtDecl *c);
static void put_signature(Names *n, const RtGenericSig *sig, const RtGenericSig *outer);
static void put_entity(Names *n, const RtDecl *d, RtMethodKind kind);

static bool is_module(const RtDecl *d, const char *name) {
    return d && d->kind == RT_DECL_MODULE && same_text(d->name, name);
}

static void put_module(Names *n, const RtDecl *m) {
    if (!m || m->kind != RT_DECL_MODULE) { fail(n, "declaration outside of a module"); return; }
    if (is_module(m, "Swift")) puts_(n, "s");
    else if (is_module(m, "__C")) puts_(n, "So");
    else if (is_module(m, "__C_Synthesized")) puts_(n, "SC");
    else put_ident(n, m->name);
}

static const RtDecl *module_of(const RtDecl *d) {
    while (d && d->kind != RT_DECL_MODULE) d = d->parent;
    return d;
}

static size_t param_count(const RtDecl *d) {
    return d->type && d->type->kind == RT_TY_FUNC ? d->type->nelems : 0;
}

static void put_decl_name(Names *n, const RtDecl *d) {
    const char *name = d->name;
    if (!name) { fail(n, "declaration without a name"); return; }
    /* An imported declaration goes by its name in Objective-C or C. */
    if (d->origin == RT_ORIGIN_OBJC && d->objc_name) name = d->objc_name;
    else if (d->origin == RT_ORIGIN_C && d->mangled) name = d->mangled;
    if (d->kind == RT_DECL_FUNC && lexer_is_operator_name(sv_from_cstr(name))) {
        static const char from[] = "&@/=><*!|+?%-~^.", to[] = "acdeglmnopqrstxz";
        char *t = arena_copy_cstr(n->e->arena, name);
        if (!t) { fail(n, "out of memory"); return; }
        for (char *p = t; *p; p++) {
            const char *at = strchr(from, *p);
            if (at) *p = to[at - from];
        }
        put_ident(n, t);
        if (param_count(d) == 2) puts_(n, "oi");
        else fail(n, "the description does not tell a prefix operator from a postfix one");
        return;
    }
    put_ident(n, name);
    if (d->discriminator) {
        put_discriminator(n, d->discriminator);
        puts_(n, "LL");
    } else if (d->kind != RT_DECL_MODULE && d->parent &&
               (d->parent->kind == RT_DECL_FUNC || d->parent->kind == RT_DECL_VAR ||
                d->parent->kind == RT_DECL_SUBSCRIPT)) {
        puts_(n, "L");
        put_index(n, d->local_index);
    }
}

/* Module and name of a protocol, without a mark for its kind. */
static void put_protocol(Names *n, const RtDecl *p) {
    if (!p || p->kind != RT_DECL_PROTOCOL) { fail(n, "requirement without a protocol"); return; }
    if (p->mangled && p->origin == RT_ORIGIN_EXTERNAL) { put_standard(n, p->mangled); return; }
    put_context(n, p->parent);
    put_decl_name(n, p);
}

/* A type or protocol without arguments. */
static void put_nominal(Names *n, const RtDecl *d) {
    if (!n->ok) return;
    if (d->mangled && d->origin == RT_ORIGIN_EXTERNAL) { put_standard(n, d->mangled); return; }
    Subst s = { .decl = d };
    if (try_subst(n, s)) return;
    put_context(n, d->parent);
    put_decl_name(n, d);
    if (d->letters) puts_(n, d->letters);
    else switch (d->kind) {
    case RT_DECL_STRUCT: puts_(n, "V"); break;
    case RT_DECL_ENUM: puts_(n, "O"); break;
    case RT_DECL_CLASS: puts_(n, "C"); break;
    case RT_DECL_PROTOCOL: puts_(n, "P"); break;
    default: fail(n, "not a type"); break;
    }
    add_subst(n, s);
}

static size_t sig_params(const RtGenericSig *s) {
    size_t c = 0;
    for (size_t i = 0; s && i < s->ndepths; i++) c += s->params_per_depth[i];
    return c;
}

static bool sig_has(const RtGenericSig *s, const RtRequirement *r) {
    for (size_t i = 0; i < s->nreqs; i++)
        if (same_requirement(&s->reqs[i], r)) return true;
    return false;
}

static bool sig_same(const RtGenericSig *a, const RtGenericSig *b) {
    if (a->ndepths != b->ndepths || a->nreqs != b->nreqs) return false;
    for (size_t i = 0; i < a->ndepths; i++)
        if (a->params_per_depth[i] != b->params_per_depth[i]) return false;
    for (size_t i = 0; i < a->nreqs; i++)
        if (!sig_has(b, &a->reqs[i])) return false;
    return true;
}

static void put_context(Names *n, const RtDecl *c) {
    if (!c) { fail(n, "declaration outside of a module"); return; }
    switch (c->kind) {
    case RT_DECL_MODULE:
        put_module(n, c);
        return;
    case RT_DECL_EXTENSION: {
        const RtDecl *x = c->extended;
        bool constrained = !sig_same(&c->sig, &x->sig);
        /* A protocol's own signature is only implied by its description. */
        if (x->kind == RT_DECL_PROTOCOL) constrained = c->sig.nreqs > 1;
        put_nominal(n, x);
        if (x->kind != RT_DECL_PROTOCOL && !constrained && same_decl(module_of(c), module_of(x))) return;
        put_module(n, module_of(c));
        if (constrained) {
            RtRequirement self = { 0 };
            RtType param = { 0 };
            RtGenericSig outer = x->sig;
            if (x->kind == RT_DECL_PROTOCOL) {
                static const unsigned one = 1;
                param.kind = RT_TY_PARAM;
                self.subject = &param;
                self.proto = x;
                outer = (RtGenericSig){ &one, 1, &self, 1, NULL };
            }
            put_signature(n, &c->sig, &outer);
        }
        puts_(n, "E");
        return;
    }
    case RT_DECL_FUNC:
        put_entity(n, c, same_text(c->name, "init") ? RT_M_INIT : RT_M_METHOD);
        return;
    case RT_DECL_VAR:
    case RT_DECL_SUBSCRIPT:
        put_entity(n, c, RT_M_GETTER);
        return;
    case RT_DECL_BODY:
        n->in_body = true;
        n->ok = false;
        return;
    default:
        put_nominal(n, c);
        return;
    }
}

/* ---- Types ---- */

/* An operator that names a generic parameter: Self and the first one are "z". */
static void put_param_op(Names *n, const char *op, const RtType *p) {
    puts_(n, op);
    if (n->in_existential) {
        if (p->depth || p->index) fail(n, "constraint of an existential on something else than its Self");
        puts_(n, "s");
    } else if (p->depth > 0) {
        puts_(n, "d");
        put_index(n, p->depth - 1);
        put_index(n, p->index);
    } else if (p->index == 0) {
        puts_(n, "z");
    } else {
        put_index(n, p->index - 1);
    }
}

/* ---- What a type parameter conforms to ---- */

typedef struct {
    const RtDecl **list;
    size_t n, cap;
} Protos;

static bool inherits(const RtDecl *p, const RtDecl *from) {
    for (size_t i = 0; i < p->ninherited; i++)
        if (same_decl(p->inherited[i], from) || inherits(p->inherited[i], from)) return true;
    return false;
}

/* Add `p` unless another one in the list implies it. */
static void add_proto(Names *n, Protos *v, const RtDecl *p) {
    size_t k = 0;
    if (!n->ok) return;
    for (size_t i = 0; i < v->n; i++)
        if (same_decl(v->list[i], p) || inherits(v->list[i], p)) return;
    for (size_t i = 0; i < v->n; i++)
        if (!inherits(p, v->list[i])) v->list[k++] = v->list[i];
    v->n = k;
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        const RtDecl **list = ARENA_ALLOC_N(n->e->arena, const RtDecl *, cap);
        if (!list) { fail(n, "out of memory"); return; }
        if (v->n) memcpy(list, v->list, v->n * sizeof(*list));
        v->list = list;
        v->cap = cap;
    }
    v->list[v->n++] = p;
}

/* Whether `t` is what `path`, a type in terms of Self, means for `self`. */
static bool is_member(const RtType *t, const RtType *self, const RtType *path) {
    for (; path->kind == RT_TY_ASSOC; t = t->result, path = path->result)
        if (t->kind != RT_TY_ASSOC || !same_text(t->name, path->name)) return false;
    return path->kind == RT_TY_PARAM && same_type(t, self);
}

/* What `p` and the protocols it inherits from demand of `t`, an associated type somewhere below `self`. */
static void add_demands(Names *n, Protos *v, const RtDecl *p, const RtType *self, const RtType *t) {
    const RtRequirement *reqs = p->sig.reqs;
    size_t nreqs = p->sig.nreqs;
    if (n->proto && same_decl(p, n->proto->decl)) {
        reqs = n->proto->reqs;
        nreqs = n->proto->nreqs;
    }
    for (size_t i = 0; i < nreqs; i++)
        if (reqs[i].kind == RT_REQ_CONFORMS && reqs[i].subject->kind == RT_TY_ASSOC &&
            is_member(t, self, reqs[i].subject))
            add_proto(n, v, reqs[i].proto);
    for (size_t i = 0; i < p->ninherited; i++) add_demands(n, v, p->inherited[i], self, t);
}

static Protos bounds_of(Names *n, const RtType *t) {
    Protos v = { 0 };
    for (size_t i = 0; i < n->sig->nreqs; i++)
        if (n->sig->reqs[i].kind == RT_REQ_CONFORMS && same_type(n->sig->reqs[i].subject, t))
            add_proto(n, &v, n->sig->reqs[i].proto);
    for (const RtType *up = t; up->kind == RT_TY_ASSOC;) {
        up = up->result;
        Protos of = bounds_of(n, up);
        for (size_t i = 0; i < of.n; i++) add_demands(n, &v, of.list[i], up, t);
    }
    return v;
}

/* The name of an associated type also needs its protocol unless the base conforms to exactly one. The Self of a
 * constrained existential is looked up in the signature around it, where it may be unknown or another parameter. */
static void put_assoc_name(Names *n, const RtType *t) {
    if (!t->proto) { fail(n, "associated type without a protocol"); return; }
    if (!n->ok) return;
    put_ident(n, t->name);
    size_t bounds = 0;
    if (n->sig) {
        bounds = bounds_of(n, t->result).n;
        if (!bounds && n->in_existential) return;
        if (!bounds) { fail(n, "cannot tell what the base of an associated type conforms to"); return; }
    }
    if (bounds != 1) put_nominal(n, t->proto);
}

/* The names on the way from the parameter to `t`. Returns the parameter; *deep tells whether there were several. */
static const RtType *put_assoc_path(Names *n, const RtType *t, bool *deep) {
    const RtType *base = t->result;
    if (base && base->kind == RT_TY_PARAM) {
        put_assoc_name(n, t);
        *deep = false;
        return base;
    }
    size_t count = 1;
    for (; base && base->kind == RT_TY_ASSOC; base = base->result) count++;
    if (!base || base->kind != RT_TY_PARAM) { fail(n, "associated type of something else than a parameter"); return NULL; }
    for (size_t i = count; i-- > 0;) {
        const RtType *m = t;
        for (size_t k = 0; k < i; k++) m = m->result;
        put_assoc_name(n, m);
        if (i + 1 == count) puts_(n, "_");
    }
    *deep = true;
    return base;
}

/* Swift orders protocols by module and then by name; a nested one follows by its own name. */
static int proto_order(const RtDecl *a, const RtDecl *b) {
    const RtDecl *ma = module_of(a), *mb = module_of(b);
    int c = strcmp(ma && ma->name ? ma->name : "", mb && mb->name ? mb->name : "");
    return c ? c : strcmp(a->name, b->name);
}

static void put_requirement(Names *n, const RtRequirement *r, bool existential) {
    if (!n->ok) return;
    if (r->kind == RT_REQ_SAME_SHAPE || r->kind == RT_REQ_INVERSE) {
        fail(n, "requirement on packs, or on a member type that need not be copyable, in the name of a conformance");
        return;
    }
    if (r->kind == RT_REQ_CONFORMS) put_protocol(n, r->proto);
    else if (r->kind != RT_REQ_ANY_OBJECT) put_type(n, r->type);
    const RtType *s = r->subject;
    /* Operators for: a substituted member, one name, several names, a parameter. */
    static const char *const ops[4][4] = {
        [RT_REQ_CONFORMS] = { "RQ", "Rp", "RP", "R" },
        [RT_REQ_SAME_TYPE] = { "RS", "Rt", "RT", "Rs" },
        [RT_REQ_SUPERCLASS] = { "RB", "Rc", "RC", "Rb" },
        [RT_REQ_ANY_OBJECT] = { "RL", "Rm", "RM", "Rl" },
    };
    if (s->kind == RT_TY_ASSOC) {
        Subst key = { .type = s };
        if (try_subst(n, key)) {
            puts_(n, ops[r->kind][0]);
        } else {
            bool deep = false, outside = n->in_existential;
            n->in_existential = existential;
            const RtType *base = put_assoc_path(n, s, &deep);
            if (!base) return;
            add_subst(n, key);
            put_param_op(n, ops[r->kind][deep ? 2 : 1], base);
            n->in_existential = outside;
        }
    } else if (s->kind == RT_TY_PARAM && !existential) {
        put_param_op(n, ops[r->kind][3], s);
    } else {
        fail(n, "requirement on something else than a parameter");
        return;
    }
    if (r->kind == RT_REQ_ANY_OBJECT) puts_(n, "C");
}

static bool same_param_counts(const RtGenericSig *a, const RtGenericSig *b) {
    if (a->ndepths != b->ndepths) return false;
    for (size_t i = 0; i < a->ndepths; i++)
        if (a->params_per_depth[i] != b->params_per_depth[i]) return false;
    return true;
}

/* The part of `sig` that its context `outer` (or NULL) does not have. Writes nothing if there is none. */
static void put_signature(Names *n, const RtGenericSig *sig, const RtGenericSig *outer) {
    if (!n->ok || !sig || !sig_params(sig)) return;
    for (size_t i = 0; sig->params && i < sig_params(sig); i++) {
        const RtGenericParam *p = &sig->params[i];
        if (!p->is_pack && !p->is_value && !p->not_copyable && !p->not_escapable) continue;
        if (!n->e->spell) fail(n, "pack, value or suppressed parameter in the name of a conformance");
        n->in_body = true;
        n->ok = false;
        return;
    }
    if (outer && !sig_params(outer)) outer = NULL;
    if (outer && sig_same(sig, outer)) return;
    size_t first = outer ? outer->ndepths : 0;
    size_t fresh = 0;
    for (size_t d = first; d < sig->ndepths; d++) fresh += sig->params_per_depth[d];
    /* A single parameter without requirements has a short form that is used for the whole signature. */
    if (outer && !fresh && sig_params(outer) == 1 && !outer->nreqs) {
        outer = NULL;
        first = 0;
        fresh = sig_params(sig);
    }
    size_t nreqs = 0;
    const bool outside = n->in_signature;
    n->in_signature = true;
    for (size_t i = 0; i < sig->nreqs; i++) {
        if (outer && sig_has(outer, &sig->reqs[i])) continue;
        put_requirement(n, &sig->reqs[i], false);
        nreqs++;
    }
    n->in_signature = outside;
    if (!fresh && !nreqs) {
        if (!same_param_counts(sig, outer)) fail(n, "signature with an empty level");
        return;
    }
    if (fresh == 1 && sig->params_per_depth[first] == 1) { puts_(n, "l"); return; }
    puts_(n, "r");
    size_t last = sig->ndepths;
    while (last > first && !sig->params_per_depth[last - 1]) last--;
    for (size_t d = first; d < last; d++) {
        if (sig->params_per_depth[d]) put_index(n, sig->params_per_depth[d] - 1);
        else puts_(n, "z");
    }
    puts_(n, "l");
}

static bool is_error_type(const RtType *t) {
    return t->kind == RT_TY_EXISTENTIAL && t->nprotos == 1 && t->protos[0]->is_error && !t->superclass;
}

static bool is_never(const RtType *t) {
    return t->kind == RT_TY_NOMINAL && same_text(t->decl->name, "Never") && is_module(t->decl->parent, "Swift");
}

static void put_func_type(Names *n, const RtType *t, bool autoclosure);

/* `own` tells that this is a parameter of the function being named, where `sending` is not written. A `sending`
 * parameter is owned unless it says otherwise, and has no mark if it is shared. */
static void put_elem(Names *n, const RtElem *x, bool with_label, bool own) {
    if (x->autoclosure) put_func_type(n, x->type, true);
    else put_type(n, x->type);
    if (x->ownership == RT_OWN_INOUT) puts_(n, "z");
    else if (x->ownership == RT_OWN_SHARED) puts_(n, x->sending ? "" : "h");
    else if (x->ownership == RT_OWN_OWNED || x->sending) puts_(n, "n");
    if (x->isolated) puts_(n, "Yi");
    if (x->sending && !own) puts_(n, "Yu");
    if (with_label && x->label) put_ident(n, x->label);
    if (x->variadic) puts_(n, "d");
}

/* Result, parameters and effects. `d` is the function being named; a type inside a name has none. */
static void put_func_parts(Names *n, const RtType *t, const RtDecl *d) {
    if (t->result && !(t->result->kind == RT_TY_TUPLE && !t->result->nelems)) put_type(n, t->result);
    else puts_(n, "y");
    if (!t->nelems) {
        puts_(n, "y");
    } else if (t->nelems == 1 && !t->elems[0].variadic && t->elems[0].type->kind != RT_TY_TUPLE &&
               !(d && d->nlabels && d->labels[0])) {
        put_elem(n, &t->elems[0], false, d != NULL);
    } else {
        for (size_t i = 0; i < t->nelems; i++) {
            put_elem(n, &t->elems[i], false, d != NULL);
            if (!i) puts_(n, "_");
        }
        puts_(n, "t");
    }
    /* What the getter of a subscript may do is not part of its name. */
    if (d && d->kind == RT_DECL_SUBSCRIPT) return;
    if (t->async) puts_(n, "Ya");
    if (t->sendable) puts_(n, "Yb");
    if (t->error && !is_error_type(t->error)) {
        if (!is_never(t->error)) {
            put_type(n, t->error);
            puts_(n, "YK");
        }
    } else if (t->throws || t->error) {
        puts_(n, "K");
    }
    if (!d) {
        if (t->isolation == RT_ISO_GLOBAL_ACTOR) {
            if (!t->global_actor) { fail(n, "function type without its global actor"); return; }
            put_type(n, t->global_actor);
            puts_(n, "Yc");
        } else if (t->isolation == RT_ISO_ANY) {
            puts_(n, "YA");
        }
    }
    if (t->isolation == RT_ISO_NONISOLATED_NONSENDING) puts_(n, "YC");
    if (t->sending_result && !d) puts_(n, "YT");
}

static void put_func_type(Names *n, const RtType *t, bool autoclosure) {
    if (t->kind != RT_TY_FUNC) { fail(n, "autoclosure that is not a function"); return; }
    put_func_parts(n, t, NULL);
    switch (t->convention) {
    case RT_FN_THICK: puts_(n, autoclosure ? (t->escaping ? "XA" : "XK") : (t->escaping ? "c" : "XE")); break;
    case RT_FN_BLOCK: puts_(n, "XB"); break;
    case RT_FN_THIN: puts_(n, "Xf"); break;
    case RT_FN_C: puts_(n, "XC"); break;
    }
}

/* Arguments of a type, one group for each type around it. *used counts those that were written. */
static void put_args(Names *n, const RtDecl *d, const RtType *t, size_t *used, bool *first) {
    const RtDecl *up = d->parent;
    while (up && up->kind == RT_DECL_EXTENSION) up = up->extended;
    if (up && up->kind >= RT_DECL_FUNC) {
        if (sig_params(&up->sig)) { fail(n, "generic type inside a generic function"); return; }
        up = NULL;
    }
    size_t outer = 0;
    if (up && up->kind != RT_DECL_MODULE) {
        put_args(n, up, t, used, first);
        outer = up->sig.ndepths;
    }
    puts_(n, *first ? "y" : "_");
    *first = false;
    if (d->sig.ndepths <= outer) return;
    for (size_t k = 0; k < d->sig.params_per_depth[d->sig.ndepths - 1]; k++) {
        if (*used >= t->nargs) { fail(n, "generic type without all arguments"); return; }
        put_type(n, t->args[(*used)++]);
    }
}

static void put_nominal_type(Names *n, const RtType *t) {
    const RtDecl *d = t->decl;
    if (!t->nargs) {
        if (sig_params(&d->sig)) { fail(n, "generic type without arguments"); return; }
        put_nominal(n, d);
        return;
    }
    Subst s = { .type = t };
    if (try_subst(n, s)) return;
    if (t->nargs == 1 && same_text(d->mangled, "Sq")) {
        put_type(n, t->args[0]);
        puts_(n, "Sg");
    } else {
        size_t used = 0;
        bool first = true;
        put_nominal(n, d);
        put_args(n, d, t, &used, &first);
        if (n->ok && used != t->nargs) { fail(n, "generic type with too many arguments"); return; }
        puts_(n, "G");
    }
    add_subst(n, s);
}

static void put_existential(Names *n, const RtType *t) {
    const RtDecl **list = ARENA_ALLOC_N(n->e->arena, const RtDecl *, t->nprotos + 1);
    if (!list) { fail(n, "out of memory"); return; }
    for (size_t i = 0; i < t->nprotos; i++) {
        size_t k = i;
        for (; k && proto_order(list[k - 1], t->protos[i]) > 0; k--) list[k] = list[k - 1];
        list[k] = t->protos[i];
    }
    for (size_t i = 0; i < t->nprotos; i++) {
        put_protocol(n, list[i]);
        if (!i) puts_(n, "_");
    }
    if (!t->nprotos) puts_(n, "y");
    if (t->superclass) {
        put_type(n, t->superclass);
        puts_(n, "Xc");
    } else {
        puts_(n, t->any_object ? "Xl" : "p");
    }
    if (!t->nconstraints) return;
    for (size_t i = 0; i < t->nconstraints; i++) {
        put_requirement(n, &t->constraints[i], true);
        if (!i) puts_(n, "_");
    }
    puts_(n, "XP");
}

static void put_type(Names *n, const RtType *t) {
    if (!n->ok) return;
    if (!t) { fail(n, "missing type"); return; }
    switch (t->kind) {
    case RT_TY_NOMINAL:
        put_nominal_type(n, t);
        return;
    case RT_TY_TUPLE:
        if (!t->nelems) { puts_(n, "yt"); return; }
        if (t->nelems == 1 && !t->elems[0].label && t->elems[0].type->kind != RT_TY_PACK_EXPANSION) {
            put_type(n, t->elems[0].type);
            return;
        }
        for (size_t i = 0; i < t->nelems; i++) {
            put_elem(n, &t->elems[i], true, false);
            if (!i) puts_(n, "_");
        }
        puts_(n, "t");
        return;
    case RT_TY_FUNC:
        put_func_type(n, t, false);
        return;
    case RT_TY_EXISTENTIAL:
        put_existential(n, t);
        return;
    case RT_TY_METATYPE:
        put_type(n, t->result);
        puts_(n, "m");
        return;
    case RT_TY_EXIST_METATYPE:
        put_type(n, t->result);
        puts_(n, "Xp");
        return;
    case RT_TY_PARAM:
        if (!t->depth && !t->index) {
            puts_(n, "x");
        } else if (!t->depth) {
            puts_(n, "q");
            put_index(n, t->index - 1);
        } else {
            puts_(n, "qd");
            put_index(n, t->depth - 1);
            put_index(n, t->index);
        }
        return;
    case RT_TY_ASSOC: {
        Subst s = { .type = t };
        bool deep = false;
        /* The signature encodes A.Item == B.Item == C.Item as adjacent pairs.
         * Substituting C.Item for B.Item here would change the first pair. */
        for (size_t i = 0; !n->in_signature && n->sig && i < n->sig->nreqs; i++) {
            const RtRequirement *r = &n->sig->reqs[i];
            if (r->kind == RT_REQ_SAME_TYPE && same_type(r->subject, t)) { put_type(n, r->type); return; }
        }
        if (try_subst(n, s)) return;
        const RtType *base = put_assoc_path(n, t, &deep);
        if (!base) return;
        if (!base->depth && !base->index) puts_(n, deep ? "QZ" : "Qz");
        else put_param_op(n, deep ? "QY" : "Qy", base);
        add_subst(n, s);
        return;
    }
    case RT_TY_OPAQUE:
        if (!n->entity || t->decl != n->entity) { fail(n, "opaque type of another declaration"); return; }
        if (!t->ordinal) {
            puts_(n, "Qr");
        } else {
            puts_(n, "QR");
            put_index(n, t->ordinal - 1);
        }
        return;
    case RT_TY_BUILTIN:
        puts_(n, t->name);
        return;
    case RT_TY_PACK:
    case RT_TY_PACK_EXPANSION:
    case RT_TY_INTEGER:
        if (n->e->spell) {
            n->in_body = true;
            n->ok = false;
            return;
        }
        break;
    }
    fail(n, "pack or value argument in the name of a conformance");
}

/* ---- Members ---- */

static void put_labels(Names *n, const RtDecl *d) {
    size_t count = param_count(d);
    bool any = false;
    if (!count) return;
    if (d->nlabels && d->nlabels != count) { fail(n, "labels do not match the parameters"); return; }
    for (size_t i = 0; i < d->nlabels; i++) any |= d->labels[i] != NULL;
    if (!any) { puts_(n, "y"); return; }
    for (size_t i = 0; i < count; i++) {
        if (d->labels[i]) put_ident(n, d->labels[i]);
        else puts_(n, "_");
    }
}

/* The signature of the context of `d`, or NULL. For a protocol it is Self: P, kept in `store`. */
typedef struct {
    RtGenericSig sig;
    RtRequirement req;
    RtType self;
} SelfSig;

static const RtGenericSig *context_sig(const RtDecl *d, SelfSig *store) {
    const RtDecl *c = d->parent;
    static const unsigned one = 1;
    if (!c || c->kind == RT_DECL_MODULE) return NULL;
    if (c->kind != RT_DECL_PROTOCOL) return sig_params(&c->sig) ? &c->sig : NULL;
    memset(store, 0, sizeof(*store));
    store->self.kind = RT_TY_PARAM;
    store->req = (RtRequirement){ RT_REQ_CONFORMS, &store->self, c, NULL };
    store->sig = (RtGenericSig){ &one, 1, &store->req, 1, NULL };
    return &store->sig;
}

/* A function, or an accessor of a property or subscript. */
static void put_entity(Names *n, const RtDecl *d, RtMethodKind kind) {
    if (!n->ok) return;
    const RtGenericSig *old = n->sig;
    const RtDecl *old_entity = n->entity;
    SelfSig store;
    const RtGenericSig *outer = context_sig(d, &store);
    const char *accessor = kind == RT_M_GETTER ? "g" : kind == RT_M_SETTER ? "s" : kind == RT_M_MODIFY ? "M" : "r";
    bool is_func = kind == RT_M_METHOD || kind == RT_M_INIT;
    if (!d->type || (d->kind == RT_DECL_FUNC) != is_func || (d->kind != RT_DECL_VAR && d->type->kind != RT_TY_FUNC)) {
        fail(n, "member without a matching interface type");
        return;
    }
    put_context(n, d->parent);
    /* A member of a protocol may leave out that Self conforms to it. */
    RtGenericSig full = d->sig;
    if (!full.ndepths && outer) full = *outer;
    if (d->parent->kind == RT_DECL_PROTOCOL && full.nreqs + 1 && !sig_has(&full, &store.req)) {
        RtRequirement *reqs = ARENA_ALLOC_N(n->e->arena, RtRequirement, full.nreqs + 1);
        if (!reqs) { fail(n, "out of memory"); return; }
        reqs[0] = store.req;
        if (full.nreqs) memcpy(reqs + 1, full.reqs, full.nreqs * sizeof(*reqs));
        full.reqs = reqs;
        full.nreqs++;
    }
    n->sig = &full;
    n->entity = d;
    if (kind == RT_M_METHOD || d->kind == RT_DECL_VAR) put_decl_name(n, d);
    if (d->kind == RT_DECL_VAR) {
        /* A property that holds a function is written like a function without labels. */
        if (d->type->kind == RT_TY_FUNC && d->type->nelems) puts_(n, "y");
        put_type(n, d->type);
        puts_(n, "v");
        puts_(n, accessor);
    } else {
        put_labels(n, d);
        put_func_parts(n, d->type, d);
        if (kind != RT_M_METHOD) puts_(n, "c");
        size_t before = n->len;
        put_signature(n, &full, outer);
        if (kind != RT_M_METHOD && n->len != before) puts_(n, "u");
        if (d->kind == RT_DECL_SUBSCRIPT || kind == RT_M_INIT)
            if (d->discriminator) {
                put_discriminator(n, d->discriminator);
                puts_(n, "Ll");
            }
        if (kind == RT_M_METHOD) puts_(n, "F");
        else if (kind == RT_M_INIT) puts_(n, "fC");
        else { puts_(n, "i"); puts_(n, accessor); }
    }
    if (d->is_static && kind != RT_M_INIT) puts_(n, "Z");
    n->sig = old;
    n->entity = old_entity;
}

/* ---- Conformances ---- */

/* What a signature makes of a parameter: the first of several equal ones, or a type that it fixes. A parameter that
 * equals a member of another one stays, because parameters are preferred. */
static const RtType *reduced_param(const RtGenericSig *sig, const RtType *t) {
    for (size_t i = 0; t->kind == RT_TY_PARAM && i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (r->kind != RT_REQ_SAME_TYPE) continue;
        const RtType *other = same_type(r->subject, t) ? r->type : same_type(r->type, t) ? r->subject : NULL;
        if (!other || other->kind == RT_TY_ASSOC) continue;
        if (other->kind == RT_TY_PARAM &&
            (other->depth > t->depth || (other->depth == t->depth && other->index >= t->index))) continue;
        t = other;
        i = SIZE_MAX;       /* start again with the new type */
    }
    return t;
}

/* The type of a conformance as its witnesses see it, or the type itself if the signature fixes no parameter. */
static const RtType *reduced_type(Names *n, const ConfConformance *c) {
    const RtType *t = c->type;
    bool changed = false;
    if (!c->sig || !t || !t->nargs) return t;
    const RtType **args = ARENA_ALLOC_N(n->e->arena, const RtType *, t->nargs);
    RtType *copy = ARENA_ALLOC(n->e->arena, RtType);
    if (!args || !copy) { fail(n, "out of memory"); return t; }
    for (size_t i = 0; i < t->nargs; i++) {
        args[i] = reduced_param(c->sig, t->args[i]);
        changed |= args[i] != t->args[i];
    }
    if (!changed) return t;
    *copy = *t;
    copy->args = args;
    return copy;
}

/* The type with its own parameters, the protocol, the module, and the conditions if there are any. For a witness, a
 * type with fixed parameters replaces the declared one, and then no conditions follow. */
static void put_conformance(Names *n, const ConfConformance *c, bool witness) {
    const RtType *t = witness ? reduced_type(n, c) : c->type;
    const RtGenericSig *old = n->sig;
    const RtDecl *module = module_of(c->context);
    if (!t || t->kind != RT_TY_NOMINAL) { fail(n, "conformance of a type without a declaration"); return; }
    put_type(n, t);
    put_protocol(n, c->proto->decl);
    if (!module) { fail(n, "conformance outside of a module"); return; }
    if (c->imported) puts_(n, "SC");
    else put_module(n, module);
    n->sig = c->sig;
    if (c->sig && t == c->type) put_signature(n, c->sig, &t->decl->sig);
    n->sig = old;
}

static const char *finish(Names *n, const char *suffix) {
    puts_(n, suffix);
    return n->ok ? n->buf : NULL;
}

static bool has_params(const RtType *t) {
    if (!t) return false;
    if (t->kind == RT_TY_PARAM) return true;
    for (size_t i = 0; i < t->nargs; i++)
        if (has_params(t->args[i])) return true;
    for (size_t i = 0; i < t->nelems; i++)
        if (has_params(t->elems[i].type)) return true;
    for (size_t i = 0; i < t->nconstraints; i++)
        if (has_params(t->constraints[i].type)) return true;
    return has_params(t->result) || has_params(t->error) || has_params(t->superclass) || has_params(t->global_actor);
}

/* The end of a name that starts with the conformance `c`. */
static const char *finish_conformance(Names *n, const ConfConformance *c, const char *prefix, RtSpell more, const char *suffix) {
    if (!n->in_body) return finish(n, suffix);
    more.decl = c->type->decl;
    more.proto = c->proto->decl;
    return rt_spell(n->e, prefix, &more, suffix);
}

const char *conf_symbol(RtEmit *e, const ConfConformance *c, const char *suffix) {
    RtSpell more = { 0 };
    Names n;
    names_init(&n, e);
    puts_(&n, "_$s");
    /* A lazy table and its accessor are for one use of the type, which comes before the conformance. */
    if (strcmp(suffix, "Wl") == 0 || strcmp(suffix, "WL") == 0) {
        if (has_params(c->type)) { fail(&n, "lazy witness table of a generic type"); return NULL; }
        put_type(&n, c->type);
        more.lazy = c->type;
    }
    put_conformance(&n, c, false);
    return finish_conformance(&n, c, "_$s", more, suffix);
}

const char *conf_witness_symbol(RtEmit *e, const ConfConformance *c, const ConfRequirement *r) {
    Names n;
    names_init(&n, e);
    n.proto = c->proto;
    puts_(&n, "_$s");
    put_conformance(&n, c, true);
    put_entity(&n, r->member, r->kind);
    return finish(&n, "TW");
}

/* The names on the way to an associated type, each with its protocol. */
static void put_assoc_steps(Names *n, const RtType *t, bool *first) {
    if (!t || t->kind == RT_TY_PARAM) return;
    if (t->kind != RT_TY_ASSOC) { fail(n, "requirement on something else than an associated type"); return; }
    put_assoc_steps(n, t->result, first);
    put_assoc_name(n, t);
    if (*first) puts_(n, "_");
    *first = false;
}

const char *conf_assoc_reference(RtEmit *e, const ConfConformance *c, const ConfEntry *entry) {
    Names n;
    bool first = true;
    names_init(&n, e);
    puts_(&n, "_associated conformance ");
    put_conformance(&n, c, false);
    if (entry->kind == CONF_E_ASSOC_CONFORMANCE) put_assoc_steps(&n, c->proto->reqs[entry->index].subject, &first);
    put_protocol(&n, c->proto->reqs[entry->index].proto);
    const RtSpell more = { .needed = c->proto->reqs[entry->index].proto, .short_needed = true,
                           .subject = entry->kind == CONF_E_ASSOC_CONFORMANCE ? c->proto->reqs[entry->index].subject : NULL };
    return finish_conformance(&n, c, "_associated conformance ", more, "");
}

const char *conf_assoc_symbol(RtEmit *e, const ConfConformance *c, const ConfEntry *entry) {
    const ConfProtocol *p = c->proto;
    Names n;
    bool first = true;
    names_init(&n, e);
    puts_(&n, "_$s");
    put_conformance(&n, c, false);
    switch (entry->kind) {
    case CONF_E_BASE:
        put_nominal(&n, p->reqs[entry->index].proto);
        return finish_conformance(&n, c, "_$s", (RtSpell){ .needed = p->reqs[entry->index].proto }, "Wb");
    case CONF_E_ASSOC_TYPE:
        put_ident(&n, p->assocs[entry->index].name);
        return finish_conformance(&n, c, "_$s", (RtSpell){ .assoc = p->assocs[entry->index].name }, "Wt");
    case CONF_E_ASSOC_CONFORMANCE:
        put_assoc_steps(&n, p->reqs[entry->index].subject, &first);
        put_nominal(&n, p->reqs[entry->index].proto);
        return finish_conformance(&n, c, "_$s", (RtSpell){ .needed = p->reqs[entry->index].proto,
                                                           .subject = p->reqs[entry->index].subject }, "WT");
    case CONF_E_MEMBER:
        return conf_witness_symbol(e, c, &p->members[entry->index]);
    }
    fail(&n, "unknown kind of witness table entry");
    return NULL;
}

/* ---- The witness table ---- */

static const char *finish_entry(Names *n, const ConfProtocol *p, RtSpell more, const char *suffix) {
    if (!n->in_body) return finish(n, suffix);
    more.is_entry = true;
    more.decl = p->decl;
    return rt_spell(n->e, "_$s", &more, suffix);
}

static const char *entry_symbol(RtEmit *e, const ConfProtocol *p, const ConfEntry *x) {
    Names n;
    bool first = true;
    names_init(&n, e);
    n.proto = p;
    puts_(&n, "_$s");
    switch (x->kind) {
    case CONF_E_BASE:
        put_nominal(&n, p->decl);
        put_protocol(&n, p->reqs[x->index].proto);
        return finish_entry(&n, p, (RtSpell){ .needed = p->reqs[x->index].proto }, "Tb");
    case CONF_E_ASSOC_TYPE:
        put_ident(&n, p->assocs[x->index].name);
        put_nominal(&n, p->decl);
        return finish_entry(&n, p, (RtSpell){ .assoc = p->assocs[x->index].name }, "Tl");
    case CONF_E_ASSOC_CONFORMANCE:
        put_nominal(&n, p->decl);
        put_assoc_steps(&n, p->reqs[x->index].subject, &first);
        put_protocol(&n, p->reqs[x->index].proto);
        return finish_entry(&n, p, (RtSpell){ .needed = p->reqs[x->index].proto, .subject = p->reqs[x->index].subject }, "Tn");
    case CONF_E_MEMBER:
        put_entity(&n, p->members[x->index].member, p->members[x->index].kind);
        return finish(&n, "Tq");
    }
    fail(&n, "unknown kind of witness table entry");
    return NULL;
}

/* Whether a protocol that `d` inherits from already declares the associated type. */
static bool inherits_assoc(const RtDecl *d, const char *name) {
    for (size_t i = 0; i < d->ninherited; i++) {
        const RtDecl *b = d->inherited[i];
        for (size_t k = 0; k < b->nassoc; k++)
            if (same_text(b->assoc_names[k], name)) return true;
        if (inherits_assoc(b, name)) return true;
    }
    return false;
}

/* Marker protocols do not exist at run time, and Objective-C protocols have no witness tables. */
static bool has_table(const RtDecl *p) {
    return !p->is_marker && !p->is_objc && p->origin != RT_ORIGIN_OBJC;
}

const ConfEntry *conf_entries(RtEmit *e, const ConfProtocol *p, size_t *count) {
    size_t n = 0;
    *count = 0;
    ConfEntry *list = ARENA_ALLOC_N(e->arena, ConfEntry, p->nreqs + p->nassocs + p->nmembers + 1);
    if (!list) { rt_refuse(e, "out of memory"); return NULL; }
    /* Conformances of Self and of associated types, in the order of the requirement signature. */
    for (size_t i = 0; i < p->nreqs; i++) {
        const RtRequirement *r = &p->reqs[i];
        if (r->kind != RT_REQ_CONFORMS || !has_table(r->proto)) continue;
        list[n].kind = r->subject->kind == RT_TY_PARAM ? CONF_E_BASE : CONF_E_ASSOC_CONFORMANCE;
        list[n++].index = i;
    }
    /* Associated types in source order. One that repeats an inherited one uses the entry of that protocol. */
    for (size_t i = 0; i < p->nassocs; i++) {
        const char *name = p->assocs[i].name;
        bool known = inherits_assoc(p->decl, name);
        for (size_t k = 0; k < p->nreqs && !known; k++) {
            const RtRequirement *r = &p->reqs[k];
            if (r->kind != RT_REQ_CONFORMS || r->subject->kind != RT_TY_PARAM) continue;
            for (size_t a = 0; a < r->proto->nassoc; a++) known |= same_text(r->proto->assoc_names[a], name);
            known |= inherits_assoc(r->proto, name);
        }
        if (known) continue;
        list[n].kind = CONF_E_ASSOC_TYPE;
        list[n++].index = i;
    }
    /* A member that repeats a requirement of an inherited protocol uses the entry in the table of that protocol. */
    for (size_t i = 0; i < p->nmembers; i++) {
        if (p->members[i].override_of) continue;
        list[n].kind = CONF_E_MEMBER;
        list[n++].index = i;
    }
    for (size_t i = 0; i < n; i++) {
        /* Members are named only for protocols that evolve; without that their types need not be known. */
        if (list[i].kind == CONF_E_MEMBER && !p->evolves && !p->decl->resilient) continue;
        if (list[i].kind == CONF_E_MEMBER && (list[i].descriptor = p->members[list[i].index].descriptor)) continue;
        if (!(list[i].descriptor = entry_symbol(e, p, &list[i]))) return NULL;
    }
    *count = n;
    return list;
}
