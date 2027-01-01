/*
 * debug_vars.c: the variables that the debug information of an object knows, and how those of two compilers differ.
 *
 *   debug_vars dump FILE.o ..            one line for each: function, p or v, name, type, whether it has a place
 *   debug_vars compare STOCK.txt OURS.txt [--all]
 *
 * Between the two the texts go through swift-demangle -simplified: stock writes `[Int]` with sugar that we do not have,
 * and a demangled name is the same for both. Only functions that both files have are compared. A variable that stock has
 * and we have not is MISSING, the other way round EXTRA; with another type it is TYPE, without a place NOPLACE.
 */
#include "dwarf_read.h"

enum { COLUMNS = 5 };

static int dump(const char *path) {
    DwFile f;
    if (!dw_open(&f, path)) { fprintf(stderr, "%s: %s\n", path, *f.why ? f.why : "not readable"); return 1; }
    for (uint32_t i = 0; i < f.count; i++) {
        const DwEntry *e = &f.entries[i];
        if (e->tag != 0x34 && e->tag != 0x05) continue;
        const DwEntry *p = e;
        while (p->parent >= 0 && p->tag != 0x2e && p->tag != 0x1d) p = &f.entries[p->parent];
        const bool is_global = p->parent < 0;
        if (p->tag == 0x1d || (!is_global && !p->range_count)) continue;
        const char *function = is_global ? "global" : dw_linkage(&f, p), *name = dw_name(&f, e), *type = dw_type_name(&f, e->type);
        printf("%s\t%s\t%s\t%s\t%s\n", function ? function : "?", e->tag == 0x05 ? "p" : "v", name ? name : "?",
               type ? type : "?", e->location.at ? "place" : e->constant ? "constant" : "none");
    }
    dw_close(&f);
    return 0;
}

typedef struct Row { const char *c[COLUMNS]; bool used; } Row;
typedef struct Table { Row *rows; size_t count; } Table;

static int by_text(const void *a, const void *b) {
    const Row *x = a, *y = b;
    for (int i = 0; i < COLUMNS; i++) {
        const int d = strcmp(x->c[i], y->c[i]);
        if (d) return d;
    }
    return 0;
}

static Table read_table(const char *path) {
    Table t = {0};
    FILE *in = fopen(path, "r");
    if (!in) { perror(path); exit(2); }
    char *line = NULL;
    size_t cap = 0, room = 0;
    while (getline(&line, &cap, in) > 0) {
        line[strcspn(line, "\n")] = 0;
        char *at = strdup(line);
        Row r = {{0}, false};
        int n = 0;
        while (n < COLUMNS && at) r.c[n++] = strsep(&at, "\t");
        if (n < COLUMNS) continue;
        if (t.count == room) t.rows = realloc(t.rows, (room = room ? 2 * room : 256) * sizeof *t.rows);
        t.rows[t.count++] = r;
    }
    free(line);
    fclose(in);
    qsort(t.rows, t.count, sizeof *t.rows, by_text);
    return t;
}

static size_t function_end(const Table *t, size_t at) {
    size_t end = at;
    while (end < t->count && !strcmp(t->rows[end].c[0], t->rows[at].c[0])) end++;
    return end;
}

enum { EQUAL, TYPE, NOPLACE, MISSING, EXTRA, KINDS };
static const char *const kind_names[KINDS] = {"equal", "TYPE", "NOPLACE", "MISSING", "EXTRA"};

static void say(size_t *counts, int kind, const Row *stock, const Row *ours, bool all) {
    counts[kind]++;
    if (kind == EQUAL && !all) return;
    const Row *r = stock ? stock : ours;
    printf("%s\t%s\t%s %s\t%s\t%s\n", kind_names[kind], r->c[0], r->c[1], r->c[2], stock ? stock->c[3] : "-", ours ? ours->c[3] : "-");
}

/* First those that are equal in all, then those of one name. */
static void compare(Table *a, size_t from, size_t to, Table *b, size_t first, size_t last, size_t *counts, bool all) {
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = from; i < to; i++) {
            Row *s = &a->rows[i];
            for (size_t k = first; !s->used && k < last; k++) {
                Row *o = &b->rows[k];
                if (o->used || strcmp(s->c[1], o->c[1]) || strcmp(s->c[2], o->c[2]) || (!pass && strcmp(s->c[3], o->c[3]))) continue;
                s->used = o->used = true;
                say(counts, !strcmp(o->c[4], "none") && strcmp(s->c[4], "none") ? NOPLACE : pass ? TYPE : EQUAL, s, o, all);
            }
        }
    }
    for (size_t i = from; i < to; i++) if (!a->rows[i].used) say(counts, MISSING, &a->rows[i], NULL, all);
    for (size_t k = first; k < last; k++) if (!b->rows[k].used) say(counts, EXTRA, NULL, &b->rows[k], all);
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "dump")) {
        int bad = 0;
        for (int i = 2; i < argc; i++) bad |= dump(argv[i]);
        return bad;
    }
    if (argc < 4 || strcmp(argv[1], "compare")) { fprintf(stderr, "debug_vars dump FILE.o .. | compare STOCK.txt OURS.txt [--all]\n"); return 2; }
    const bool all = argc > 4 && !strcmp(argv[4], "--all");
    Table a = read_table(argv[2]), b = read_table(argv[3]);
    size_t counts[KINDS] = {0}, both = 0, only_stock = 0, only_ours = 0, i = 0, k = 0;
    while (i < a.count || k < b.count) {
        const int d = i >= a.count ? 1 : k >= b.count ? -1 : strcmp(a.rows[i].c[0], b.rows[k].c[0]);
        const size_t end = i < a.count ? function_end(&a, i) : i, last = k < b.count ? function_end(&b, k) : k;
        if (d < 0) { only_stock++; i = end; continue; }
        if (d > 0) { only_ours++; k = last; continue; }
        both++;
        compare(&a, i, end, &b, k, last, counts, all);
        i = end;
        k = last;
    }
    printf("VARIABLES functions=%zu", both);
    for (int n = 0; n < KINDS; n++) printf(" %s=%zu", kind_names[n], counts[n]);
    printf(" functions-with-variables-only-in-stock=%zu only-in-ours=%zu\n", only_stock, only_ours);
    return counts[MISSING] || counts[TYPE] || counts[NOPLACE];
}
