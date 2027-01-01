/* output_map.c: see the header. */
#include "output_map.h"
#include "../sdk/json_cursor.h"
#include "../one/path_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int by_name(const OutputEntry *a, const OutputEntry *b) {
    const int input = strcmp(a->input, b->input);
    return input ? input : strcmp(a->kind, b->kind);
}

/* Equal names stay in the order of the file, so that the first of them can be kept. */
typedef struct Read { OutputEntry entry; size_t order; } Read;

static int by_name_and_order(const void *left, const void *right) {
    const Read *a = left, *b = right;
    const int name = by_name(&a->entry, &b->entry);
    return name ? name : (a->order > b->order) - (a->order < b->order);
}

static const char *message(Arena *arena, const char *path, const char *what) {
    static const char k_text[] = "unable to load output file map '%s': %s";
    const size_t size = sizeof(k_text) + strlen(path) + strlen(what);
    char *text = arena_alloc(arena, size, 1);
    snprintf(text, size, k_text, path, what);
    return text;
}

static char *read_file(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    struct stat st;
    char *text = NULL;
    if (f && !fstat(fileno(f), &st) && S_ISREG(st.st_mode)) {
        text = arena_alloc(arena, (size_t)st.st_size + 1, 1);
        *size = fread(text, 1, (size_t)st.st_size, f);
        if (ferror(f)) text = NULL;
    }
    if (f) fclose(f);
    return text;
}

/* { "input": { "kind": "path", ... }, ... } and nothing behind it. */
static bool read_all(Arena *arena, const char *folder, JsonCursor *j, Read **reads, size_t *count) {
    StrView input, kind, path;
    size_t cap = 0;
    if (!json_enter(j, '{')) return false;
    while (json_next_key(j, &input)) {
        const char *name = input.len ? one_path_clean(arena, folder, arena_copy_bytes(arena, input.ptr, input.len)) : "";
        if (!json_enter(j, '{')) return false;
        while (json_next_key(j, &kind)) {
            if (!json_string(j, &path)) return false;
            if (*count == cap) {
                Read *more = realloc(*reads, (cap = cap ? 2 * cap : 64) * sizeof(**reads));
                if (!more) abort();
                *reads = more;
            }
            (*reads)[*count] = (Read){{name, arena_copy_bytes(arena, kind.ptr, kind.len), arena_copy_bytes(arena, path.ptr, path.len)},
                                      *count};
            ++*count;
        }
    }
    return !j->bad && !json_peek(j);
}

bool output_map_read(Arena *arena, const char *path, const char *folder, OutputMap *out, const char **why) {
    *out = (OutputMap){0};
    size_t size = 0, count = 0;
    char *text = read_file(arena, path, &size);
    if (!text) {
        const char *slash = strrchr(path, '/');
        static const char k_what[] = "The file \u201c%s\u201d couldn\u2019t be opened because there is no such file.";
        const char *name = slash ? slash + 1 : path;
        char *what = arena_alloc(arena, sizeof(k_what) + strlen(name), 1);
        snprintf(what, sizeof(k_what) + strlen(name), k_what, name);
        *why = message(arena, path, what);
        return false;
    }
    JsonCursor j = json_cursor(arena, text, size);
    Read *reads = NULL;
    const bool ok = read_all(arena, folder, &j, &reads, &count);
    if (ok && count) {
        qsort(reads, count, sizeof(*reads), by_name_and_order);
        out->entries = arena_alloc(arena, count * sizeof(*out->entries), _Alignof(OutputEntry));
        for (size_t i = 0; i < count; i++) {
            if (i && !by_name(&reads[i - 1].entry, &reads[i].entry)) continue;
            out->entries[out->count++] = reads[i].entry;
        }
    }
    free(reads);
    if (!ok) *why = message(arena, path, "The data couldn\u2019t be read because it isn\u2019t in the correct format.");
    return ok;
}

const char *output_map_path(const OutputMap *map, const char *input, const char *kind) {
    const OutputEntry key = {input, kind, NULL};
    size_t low = 0, high = map->count;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        const int order = by_name(&map->entries[middle], &key);
        if (!order) return map->entries[middle].path;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return NULL;
}
