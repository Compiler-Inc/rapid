/*
 * read_back.c: gives converted files to the reader and the verifier of the .ir text.
 *
 *     read_back [--prelude FILE] [--verify] [--show N] FILE.ir ...
 *
 * The declarations of a file are entered once, then every function is read by itself, with the heads of the functions
 * and globals that it names, so that one that cannot be read does not hide the others. The reasons are counted, each
 * with its first example. The library is only what the prelude has: a reason such as "no type has this name" says
 * nothing about the converter, "`)` is missing here" does.
 */
#include "dcl.h"
#include "ir.h"
#include "one.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Item { StrView symbol, head, all; bool has_body; } Item;
typedef struct Reason { const char *text, *example; uint32_t count; } Reason;
typedef struct Run {
    Arena arena;
    const char *prelude;
    size_t prelude_size;
    bool verify;
    uint32_t files, files_read, funcs, read, verified, show;
    ONE_VEC(Reason) reasons;
} Run;

static char *read_whole(Arena *a, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *text = arena_alloc(a, (size_t)n + 1, 1);
    if (fread(text, 1, (size_t)n, f) != (size_t)n) { perror(path); exit(2); }
    text[n] = 0;
    fclose(f);
    *size = (size_t)n;
    return text;
}

static void count(Run *run, const char *why, const char *example) {
    for (uint32_t i = 0; i < run->reasons.count; i++)
        if (!strcmp(run->reasons.items[i].text, why)) { run->reasons.items[i].count++; return; }
    *ONE_PUSH(&run->arena, &run->reasons) = (Reason){arena_copy_cstr(&run->arena, why), arena_copy_cstr(&run->arena, example), 1};
}

/* "12:7: reason": the reason, and as example the line it is about. */
static void count_place(Run *run, const char *kind, const char *text, const char *why, const char *path) {
    unsigned line = 1, col = 1;
    int used = 0;
    if (sscanf(why, "%u:%u: %n", &line, &col, &used) != 2) used = 0;
    const char *p = text;
    for (; line > 1 && p; line--) p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL;
    size_t len = p ? strcspn(p, "\n") : 0;
    const char *from = p && col > 60 ? p + col - 60 : p;
    if (from) len -= (size_t)(from - p);
    count(run, one_printf(&run->arena, "%s: %s", kind, why + used),
          one_printf(&run->arena, "%s col %u: %.*s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path, col, (int)(len > 170 ? 170 : len), from ? from : ""));
}

static uint32_t hash(StrView s) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < s.len; i++) h = (h ^ (unsigned char)s.ptr[i]) * 16777619u;
    return h;
}
typedef struct Table { Item **slots; uint32_t cap; } Table;
static Item **slot(const Table *t, StrView key) {
    uint32_t at = hash(key) & (t->cap - 1);
    while (t->slots[at] && !sv_eq(t->slots[at]->symbol, key)) at = (at + 1) & (t->cap - 1);
    return &t->slots[at];
}

static StrView symbol_at(const char *p) {
    const char *q = p + 1;
    if (*q == '"') { for (q++; *q && *q != '"'; q++) if (*q == '\\') q++; q++; }
    else while (isalnum((unsigned char)*q) || *q == '_' || *q == '$' || *q == '.' || (unsigned char)*q >= 0x80) q++;
    return sv_make(p, (uint32_t)(q - p));
}

typedef struct Picked { Table *all; OneText heads; ONE_VEC(Item *) done; } Picked;

static void pick(Arena *a, Picked *k, const char *from, const char *end, const Item *self) {
    for (const char *p = from; p < end; p++) {
        if (*p == '"') { for (p++; p < end && *p != '"'; p++) if (*p == '\\') p++; continue; }
        if (*p != '@') continue;
        StrView s = symbol_at(p);
        Item *i = *slot(k->all, s);
        p += s.len - 1;
        if (!i || i == self) continue;
        bool known = false;
        for (uint32_t n = 0; n < k->done.count && !known; n++) known = k->done.items[n] == i;
        if (known) continue;
        *ONE_PUSH(a, &k->done) = i;
        one_text(&k->heads, "%.*s\n", (int)i->head.len, i->head.ptr);
        if (i->head.len > 10 && !memcmp(i->head.ptr, "sil_global", 10)) pick(a, k, i->head.ptr + 10, strstr(i->head.ptr, " : "), self);
    }
}

static void read_functions(Run *run, OneCx *cx, const char *path, const char *text, const char *items) {
    Arena *a = &run->arena;
    ONE_VEC(Item) all = {0};
    OneText keypaths = {a, NULL, 0, 0};
    for (const char *p = items; *p;) {
        const char *nl = strchr(p, '\n');
        if (!nl) nl = p + strlen(p);
        size_t len = (size_t)(nl - p);
        const char *next = *nl ? nl + 1 : nl;
        bool body = len && p[len - 1] == '{';
        if (body) { const char *close = strstr(nl, "\n}"); next = close ? close + 2 : nl + strlen(nl); }
        if (!strncmp(p, "sil_keypath", 11)) one_text(&keypaths, "%.*s\n", (int)(next - p), p);
        else if (!strncmp(p, "sil ", 4) || !strncmp(p, "sil_global", 10)) {
            const char *at = strstr(p, "@"), *colon = strstr(p, " : ");
            if (!strncmp(p, "sil_global", 10)) for (const char *q; (q = strchr(at + 1, '@')) && q < colon; ) at = q;
            StrView head = sv_make(p, (uint32_t)(body ? len - 2 : len));
            const char *ossa = strstr(p, "[ossa] ");
            if (body && ossa && ossa < at) {
                const char *word = !strncmp(p + 4, "[", 1) ? "sil " : one_printf(a, "%.*s ", (int)strcspn(p + 4, " ") + 4, p);
                head = sv_from_cstr(one_printf(a, "%s%.*s", word, (int)(p + len - 2 - at), at));
            }
            *ONE_PUSH(a, &all) = (Item){symbol_at(at), head, sv_make(p, (uint32_t)(next - p)), body};
        }
        p = next;
    }
    Table table = {NULL, 64};
    while (table.cap < all.count * 2) table.cap *= 2;
    table.slots = ONE_NEW_N(a, Item *, table.cap);
    for (uint32_t i = 0; i < all.count; i++) *slot(&table, all.items[i].symbol) = &all.items[i];
    const char *stage = strstr(text, "sil_stage canonical") == text ? "sil_stage canonical\n" : "sil_stage raw\n";
    for (uint32_t i = 0; i < all.count; i++) {
        const Item *f = &all.items[i];
        if (!f->has_body) continue;
        run->funcs++;
        Picked k = {.all = &table, .heads = {a, NULL, 0, 0}};
        const char *end = f->all.ptr + f->all.len;
        pick(a, &k, f->all.ptr + f->head.len, end, f);
        const char *pattern = strstr(f->all.ptr, ", pattern ");
        const char *kp = pattern && pattern < end && keypaths.items ? keypaths.items : "";
        if (*kp) pick(a, &k, kp, kp + strlen(kp), f);
        const char *one = one_printf(a, "%s%s%s%.*s\n", stage, k.heads.items ? k.heads.items : "", kp, (int)f->all.len, f->all.ptr);
        const char *why = NULL;
        cx->refusals.count = 0;
        IrModule *m = ir_parse(cx, one, &why);
        if (!m) { count_place(run, "reader", one, why ? why : "?", path); continue; }
        run->read++;
        if (!run->verify) continue;
        cx->refusals.count = 0;
        if (ir_verify(m)) { run->verified++; continue; }
        const OneRefusal *r = &cx->refusals.items[0];
        count(run, one_printf(a, "verifier: %s: %s", one_why_name(r->why), r->text),
              one_printf(a, "%s %.*s", path, (int)f->symbol.len, f->symbol.ptr));
    }
}

static void read_file(Run *run, const char *path) {
    run->files++;
    size_t size;
    const char *text = read_whole(&run->arena, path, &size), *why = NULL;
    OneCx *cx = one_test_cx("M");
    if (run->prelude && !dcl_add_prelude(cx, run->prelude, run->prelude_size, &why)) {
        fprintf(stderr, "prelude: %s\n", why ? why : "?");
        for (uint32_t i = 0; i < cx->refusals.count && i < 10; i++)
            fprintf(stderr, "  %u:%u %s [%s]\n", cx->refusals.items[i].loc.line, cx->refusals.items[i].loc.col, cx->refusals.items[i].text, cx->refusals.items[i].place);
        exit(2);
    }
    const char *items = text;
    while (*items && strncmp(items, "\nsil", 4) && strncmp(items, "\nopaque", 7)) items++;
    if (*items) items++;
    const char *head = one_printf(&run->arena, "%.*s", (int)(items - text), text);
    if (ir_parse(cx, head, &why)) run->files_read++;
    else count_place(run, "declarations", head, why ? why : "?", path);
    while (!strncmp(items, "opaque", 6)) {                  /* each alone: one that is not found hides no other */
        const char *line = one_printf(&run->arena, "%.*s\n", (int)strcspn(items, "\n"), items);
        if (!ir_parse(cx, line, &why)) count_place(run, "opaque", line, why ? why : "?", path);
        items += strlen(line);
    }
    while (*items == '\n') items++;
    read_functions(run, cx, path, text, items);
    one_test_cx_free(cx);
}

static int by_count(const void *a, const void *b) {
    const Reason *x = a, *y = b;
    return x->count < y->count ? 1 : x->count > y->count ? -1 : strcmp(x->text, y->text);
}

int main(int argc, char **argv) {
    Run run;
    memset(&run, 0, sizeof run);
    arena_init(&run.arena, 1u << 20);
    run.show = 40;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--prelude") && i + 1 < argc) run.prelude = read_whole(&run.arena, argv[++i], &run.prelude_size);
        else if (!strcmp(argv[i], "--show") && i + 1 < argc) run.show = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--verify")) run.verify = true;
        else read_file(&run, argv[i]);
    }
    printf("%u of %u files: declarations read; %u of %u functions read, %u verified\n", run.files_read, run.files, run.read,
           run.funcs, run.verified);
    if (run.reasons.count) qsort(run.reasons.items, run.reasons.count, sizeof *run.reasons.items, by_count);
    for (uint32_t i = 0; i < run.reasons.count && i < run.show; i++)
        printf("%6u  %s\n        %s\n", run.reasons.items[i].count, run.reasons.items[i].text, run.reasons.items[i].example);
    arena_free(&run.arena);
    return 0;
}
