/*
 * reader_test.c: reads every inline function of preprocessed headers and says how many are understood and why the others
 * are not. Writes what it believes about the layout of every type as assertions that the C compiler can check.
 *
 *     test_all read headers.i layout.inc [-v]
 */
#include "cbody_int.h"
#include "importer.h"
#include "programs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Reason { const char *text; uint32_t count, functions; const char *example; } Reason;

static bool in_framework(const ChDecl *d) {
    static const char part[] = "/Frameworks/";
    for (uint32_t i = 0; i + sizeof part <= d->file.len; i++)
        if (memcmp(d->file.ptr + i, part, sizeof part - 1) == 0) return true;
    return false;
}

static int more_first(const void *a, const void *b) {
    const Reason *x = a, *y = b;
    return x->count != y->count ? (x->count < y->count) - (x->count > y->count) : strcmp(x->text, y->text);
}

static void read_functions(OneCx *cx, const ChHeaders *h, bool frameworks, bool verbose) {
    Reason reasons[128];
    uint32_t reason_count = 0, all = 0, good = 0;
    for (uint32_t i = 0; i < ch_count(h); i++) {
        const ChDecl *d = ch_at(h, i);
        if (!d->is_body || in_framework(d) != frameworks) continue;
        all++;
        uint32_t mark = one_mark(cx);
        if (cb_parse(cx, imp_func(d->name))) { good++; continue; }
        if (one_clean_since(cx, mark)) { printf("NO REASON: %.*s\n", (int)d->name.len, d->name.ptr); continue; }
        const char *why = cx->refusals.items[mark].text;
        if (verbose) printf("  %.*s: %s\n", (int)d->name.len, d->name.ptr, why);
        uint32_t r = 0;
        while (r < reason_count && strcmp(reasons[r].text, why) != 0) r++;
        if (r == reason_count) {
            if (reason_count == 128) continue;
            reasons[reason_count++] = (Reason){.text = why, .example = one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr)};
        }
        reasons[r].count++;
    }
    qsort(reasons, reason_count, sizeof *reasons, more_first);
    printf("%s: %u inline functions, %u read\n", frameworks ? "frameworks" : "others", all, good);
    for (uint32_t r = 0; r < reason_count; r++)
        printf("%6u  %s  (%s)\n", reasons[r].count, reasons[r].text, reasons[r].example);
}

static void print_layout(FILE *out, const char *prefix, StrView name, const CbType *t) {
    fprintf(out, "_Static_assert(sizeof(%s%.*s)==%llu&&_Alignof(%s%.*s)==%u", prefix, (int)name.len, name.ptr,
            (unsigned long long)t->size, prefix, (int)name.len, name.ptr, t->align);
    if (t->kind == CB_T_INT) fprintf(out, "&&((%s%.*s)-1<0)==%d", prefix, (int)name.len, name.ptr, t->is_signed);
    if (t->kind == CB_T_RECORD)
        for (uint32_t i = 0; i < t->field_count; i++) {
            const CbField *f = &t->fields[i];
            if (f->name.len && !f->bits)
                fprintf(out, "&&__builtin_offsetof(%s%.*s,%.*s)==%llu", prefix, (int)name.len, name.ptr, (int)f->name.len,
                        f->name.ptr, (unsigned long long)f->offset);
        }
    fprintf(out, ",\"%.*s\");\n", (int)name.len, name.ptr);
}

/* Bit-fields have no offset: a constant is written into one and read back in C, see layout_test in the job. */
static void write_layouts(OneCx *cx, const ChHeaders *h, const char *path) {
    FILE *out = fopen(path, "w");
    if (!out) { fprintf(stderr, "cannot write %s\n", path); exit(2); }
    CbParser parser, *p = &parser;
    cb_parser_init(p, cx, imp_func(sv_from_cstr("layouts")));
    uint32_t known = 0, unknown = 0;
    for (uint32_t i = 0; i < ch_name_count(h); i++) {
        bool tag;
        StrView name = ch_name_at(h, i, &tag);
        p->failed = false;
        p->depth = 0;
        const CbBind *b = cb_find(p, name, tag);
        if (!b) { unknown++; continue; }
        if (b->kind != CB_BIND_TYPE && b->kind != CB_BIND_TAG) continue;
        const CbType *t = b->type;
        if (t->kind == CB_T_FUNC || t->kind == CB_T_VOID || t == cb_basic(CB_CLASS)) continue;
        if (!cb_complete(p, t) || (t->kind == CB_T_ARRAY && t->incomplete)) { unknown++; continue; }
        known++;
        print_layout(out, !tag ? "" : cb_is_int(t) ? "enum " : t->is_union ? "union " : "struct ", name, t);
    }
    fclose(out);
    printf("layouts: %u written, %u names not understood\n", known, unknown);
}

int reader_main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: test_all read headers.i layout.inc [-v]\n"); return 2; }
    size_t length;
    char *text = imp_read_file(argv[1], &length);
    ChHeaders *h = ch_open(text, length);
    OneCx *cx = one_test_cx("Test");
    imp_use(cx, h);
    read_functions(cx, h, true, argc > 3);
    read_functions(cx, h, false, false);
    write_layouts(cx, h, argv[2]);
    one_test_cx_free(cx);
    ch_close(h);
    free(text);
    return 0;
}
