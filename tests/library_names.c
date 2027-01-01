/* Keeps names of the library out of the compiler.
 *
 * A compiler that decides something by the text "append" or "map" is wrong as soon as a program has its own `append`,
 * and it knows only the overloads that somebody thought of. Facts about the library come from its declarations. This
 * tool reads C sources and reports every string literal that is the name of a public declaration of the library.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror -Icompiler -Isdk tests/library_names.c sdk/sdk_image.c \
 *            sdk/sdk_image_ast.c compiler/arena.c compiler/ast.c -o library_names
 * usage: library_names IMAGE BASELINE FILE.c...            compares with the baseline
 *        library_names --record IMAGE BASELINE FILE.c...   writes a new one and keeps the reasons of the old one
 *
 * A line of the baseline is: file, name, count, reason. The reason is `language` for a name that belongs to the
 * language (Self, Copyable, the parts of Builtin) or to a text format of our own, and `debt` for one that has to go.
 * A new name or a higher count is an error. So is a lower count: then the baseline has to be recorded again, which
 * keeps it from growing back.
 *
 * The exit status is 0 if nothing differs, 1 if something does, 2 if a file cannot be read. */
#include "sdk_image.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const MODULES[] = {"Swift", "_Concurrency", "_StringProcessing", "Foundation", "Observation", "Combine",
                                      "CoreFoundation", "CoreGraphics", "SwiftUI", "SwiftUICore", "UIKit"};
enum { MODULE_COUNT = sizeof(MODULES) / sizeof(MODULES[0]) };

typedef struct Entry {
    char *file, *name, *reason;
    unsigned count, line; /* line of the first use */
} Entry;

typedef struct List {
    Entry *items;
    size_t count, room;
} List;

static void die(const char *what, const char *name) {
    fprintf(stderr, "library_names: %s: %s\n", name, what);
    exit(2);
}

static char *copy(const char *text, size_t length) {
    char *out = malloc(length + 1);
    if (!out) die("out of memory", "copy");
    memcpy(out, text, length);
    out[length] = 0;
    return out;
}

static Entry *find(const List *list, const char *file, const char *name) {
    for (size_t i = 0; i < list->count; i++)
        if (!strcmp(list->items[i].name, name) && !strcmp(list->items[i].file, file)) return &list->items[i];
    return NULL;
}

static Entry *add(List *list, const char *file, const char *name) {
    if (list->count == list->room) {
        list->room = list->room ? list->room * 2 : 256;
        list->items = realloc(list->items, list->room * sizeof(Entry));
        if (!list->items) die("out of memory", "list");
    }
    Entry *e = &list->items[list->count++];
    *e = (Entry){.file = copy(file, strlen(file)), .name = copy(name, strlen(name))};
    return e;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t used = 0, room = 1 << 16;
    char *text = malloc(room);
    while (text) {
        used += fread(text + used, 1, room - used - 1, f);
        if (used < room - 1) break;
        text = realloc(text, room *= 2);
    }
    if (!text || ferror(f)) die("cannot be read", path);
    fclose(f);
    text[used] = 0;
    return text;
}

static bool from_library(const SdkImage *image, const SdkModuleId *modules, SdkDeclId id) {
    SdkDecl d;
    if (!sdk_decl(image, id, &d)) return false;
    for (unsigned i = 0; i < MODULE_COUNT; i++)
        if (modules[i] && d.module == modules[i]) return true;
    return false;
}

static bool is_library_name(const SdkImage *image, const SdkModuleId *modules, const char *name) {
    const SdkIds found[2] = {sdk_lookup(image, sv_from_cstr(name)), sdk_members_anywhere(image, sv_from_cstr(name))};
    for (unsigned k = 0; k < 2; k++)
        for (uint32_t i = 0; i < found[k].count; i++)
            if (from_library(image, modules, found[k].ids[i])) return true;
    return false;
}

static bool is_identifier(const char *s, size_t n) {
    if (n < 2 || isdigit((unsigned char)s[0])) return false;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '_') return false;
    return true;
}

/* The end of the literal that starts at `p` with its quote, behind the closing one. */
static const char *literal_end(const char *p) {
    const char quote = *p++;
    while (*p && *p != quote && *p != '\n') p += *p == '\\' && p[1] ? 2 : 1;
    return *p == quote ? p + 1 : p;
}

static bool in_include(const char *text, const char *p) {
    while (p > text && p[-1] != '\n') p--;
    while (*p == ' ' || *p == '\t') p++;
    return *p == '#' && strstr(p, "include") && strstr(p, "include") < strchr(p, '"');
}

static void scan(const char *path, const SdkImage *image, const SdkModuleId *modules, List *out) {
    char *text = read_file(path);
    if (!text) die("cannot be opened", path);
    unsigned line = 1;
    for (const char *p = text; *p;) {
        const char *end = p + 1;
        if (p[0] == '/' && p[1] == '/') {
            end = p + strcspn(p, "\n");
        } else if (p[0] == '/' && p[1] == '*') {
            end = strstr(p + 2, "*/");
            end = end ? end + 2 : p + strlen(p);
        } else if (*p == '\'' || *p == '"') {
            end = literal_end(p);
            const size_t n = end - p >= 2 ? (size_t)(end - p - 2) : 0;
            if (*p == '"' && is_identifier(p + 1, n) && !in_include(text, p)) {
                char *name = copy(p + 1, n);
                if (is_library_name(image, modules, name)) {
                    Entry *e = find(out, path, name);
                    if (!e) (e = add(out, path, name))->line = line;
                    e->count++;
                }
                free(name);
            }
        }
        for (; p < end; p++) line += *p == '\n';
    }
    free(text);
}

static void read_baseline(const char *path, List *out) {
    char *text = read_file(path), *rest = text, *line;
    while (text && (line = strsep(&rest, "\n"))) {
        if (!*line || *line == '#') continue;
        const char *file = strsep(&line, "\t"), *name = strsep(&line, "\t"), *count = strsep(&line, "\t");
        if (!name || !count || !line || !*line) die("a line does not have four columns", path);
        if (strcmp(line, "language") && strcmp(line, "debt")) die("the reason is not `language` or `debt`", path);
        Entry *e = add(out, file, name);
        e->count = (unsigned)strtoul(count, NULL, 10);
        e->reason = copy(line, strlen(line));
    }
    free(text);
}

static int by_place(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    const int files = strcmp(x->file, y->file);
    return files ? files : strcmp(x->name, y->name);
}

static void record(const char *path, const List *now, const List *before) {
    FILE *f = fopen(path, "w");
    if (!f) die("cannot be written", path);
    fputs("# file\tname\tcount\treason (language: belongs to the language or to a format of ours; debt: has to go)\n", f);
    for (size_t i = 0; i < now->count; i++) {
        const Entry *e = &now->items[i], *old = find(before, e->file, e->name);
        fprintf(f, "%s\t%s\t%u\t%s\n", e->file, e->name, e->count, old ? old->reason : "debt");
    }
    if (fclose(f) != 0) die("cannot be written", path);
}

static unsigned compare(const List *now, const List *before) {
    unsigned errors = 0;
    for (size_t i = 0; i < now->count; i++) {
        const Entry *e = &now->items[i], *old = find(before, e->file, e->name);
        if (old && old->count >= e->count) continue;
        printf("%s:%u: error: \"%s\" is a name of the library (%u uses, %u known). Ask for the declaration instead.\n",
               e->file, e->line, e->name, e->count, old ? old->count : 0);
        errors++;
    }
    for (size_t i = 0; i < before->count; i++) {
        const Entry *old = &before->items[i], *e = find(now, old->file, old->name);
        if (e && e->count >= old->count) continue;
        printf("%s: error: \"%s\" is used less than before (%u, was %u). Record the baseline again.\n", old->file, old->name,
               e ? e->count : 0, old->count);
        errors++;
    }
    return errors;
}

static void drop(List *list) {
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].file);
        free(list->items[i].name);
        free(list->items[i].reason);
    }
    free(list->items);
}

int main(int argc, char **argv) {
    const bool recording = argc > 1 && !strcmp(argv[1], "--record");
    if (recording) argc--, argv++;
    if (argc < 4) {
        fprintf(stderr, "usage: library_names [--record] IMAGE BASELINE FILE.c...\n");
        return 2;
    }
    char why[512] = "";
    SdkImage *image = sdk_image_open(argv[1], why, sizeof(why));
    if (!image) die(why, argv[1]);
    SdkModuleId modules[MODULE_COUNT] = {0};
    unsigned known = 0;
    for (uint32_t id = 1; id <= sdk_module_count(image); id++) {
        SdkModule m;
        if (!sdk_module(image, id, &m)) continue;
        for (unsigned i = 0; i < MODULE_COUNT; i++)
            if (!strcmp(m.name, MODULES[i])) modules[i] = id, known++;
    }
    if (known != MODULE_COUNT) die("a module of the library is missing", argv[1]);

    List now = {0}, before = {0};
    for (int i = 3; i < argc; i++) scan(argv[i], image, modules, &now);
    qsort(now.items, now.count, sizeof(Entry), by_place);
    read_baseline(argv[2], &before);
    unsigned errors = 0, uses = 0, debt = 0;
    for (size_t i = 0; i < now.count; i++) {
        const Entry *old = find(&before, now.items[i].file, now.items[i].name);
        uses += now.items[i].count;
        if (!old || strcmp(old->reason, "language")) debt += now.items[i].count;
    }
    if (recording) record(argv[2], &now, &before);
    else errors = compare(&now, &before);
    printf("LIBRARY_NAMES files=%d names=%zu uses=%u debt=%u errors=%u\n", argc - 3, now.count, uses, debt, errors);
    drop(&now);
    drop(&before);
    sdk_image_close(image);
    return errors ? 1 : 0;
}
