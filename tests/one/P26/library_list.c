/*
 * library_list.c: which library functions without a symbol do programs need, and how often?
 *
 *     library_list <exports> <library>... -- <program>...
 *
 * exports: every symbol that the SDK's libraries export, one per line, without the leading underscore.
 * library: `swift-frontend -emit-silgen` of a module's interface. Linkage `non_abi` there means: no symbol.
 * program: the same of a program's sources. One file is one program.
 *
 * Output, tab separated and sorted by the third column:
 *     fn       direct  needed  size  blocks  symbol     programs that call it, programs whose object must contain it
 *     builtin  programs  name                           Builtin functions in the needed bodies
 *     gone     programs  symbol                         called, in no library given here, and not exported
 *     wrong    symbol                                   said to have no symbol, but is exported
 */
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Str { const char *p; size_t n; } Str;

typedef struct Name {
    Str text;
    uint64_t hash;
    bool exported, defined, non_abi, shared;
    uint32_t size, blocks;
    uint32_t *refs, ref_count, ref_cap;
    uint32_t *builtins, builtin_count, builtin_cap;
    uint32_t direct, needed;             /* programs */
    uint32_t seen, called;               /* last program that reached or called it */
} Name;

typedef struct Table {
    Name *items;
    uint32_t count, cap;
    uint32_t *slots;                     /* index + 1 */
    uint32_t slot_count;
} Table;

static Table names, builtins;

static void *grow(void *p, uint32_t count, uint32_t *cap, size_t size) {
    if (count < *cap) return p;
    *cap = *cap ? *cap * 2 : 8;
    p = realloc(p, *cap * size);
    if (!p) { fputs("out of memory\n", stderr); exit(1); }
    return p;
}

static void rehash(Table *t) {
    free(t->slots);
    t->slot_count = t->slot_count ? t->slot_count * 2 : 1024;
    t->slots = calloc(t->slot_count, sizeof *t->slots);
    if (!t->slots) { fputs("out of memory\n", stderr); exit(1); }
    for (uint32_t i = 0; i < t->count; i++) {
        uint32_t s = (uint32_t)t->items[i].hash & (t->slot_count - 1);
        while (t->slots[s]) s = (s + 1) & (t->slot_count - 1);
        t->slots[s] = i + 1;
    }
}

static uint32_t intern(Table *t, Str text) {
    uint64_t h = 1469598103934665603u;
    for (size_t i = 0; i < text.n; i++) h = (h ^ (uint8_t)text.p[i]) * 1099511628211u;
    h ^= h >> 32;
    if (t->count * 2 >= t->slot_count) rehash(t);
    uint32_t s = (uint32_t)h & (t->slot_count - 1);
    for (; t->slots[s]; s = (s + 1) & (t->slot_count - 1)) {
        const Name *n = &t->items[t->slots[s] - 1];
        if (n->hash == h && n->text.n == text.n && !memcmp(n->text.p, text.p, text.n)) return t->slots[s] - 1;
    }
    t->items = grow(t->items, t->count, &t->cap, sizeof *t->items);
    t->items[t->count] = (Name){.text = text, .hash = h};
    t->slots[s] = ++t->count;
    return t->count - 1;
}

/* Valid until the next name is entered. */
static Name *entry(Table *t, Str text) {
    const uint32_t at = intern(t, text);
    return &t->items[at];
}

static void add(uint32_t **list, uint32_t *count, uint32_t *cap, uint32_t value) {
    *list = grow(*list, *count, cap, sizeof **list);
    (*list)[(*count)++] = value;
}

/* The whole file; it is never freed, since the names point into it. */
static Str slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *p = malloc((size_t)size + 1);
    if (!p || fread(p, 1, (size_t)size, f) != (size_t)size) { perror(path); exit(1); }
    p[size] = 0;
    fclose(f);
    return (Str){p, (size_t)size};
}

static bool next_line(Str *rest, Str *line) {
    if (!rest->n) return false;
    const char *end = memchr(rest->p, '\n', rest->n);
    size_t n = end ? (size_t)(end - rest->p) : rest->n;
    *line = (Str){rest->p, n};
    n += end ? 1 : 0;
    rest->p += n;
    rest->n -= n;
    return true;
}

/* The symbol behind the first `mark` in the line. */
static bool symbol_after(Str line, const char *mark, Str *out) {
    const char *at = line.n ? strnstr(line.p, mark, line.n) : NULL;
    if (!at) return false;
    at += strlen(mark);
    const char *end = at, *stop = line.p + line.n;
    if (at < stop && *at == '"') {
        for (end = ++at; end < stop && *end != '"'; end++) {}
    } else {
        while (end < stop && !isspace((uint8_t)*end) && *end != ',' && *end != ')') end++;
    }
    *out = (Str){at, (size_t)(end - at)};
    return out->n > 0;
}

static bool starts(Str s, const char *word) { return s.n >= strlen(word) && !memcmp(s.p, word, strlen(word)); }

static void read_exports(const char *path) {
    Str rest = slurp(path), line;
    while (next_line(&rest, &line)) {
        if (line.n) entry(&names, line)->exported = true;
    }
}

static void read_library_line(uint32_t in, Str line) {
    Str sym;
    uint32_t to;
    if (starts(line, "bb")) names.items[in].blocks++;
    if (!starts(line, "  ")) return;
    names.items[in].size++;
    if (symbol_after(line, "function_ref @", &sym)) {
        to = intern(&names, sym);                                     /* may move the table */
        Name *n = &names.items[in];
        add(&n->refs, &n->ref_count, &n->ref_cap, to);
    } else if (symbol_after(line, "= builtin ", &sym)) {
        to = intern(&builtins, sym);
        Name *n = &names.items[in];
        add(&n->builtins, &n->builtin_count, &n->builtin_cap, to);
    }
}

static void read_library(const char *path) {
    Str rest = slurp(path), line, sym;
    uint32_t in = UINT32_MAX;
    while (next_line(&rest, &line)) {
        if (starts(line, "sil ")) {
            in = UINT32_MAX;
            /* hidden_external: a copy of what another module defines. */
            if (line.p[line.n - 1] != '{' || starts(line, "sil hidden_external ") ||
                !symbol_after(line, " @", &sym)) continue;
            in = intern(&names, sym);
            Name *n = &names.items[in];
            if (n->defined) { in = UINT32_MAX; continue; }
            n->defined = true;
            n->non_abi = starts(line, "sil non_abi ");
            n->shared = starts(line, "sil shared ") || starts(line, "sil private ");
        } else if (starts(line, "}")) {
            in = UINT32_MAX;
        } else if (in != UINT32_MAX) {
            read_library_line(in, line);
        }
    }
}

static uint32_t *queue, queue_count, queue_cap;

static void reach(uint32_t to, uint32_t program) {
    Name *n = &names.items[to];
    if (n->seen == program || !n->defined || !(n->non_abi || n->shared)) return;
    n->seen = program;
    n->needed++;
    add(&queue, &queue_count, &queue_cap, to);
}

static void read_program(const char *path, uint32_t program) {
    const Str text = slurp(path);
    Str rest = text, line, sym;
    queue_count = 0;
    while (next_line(&rest, &line)) {
        /* A definition of the program itself is no library function, wherever it is referred to. */
        if (starts(line, "sil ") && line.p[line.n - 1] == '{' && !starts(line, "sil hidden_external ") &&
            symbol_after(line, " @", &sym)) {
            entry(&names, sym)->called = program;
        }
    }
    rest = text;
    while (next_line(&rest, &line)) {
        if (!symbol_after(line, "function_ref @", &sym)) continue;
        uint32_t to = intern(&names, sym);
        if (names.items[to].called == program) continue;
        names.items[to].called = program;
        names.items[to].direct++;
        reach(to, program);
    }
    for (uint32_t i = 0; i < queue_count; i++) {
        const uint32_t at = queue[i];
        for (uint32_t k = 0; k < names.items[at].ref_count; k++) reach(names.items[at].refs[k], program);
        for (uint32_t k = 0; k < names.items[at].builtin_count; k++) {
            Name *b = &builtins.items[names.items[at].builtins[k]];
            if (b->seen != program) { b->seen = program; b->needed++; }
        }
    }
}

static int by_need(const void *a, const void *b) {
    const Name *x = a, *y = b;
    if (x->needed != y->needed) return x->needed < y->needed ? 1 : -1;
    if (x->direct != y->direct) return x->direct < y->direct ? 1 : -1;
    size_t n = x->text.n < y->text.n ? x->text.n : y->text.n;
    int c = memcmp(x->text.p, y->text.p, n);
    return c ? c : (x->text.n > y->text.n) - (x->text.n < y->text.n);
}

int main(int argc, char **argv) {
    int i = 2;
    if (argc < 3) { fputs("usage: library_list <exports> <library>... -- <program>...\n", stderr); return 2; }
    read_exports(argv[1]);
    for (; i < argc && strcmp(argv[i], "--"); i++) read_library(argv[i]);
    uint32_t program = 0;
    for (i++; i < argc; i++) read_program(argv[i], ++program);

    uint32_t without = 0, wrong = 0;
    qsort(names.items, names.count, sizeof *names.items, by_need);      /* the table is not looked up any more */
    qsort(builtins.items, builtins.count, sizeof *builtins.items, by_need);
    for (uint32_t k = 0; k < names.count; k++) {
        const Name *n = &names.items[k];
        const int len = (int)n->text.n;
        without += n->defined && n->non_abi;
        if (n->defined && n->non_abi && n->exported) { wrong++; printf("wrong\t%.*s\n", len, n->text.p); }
        if (n->needed && n->non_abi) {
            printf("fn\t%u\t%u\t%u\t%u\t%.*s\n", n->direct, n->needed, n->size, n->blocks, len, n->text.p);
        }
    }
    for (uint32_t k = 0; k < names.count; k++) {
        const Name *n = &names.items[k];
        if (n->direct && !n->defined && !n->exported) printf("gone\t%u\t%.*s\n", n->direct, (int)n->text.n, n->text.p);
    }
    for (uint32_t k = 0; k < builtins.count; k++) {
        const Name *n = &builtins.items[k];
        if (n->needed) printf("builtin\t%u\t%.*s\n", n->needed, (int)n->text.n, n->text.p);
    }
    fprintf(stderr, "%u programs; %u library functions without a symbol, %u of them exported after all\n", program,
            without, wrong);
    return 0;
}
