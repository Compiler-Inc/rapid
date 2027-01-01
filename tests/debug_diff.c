/*
 * debug_diff.c: compares the line tables of two objects made of the same source, function by function.
 *
 *   debug_diff [--show] [--known counts.txt] stock.o ours.o [stock.o ours.o ...]
 *
 * A function is known by its symbol. For each the lines, the places (line:column), the line at the entry and the place
 * where the body begins are compared; line 0 is code that nobody wrote and has no place. Differences are counted in each
 * case, and the counts may not grow: --known names a file with lines "case kind count". What is not in it has to be 0.
 */
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum Kind { FUNCTIONS, ENTRIES, BODIES, LINES_LOST, LINES_MORE, PLACES_LOST, PLACES_MORE, KINDS } Kind;
static const char *const kind_names[KINDS] = {
    "functions-lost", "entries", "bodies", "lines-lost", "lines-more", "places-lost", "places-more"};

typedef struct Row { uint64_t address; uint32_t line, column; bool body, end; } Row;
typedef struct Func { const char *name; uint64_t start, end; } Func;
typedef struct Object {
    const char *path;
    uint8_t *data;
    size_t size;
    Row *rows;
    size_t row_count, row_cap;
    Func *funcs;
    size_t func_count;
} Object;
typedef struct Reader { const uint8_t *at, *end; bool bad; } Reader;

static _Noreturn void stop(const char *path, const char *why) {
    fprintf(stderr, "%s: %s\n", path, why);
    exit(2);
}

static void *grown(void *old, size_t count, size_t size) {
    void *p = realloc(old, count * size + 1);
    if (!p) stop("debug_diff", "out of memory");
    return p;
}

static uint64_t fixed(Reader *r, uint32_t bytes) {
    uint64_t v = 0;
    if ((size_t)(r->end - r->at) < bytes) { r->bad = true; r->at = r->end; return 0; }
    memcpy(&v, r->at, bytes);
    r->at += bytes;
    return v;
}

static uint64_t uleb(Reader *r) {
    uint64_t v = 0;
    for (uint32_t shift = 0; r->at < r->end; shift += 7) {
        const uint8_t b = *r->at++;
        if (shift < 64) v |= (uint64_t)(b & 127u) << shift;
        if (!(b & 128u)) return v;
    }
    r->bad = true;
    return 0;
}

static int64_t sleb(Reader *r) {
    uint64_t v = 0;
    uint32_t shift = 0;
    while (r->at < r->end) {
        const uint8_t b = *r->at++;
        if (shift < 64) v |= (uint64_t)(b & 127u) << shift;
        shift += 7;
        if (b & 128u) continue;
        if (b & 64u && shift < 64) v |= ~UINT64_C(0) << shift;
        return (int64_t)v;
    }
    r->bad = true;
    return 0;
}

/* ---- The line program ---- */

typedef struct Program { uint8_t step, line_range, first_special, lengths[256]; int8_t line_base; } Program;

static void add_row(Object *o, Row row) {
    if (o->row_count == o->row_cap) o->rows = grown(o->rows, o->row_cap = o->row_cap ? o->row_cap * 2 : 256, sizeof(Row));
    o->rows[o->row_count++] = row;
}

static void run(Object *o, Reader *r, const Program *p) {
    const Row fresh = {.line = 1};
    Row now = fresh;
    while (r->at < r->end && !r->bad) {
        const uint8_t op = (uint8_t)fixed(r, 1);
        if (op >= p->first_special) {
            const uint8_t n = op - p->first_special;
            now.address += (uint64_t)(n / p->line_range) * p->step;
            now.line += (uint32_t)(p->line_base + n % p->line_range);
            add_row(o, now);
            now.body = false;
            continue;
        }
        switch (op) {
        case 0: {                                                    /* extended */
            const uint64_t length = uleb(r);
            if (!length || length > (size_t)(r->end - r->at)) { r->bad = true; break; }
            const uint8_t *next = r->at + length, sub = (uint8_t)fixed(r, 1);
            if (sub == 1) { now.end = true; add_row(o, now); now = fresh; }
            else if (sub == 2) now.address = fixed(r, 8);
            r->at = next;
            break;
        }
        case 1: add_row(o, now); now.body = false; break;
        case 2: now.address += uleb(r) * p->step; break;
        case 3: now.line += (uint32_t)sleb(r); break;
        case 5: now.column = (uint32_t)uleb(r); break;
        case 8: now.address += (uint64_t)((255 - p->first_special) / p->line_range) * p->step; break;
        case 9: now.address += fixed(r, 2); break;
        case 10: now.body = true; break;
        default: for (uint8_t i = 0; i < p->lengths[op]; i++) (void)uleb(r);
        }
    }
}

static void read_lines(Object *o, Reader all) {
    while (all.at < all.end) {
        const uint64_t length = fixed(&all, 4);
        if (all.bad || length >= 0xFFFFFFF0u || length > (size_t)(all.end - all.at)) stop(o->path, "a line table has a wrong length");
        Reader r = {all.at, all.at + length, false};
        all.at += length;
        const uint64_t version = fixed(&r, 2);
        if (version < 2 || version > 5) stop(o->path, "a line table of an unknown version");
        if (version == 5) (void)fixed(&r, 2);
        const uint64_t header = fixed(&r, 4);
        if (header > (size_t)(r.end - r.at)) stop(o->path, "a line table has a wrong header");
        const uint8_t *program = r.at + header;
        Program p = {.step = (uint8_t)fixed(&r, 1)};
        if (version >= 4) (void)fixed(&r, 1);
        (void)fixed(&r, 1);
        p.line_base = (int8_t)fixed(&r, 1);
        p.line_range = (uint8_t)fixed(&r, 1);
        p.first_special = (uint8_t)fixed(&r, 1);
        for (uint32_t i = 1; i < p.first_special; i++) p.lengths[i] = (uint8_t)fixed(&r, 1);
        if (r.bad || !p.line_range || !p.first_special) stop(o->path, "a line table has a wrong header");
        r.at = program;
        run(o, &r, &p);
        if (r.bad) stop(o->path, "a line table ends too early");
    }
}

/* ---- Objects ---- */

static int by_start(const void *a, const void *b) {
    const Func *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return strcmp(x->name, y->name);
}
static int by_name(const void *a, const void *b) { return strcmp(((const Func *)a)->name, ((const Func *)b)->name); }
static int by_address(const void *a, const void *b) {
    const Row *x = a, *y = b;
    if (x->address != y->address) return x->address < y->address ? -1 : 1;
    return (int)y->end - (int)x->end;
}

static void read_symbols(Object *o, const struct symtab_command *t, uint32_t text, uint64_t text_end) {
    if ((uint64_t)t->symoff + (uint64_t)t->nsyms * sizeof(struct nlist_64) > o->size || t->stroff > o->size || t->strsize > o->size - t->stroff ||
        (t->strsize && o->data[t->stroff + t->strsize - 1])) stop(o->path, "wrong symbol table");
    o->funcs = grown(NULL, t->nsyms, sizeof(Func));
    for (uint32_t i = 0; i < t->nsyms; i++) {
        struct nlist_64 n;
        memcpy(&n, o->data + t->symoff + i * sizeof(n), sizeof(n));
        if ((n.n_type & N_STAB) || (n.n_type & N_TYPE) != N_SECT || n.n_sect != text || n.n_un.n_strx >= t->strsize) continue;
        const char *name = (const char *)o->data + t->stroff + n.n_un.n_strx;
        if (!strncmp(name, "ltmp", 4) || (n.n_desc & N_ALT_ENTRY)) continue;
        o->funcs[o->func_count++] = (Func){name, n.n_value, text_end};
    }
    qsort(o->funcs, o->func_count, sizeof(Func), by_start);
    for (size_t i = o->func_count; i-- > 1;)
        o->funcs[i - 1].end = o->funcs[i].start == o->funcs[i - 1].start ? o->funcs[i].end : o->funcs[i].start;
    qsort(o->funcs, o->func_count, sizeof(Func), by_name);
}

static Object read_object(const char *path) {
    Object o = {.path = path};
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END) || ftell(f) < (long)sizeof(struct mach_header_64)) stop(path, "cannot be read");
    o.size = (size_t)ftell(f);
    rewind(f);
    o.data = grown(NULL, o.size, 1);
    if (fread(o.data, 1, o.size, f) != o.size) stop(path, "cannot be read");
    fclose(f);
    struct mach_header_64 h;
    memcpy(&h, o.data, sizeof(h));
    if (h.magic != MH_MAGIC_64 || h.filetype != MH_OBJECT || h.sizeofcmds > o.size - sizeof(h)) stop(path, "is no object file");
    struct symtab_command table = {0};
    uint32_t section = 0, text = 0;
    uint64_t text_end = 0, at = sizeof(h);
    for (uint32_t i = 0; i < h.ncmds; i++) {
        struct load_command c;
        if (at + sizeof(c) > o.size) stop(path, "wrong load commands");
        memcpy(&c, o.data + at, sizeof(c));
        if (c.cmdsize < sizeof(c) || c.cmdsize > o.size - at) stop(path, "wrong load commands");
        if (c.cmd == LC_SYMTAB && c.cmdsize >= sizeof(table)) memcpy(&table, o.data + at, sizeof(table));
        if (c.cmd == LC_SEGMENT_64 && c.cmdsize >= sizeof(struct segment_command_64)) {
            struct segment_command_64 g;
            memcpy(&g, o.data + at, sizeof(g));
            if (g.nsects > (c.cmdsize - sizeof(g)) / sizeof(struct section_64)) stop(path, "wrong sections");
            for (uint32_t k = 0; k < g.nsects; k++) {
                struct section_64 s;
                memcpy(&s, o.data + at + sizeof(g) + k * sizeof(s), sizeof(s));
                section++;
                if (!strncmp(s.sectname, "__text", 16)) text = section, text_end = s.addr + s.size;
                if (strncmp(s.sectname, "__debug_line", 16)) continue;
                if (s.offset > o.size || s.size > o.size - s.offset) stop(path, "wrong sections");
                read_lines(&o, (Reader){o.data + s.offset, o.data + s.offset + s.size, false});
            }
        }
        at += c.cmdsize;
    }
    if (!o.row_count) stop(path, "has no line table");
    if (o.row_count > 1) qsort(o.rows, o.row_count, sizeof(Row), by_address);
    read_symbols(&o, &table, text, text_end);
    return o;
}

/* ---- Comparing ---- */

typedef struct Places { uint64_t *items; size_t count; uint32_t entry; uint64_t body; } Places;

static int by_value(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static size_t sorted(uint64_t *v, size_t n) {
    size_t kept = 0;
    if (n > 1) qsort(v, n, sizeof(*v), by_value);
    for (size_t i = 0; i < n; i++) if (!kept || v[kept - 1] != v[i]) v[kept++] = v[i];
    return kept;
}

static Places places_of(const Object *o, const Func *f) {
    size_t low = 0, high = o->row_count;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        if (o->rows[mid].address < f->start) low = mid + 1; else high = mid;
    }
    Places p = {.items = NULL};
    size_t n = low;
    while (n < o->row_count && o->rows[n].address < f->end) n++;
    p.items = grown(NULL, n - low, sizeof(uint64_t));
    bool entered = false;
    for (size_t i = low; i < n; i++) {
        const Row *r = &o->rows[i];
        if (r->end) continue;
        if (!entered) p.entry = r->line;
        entered = true;
        const uint64_t place = (uint64_t)r->line << 32 | r->column;
        if (r->body && !p.body) p.body = place;
        if (r->line && r->column) p.items[p.count++] = place;
    }
    p.count = sorted(p.items, p.count);
    return p;
}

static bool show;

static void tell(const char *name, const char *what, uint64_t place) {
    if (show) printf("  %s: %s %u:%u\n", name, what, (uint32_t)(place >> 32), (uint32_t)place);
}

/* How many of `a` are not in `b`; both sorted. */
static uint32_t only(const char *name, const char *what, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
    uint32_t count = 0;
    for (size_t i = 0, k = 0; i < an; i++) {
        while (k < bn && b[k] < a[i]) k++;
        if (k < bn && b[k] == a[i]) continue;
        count++;
        tell(name, what, a[i]);
    }
    return count;
}

static void compare_lines(const char *name, Places *a, Places *b, uint32_t *counts) {
    for (int k = 0; k < 2; k++) {
        Places *p = k ? b : a;
        for (size_t i = 0; i < p->count; i++) p->items[i] &= ~UINT64_C(0xFFFFFFFF);
        p->count = sorted(p->items, p->count);
    }
    counts[LINES_LOST] += only(name, "line lost", a->items, a->count, b->items, b->count);
    counts[LINES_MORE] += only(name, "line more", b->items, b->count, a->items, a->count);
}

static void compare(const Object *a, const Object *b, uint32_t *counts) {
    for (size_t i = 0; i < a->func_count; i++) {
        const Func *f = &a->funcs[i], *g = b->func_count ? bsearch(f, b->funcs, b->func_count, sizeof(Func), by_name) : NULL;
        if (!g) {
            counts[FUNCTIONS]++;
            if (show) printf("  %s: function lost\n", f->name);
            continue;
        }
        Places p = places_of(a, f), q = places_of(b, g);
        if (p.entry != q.entry) {
            counts[ENTRIES]++;
            if (show) printf("  %s: entry %u, not %u\n", f->name, q.entry, p.entry);
        }
        if (p.body != q.body) {
            counts[BODIES]++;
            tell(f->name, "body begins at", q.body);
            tell(f->name, "        and not", p.body);
        }
        counts[PLACES_LOST] += only(f->name, "place lost", p.items, p.count, q.items, q.count);
        counts[PLACES_MORE] += only(f->name, "place more", q.items, q.count, p.items, p.count);
        compare_lines(f->name, &p, &q, counts);
        free(p.items);
        free(q.items);
    }
}

static uint32_t known_count(const char *path, const char *name, const char *kind) {
    FILE *f = path ? fopen(path, "r") : NULL;
    if (path && !f) stop(path, "cannot be read");
    char line[512], of[256], is[64];
    unsigned count, found = 0;
    while (f && fgets(line, sizeof(line), f))
        if (sscanf(line, "%255s %63s %u", of, is, &count) == 3 && !strcmp(of, name) && !strcmp(is, kind)) found = count;
    if (f) fclose(f);
    return found;
}

static void case_name(const char *path, char *out, size_t size) {
    const char *slash = strrchr(path, '/');
    snprintf(out, size, "%s", slash ? slash + 1 : path);
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

int main(int argc, char **argv) {
    const char *known = NULL;
    int at = 1;
    for (; at < argc && argv[at][0] == '-'; at++) {
        if (!strcmp(argv[at], "--show")) show = true;
        else if (!strcmp(argv[at], "--known") && at + 1 < argc) known = argv[++at];
        else break;
    }
    if (at >= argc || (argc - at) % 2) {
        fprintf(stderr, "usage: debug_diff [--show] [--known counts.txt] stock.o ours.o ...\n");
        return 2;
    }
    uint32_t more = 0;
    for (; at < argc; at += 2) {
        Object a = read_object(argv[at]), b = read_object(argv[at + 1]);
        uint32_t counts[KINDS] = {0};
        char name[256];
        case_name(argv[at], name, sizeof(name));
        compare(&a, &b, counts);
        printf("%s: %zu functions", name, a.func_count);
        for (int k = 0; k < KINDS; k++) {
            const uint32_t limit = known_count(known, name, kind_names[k]);
            printf(" %s=%u", kind_names[k], counts[k]);
            if (counts[k] > limit) more++, printf("(MORE THAN %u)", limit);
            else if (counts[k] < limit) printf("(was %u)", limit);
        }
        printf("\n");
        free(a.data), free(a.rows), free(a.funcs);
        free(b.data), free(b.rows), free(b.funcs);
    }
    return more ? 1 : 0;
}
