/* prelude.h: a test context with the library modules of tests/one/prelude.swift, and source as text. */
#ifndef RAPIDC_ONE_P03_PRELUDE_H
#define RAPIDC_ONE_P03_PRELUDE_H

#include "../P01/check.h"

#include "dcl_in.h"
#include "parser.h"

#include <stdlib.h>

static inline char *read_text(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t used = 0, cap = 1u << 16;
    char *text = malloc(cap);
    for (size_t n; text && (n = fread(text + used, 1, cap - used - 1, f)) > 0;) {
        used += n;
        if (used + 1 < cap) continue;
        cap *= 2;
        char *more = realloc(text, cap);
        if (!more) free(text);
        text = more;
    }
    fclose(f);
    if (text) text[used] = '\0';
    *size = used;
    return text;
}

static inline bool add_prelude(OneCx *cx) {
    size_t size;
    char *text = read_text("tests/one/prelude.swift", &size);
    const char *why = "it cannot be read";
    const bool ok = text && dcl_add_prelude(cx, text, size, &why);
    if (!ok) fprintf(stderr, "prelude: %s\n", why);
    free(text);
    return ok;
}

static inline const char *sig_str(OneCx *cx, const GenSig *sig) {
    OneText text = {.arena = cx->arena};
    if (!sig) return "";
    ty_print_sig(&text, sig);
    return text.items;
}

/* A file of the module, with bodies. */
static inline SourceFile *parse_text(OneCx *cx, const char *text, size_t size) {
    Arena *arena = cx->module->arena;
    ParseResult result = {0};
    SourceFile *file = parse_source_file(arena, arena_copy_bytes(arena, text, size), (uint32_t)size, &result);
    if (file && result.ok) return file;
    fprintf(stderr, "%u:%u: %s\n", result.first_error.loc.line, result.first_error.loc.col,
            result.first_error.msg ? result.first_error.msg : "does not parse");
    return NULL;
}

static inline bool add_text(OneCx *cx, const char *text) {
    SourceFile *file = parse_text(cx, text, strlen(text));
    if (!file) return false;
    cx->source->decls = file->decls;                /* one_test_cx has one file */
    cx->source->decl_count = file->decl_count;
    return dcl_add_source(cx, file, 0);
}

#endif /* RAPIDC_ONE_P03_PRELUDE_H */
