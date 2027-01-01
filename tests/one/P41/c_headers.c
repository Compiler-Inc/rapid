#include "c_headers.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Tok {
    const char *p;
    uint32_t len;
    char kind;                   /* i: identifier, n: number, s: string, p: punctuation, 0: end */
    int depth;                   /* of ( [ and { around it */
} Tok;

typedef struct Name {
    StrView name;
    uint32_t decl;
    uint8_t space, rank;         /* rank 2: definition, 1: declaration */
    uint32_t next;               /* 1 + index of the next one in the bucket */
} Name;

struct ChHeaders {
    ChDecl *decls; uint32_t count, cap;
    Name *names; uint32_t name_count, name_cap;
    uint32_t *buckets; uint32_t bucket_count;
    Tok *toks; uint32_t tok_count, tok_cap;
    StrView file;
    uint32_t *packs; uint32_t pack_count, pack_cap;      /* pushed ones */
    uint32_t pack;
    bool apart;
};

static void *grow(void *items, uint32_t count, uint32_t *cap, size_t size) {
    if (count < *cap) return items;
    *cap = *cap ? *cap * 2 : 64;
    void *p = realloc(items, *cap * size);
    if (!p) { fprintf(stderr, "out of memory\n"); exit(2); }
    return p;
}

static void note_pack(ChHeaders *h, const char *at, const char *end) {      /* behind `pack` */
    uint32_t number = 0;
    bool push = false, pop = false;
    for (; at < end; at++) {
        if (isdigit((unsigned char)*at)) number = number * 10 + (uint32_t)(*at - '0');
        if (end - at >= 4 && memcmp(at, "push", 4) == 0) push = true;
        if (end - at >= 3 && memcmp(at, "pop", 3) == 0) pop = true;
    }
    if (push) {
        h->packs = grow(h->packs, h->pack_count, &h->pack_cap, sizeof *h->packs);
        h->packs[h->pack_count++] = h->pack;
        if (number) h->pack = number;
    } else if (pop) {
        h->pack = h->pack_count ? h->packs[--h->pack_count] : 0;
    } else {
        h->pack = number;
    }
}

static void note_line(ChHeaders *h, const char *line, const char *end) {
    static const char pragma[] = "#pragma pack";
    size_t length = sizeof pragma - 1;
    if ((size_t)(end - line) > length && memcmp(line, pragma, length) == 0) { note_pack(h, line + length, end); return; }
    static const char contract[] = "#pragma STDC FP_CONTRACT ";
    length = sizeof contract - 1;
    if ((size_t)(end - line) > length + 1 && memcmp(line, contract, length) == 0) h->apart = line[length + 1] == 'F';
    if (end - line > 7 && memcmp(line, "#pragma", 7) == 0) return;
    const char *a = memchr(line, '"', (size_t)(end - line));
    if (!a) return;
    const char *b = memchr(a + 1, '"', (size_t)(end - a - 1));
    if (b) h->file = sv_make(a + 1, (uint32_t)(b - a - 1));
}

/* `h`: takes note of files and packing; may be NULL. */
static const char *skip_space(ChHeaders *h, const char *p, const char *end) {
    bool line_start = true;
    for (; p < end; p++) {
        if (*p == '\n') {
            line_start = true;
        } else if (*p == '#' && line_start) {
            const char *line = p;
            while (p + 1 < end && p[1] != '\n') p++;
            if (h) note_line(h, line, p + 1);
        } else if (!isspace((unsigned char)*p)) {
            break;
        }
    }
    return p;
}

static const char *lex(const char *p, const char *end, Tok *t) {
    p = skip_space(NULL, p, end);
    t->p = p;
    t->kind = 0;
    if (p >= end) { t->len = 0; return p; }
    const char *s = p;
    if (isalpha((unsigned char)*p) || *p == '_' || *p == '$') {
        while (p < end && (isalnum((unsigned char)*p) || *p == '_' || *p == '$')) p++;
        t->kind = 'i';
    } else if (isdigit((unsigned char)*p) || (*p == '.' && p + 1 < end && isdigit((unsigned char)p[1]))) {
        while (p < end && (isalnum((unsigned char)*p) || *p == '.' ||
                           ((*p == '+' || *p == '-') && strchr("eEpP", p[-1])))) p++;
        t->kind = 'n';
    } else if (*p == '"' || *p == '\'') {
        char q = *p++;
        while (p < end && *p != q) p += *p == '\\' && p + 1 < end ? 2 : 1;
        if (p < end) p++;
        t->kind = 's';
    } else {
        p++;
        t->kind = 'p';
    }
    t->len = (uint32_t)(p - s);
    return p;
}

static bool is(const Tok *t, const char *s) {
    return t->kind && t->len == strlen(s) && memcmp(t->p, s, t->len) == 0;
}

static void add_name(ChHeaders *h, const Tok *t, bool tag, int rank) {
    h->names = grow(h->names, h->name_count, &h->name_cap, sizeof(Name));
    Name *n = &h->names[h->name_count++];
    n->name = sv_make(t->p, t->len);
    n->decl = h->count;
    n->space = tag;
    n->rank = (uint8_t)rank;
    n->next = 0;
}

/* Behind the attributes that stand at `i`. */
static uint32_t skip_attributes(const Tok *t, uint32_t n, uint32_t i) {
    while (i < n && is(&t[i], "__attribute__")) {
        int depth = t[i++].depth;
        while (i < n && t[i].depth > depth) i++;
        while (i < n && !(t[i].depth == depth && is(&t[i], ")"))) i++;
        i++;
    }
    return i;
}

/* The names that the declaration in h->toks makes known. */
static void index_names(ChHeaders *h, bool is_body) {
    const Tok *t = h->toks;
    uint32_t n = h->tok_count;
    int enum_depth = -1;
    for (uint32_t i = 0; i < n; i++) {
        bool tag_word = is(&t[i], "struct") || is(&t[i], "union") || is(&t[i], "enum");
        if (tag_word) {
            uint32_t j = skip_attributes(t, n, i + 1);
            if (j < n && t[j].kind == 'i') {
                uint32_t k = j + 1;
                if (k < n && is(&t[k], ":")) while (k < n && !is(&t[k], "{") && !is(&t[k], ";")) k++;
                add_name(h, &t[j], true, k < n && is(&t[k], "{") ? 2 : 1);
            }
            if (is(&t[i], "enum")) {
                uint32_t k = i + 1;
                while (k < n && !is(&t[k], "{") && !is(&t[k], ";") && !is(&t[k], ")") && !is(&t[k], ",")) k++;
                if (k < n && is(&t[k], "{")) enum_depth = t[k].depth + 1;
            }
            continue;
        }
        if (t[i].kind != 'i') {
            if (is(&t[i], "}") && t[i].depth < enum_depth) enum_depth = -1;
            continue;
        }
        uint32_t behind = skip_attributes(t, n, i + 1);
        const Tok *next = behind < n ? &t[behind] : NULL;
        if (enum_depth >= 0 && t[i].depth == enum_depth && i > 0 && (is(&t[i - 1], "{") || is(&t[i - 1], ",")))
            add_name(h, &t[i], false, 2);
        if (!next || is(&t[i], "__attribute__") || is(&t[i], "__asm") || is(&t[i], "__typeof__")) continue;
        bool ends = is(next, "(") || is(next, "[") || is(next, ",") || is(next, ";") || is(next, "=") ||
                    is(next, "__asm");
        if (t[i].depth == 0 && ends) add_name(h, &t[i], false, is_body ? 2 : 1);
        if (t[i].depth == 1 && is(next, ")") && i > 0) {         /* typedef int (*name)(...) */
            uint32_t j = i - 1;
            while (j > 0 && t[j].kind == 'i') j--;
            if ((is(&t[j], "*") || is(&t[j], "^")) && j > 0 && is(&t[j - 1], "(")) add_name(h, &t[i], false, 1);
        }
        if (is_body && t[i].depth == 0 && is(next, "(")) h->decls[h->count].name = sv_make(t[i].p, t[i].len);
    }
}

/* `float dot(..) __attribute__((overloadable))` becomes `float dot$7(..) __attribute__((            ))`. */
static void name_overload(ChHeaders *h, ChDecl *d, uint32_t first_name, const Tok *word) {
    uint32_t i = first_name;
    while (i < h->name_count && (h->names[i].space || h->names[i].name.ptr < d->text.ptr)) i++;
    if (i == h->name_count) return;
    const StrView base = h->names[i].name;
    const size_t before = (size_t)(base.ptr + base.len - d->text.ptr), at = (size_t)(word->p - d->text.ptr);
    char *own = malloc(d->text.len + 16);
    if (!own) { fprintf(stderr, "out of memory\n"); exit(2); }
    const int more = snprintf(own + before, 16, "$%u", h->count);
    memcpy(own, d->text.ptr, before);
    memcpy(own + before + more, d->text.ptr + before, d->text.len - before);
    memset(own + at + (at >= before ? (size_t)more : 0), ' ', word->len);
    d->own = own;
    d->text = sv_make(own, d->text.len + (uint32_t)more);
    h->names[i].name = sv_make(own + before - base.len, base.len + (uint32_t)more);
    h->names[i].rank = d->is_body ? 2 : 1;
    if (d->is_body) d->name = h->names[i].name;
    const Tok name = {.p = base.ptr, .len = base.len};
    add_name(h, &name, false, h->names[i].rank);
    h->names[h->name_count - 1].space = 2;
}

static void end_decl(ChHeaders *h, const char *start, const char *end, bool is_body) {
    h->decls = grow(h->decls, h->count, &h->cap, sizeof(ChDecl));
    ChDecl *d = &h->decls[h->count];
    d->text = sv_make(start, (uint32_t)(end - start));
    d->is_body = is_body;
    d->name = sv_empty();
    d->file = h->file;
    d->pack = h->pack;
    d->apart = h->apart;
    d->own = NULL;
    const uint32_t first_name = h->name_count;
    index_names(h, is_body);
    for (uint32_t i = 0; i < h->tok_count; i++)
        if (is(&h->toks[i], "overloadable") || is(&h->toks[i], "__overloadable__")) { name_overload(h, d, first_name, &h->toks[i]); break; }
    h->count++;
    h->tok_count = 0;
}

static const char *skip_objc(const char *p, const char *end) {
    Tok t;
    for (p = lex(p, end, &t); t.kind; p = lex(p, end, &t))
        if (is(&t, "@")) { p = lex(p, end, &t); if (is(&t, "end")) return p; }
    return p;
}

/* Reads one declaration at top level; returns the place behind it. */
static const char *read_decl(ChHeaders *h, const char *p, const char *end) {
    int depth = 0;
    bool tag = false, after_colon = false, body = false, value = false;
    int tag_names = 0;
    const char *start = NULL;
    for (;;) {
        Tok t;
        const char *next = lex(p, end, &t);
        if (!t.kind) return next;
        if (!start) start = t.p;
        if (depth == 0 && is(&t, "@")) {
            Tok w;
            const char *q = lex(next, end, &w);
            bool protocol = is(&w, "protocol");
            if (protocol || is(&w, "interface")) {
                h->tok_count = 0;
                Tok x = w;
                if (!protocol) {                       /* the name, as ` X` */
                    q = lex(q, end, &x);
                    h->toks = grow(h->toks, 0, &h->tok_cap, sizeof(Tok));
                    add_name(h, &x, false, 1);
                    end_decl(h, t.p, q, false);
                    return skip_objc(q, end);
                }
                while (x.kind == 'i') q = lex(q, end, &x);
                if (!is(&x, ";") && !is(&x, ",")) return skip_objc(q, end);
                while (x.kind && !is(&x, ";")) q = lex(q, end, &x);
                return q;
            }
        }
        bool open = is(&t, "(") || is(&t, "[") || is(&t, "{"), close = is(&t, ")") || is(&t, "]") || is(&t, "}");
        if (depth == 0) {
            if (is(&t, "struct") || is(&t, "union") || is(&t, "enum")) { tag = true; tag_names = 0; after_colon = false; }
            else if (is(&t, "=")) value = true;
            else if (is(&t, "{")) body = !tag && !value;
            else if (is(&t, ":")) after_colon = true;
            else if (is(&t, "*")) tag = false;
            else if (t.kind == 'i' && !after_colon && !is(&t, "__attribute__") && ++tag_names > 1) tag = false;
        }
        if (close) depth--;
        t.depth = depth;
        if (open) depth++;
        h->toks = grow(h->toks, h->tok_count, &h->tok_cap, sizeof(Tok));
        h->toks[h->tok_count++] = t;
        if (depth == 0 && is(&t, "}")) {
            if (body) { end_decl(h, start, next, true); return next; }
            tag = false;
        }
        if (depth == 0 && is(&t, ";")) { end_decl(h, start, next, false); return next; }
        p = next;
    }
}

ChHeaders *ch_open(const char *text, size_t length) {
    ChHeaders *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    const char *p = text, *end = text + length;
    while (p < end) {
        p = skip_space(h, p, end);
        p = read_decl(h, p, end);
    }
    h->bucket_count = 1;
    while (h->bucket_count < h->name_count) h->bucket_count *= 2;
    h->buckets = calloc(h->bucket_count, sizeof *h->buckets);
    if (!h->buckets) { ch_close(h); return NULL; }
    for (uint32_t i = h->name_count; i-- > 0;) {
        uint32_t *b = &h->buckets[(sv_hash(h->names[i].name) + h->names[i].space) & (h->bucket_count - 1)];
        h->names[i].next = *b;
        *b = i + 1;
    }
    return h;
}

void ch_close(ChHeaders *h) {
    if (!h) return;
    for (uint32_t i = 0; i < h->count; i++) free(h->decls[i].own);
    free(h->decls); free(h->names); free(h->buckets); free(h->toks); free(h->packs); free(h);
}

const ChDecl *ch_find(const ChHeaders *h, StrView name, bool tag) {
    const Name *best = NULL;
    for (uint32_t i = h->buckets[(sv_hash(name) + tag) & (h->bucket_count - 1)]; i; i = h->names[i - 1].next) {
        const Name *n = &h->names[i - 1];
        if (n->space == tag && sv_eq(n->name, name) && (!best || n->rank > best->rank)) best = n;
    }
    return best ? &h->decls[best->decl] : NULL;
}

uint32_t ch_overloads(const ChHeaders *h, StrView name, StrView *out, uint32_t cap) {
    uint32_t count = 0;
    for (uint8_t rank = 2; rank && !count; rank--) {
        for (uint32_t i = h->buckets[(sv_hash(name) + 2) & (h->bucket_count - 1)]; i; i = h->names[i - 1].next) {
            const Name *n = &h->names[i - 1];
            if (n->space != 2 || n->rank != rank || !sv_eq(n->name, name)) continue;
            const StrView text = h->decls[n->decl].text;           /* the name itself stands in front of `$n` */
            const char *at = text.ptr;
            while (!(at[name.len] == '$' && !memcmp(at, name.ptr, name.len) && (at == text.ptr || !isalnum((unsigned char)at[-1])))) at++;
            uint32_t len = name.len + 1;
            while (isdigit((unsigned char)at[len])) len++;
            if (count < cap) out[count] = sv_make(at, len);
            count++;
        }
    }
    return count;
}

uint32_t ch_count(const ChHeaders *h) { return h->count; }
const ChDecl *ch_at(const ChHeaders *h, uint32_t i) { return &h->decls[i]; }
uint32_t ch_name_count(const ChHeaders *h) { return h->name_count; }
StrView ch_name_at(const ChHeaders *h, uint32_t i, bool *tag) {
    *tag = h->names[i].space == 1;
    return h->names[i].name;
}
