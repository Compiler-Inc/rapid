/*
 * test_file.c: smod_file.c on files that may be anything.
 *
 *     test_file                     a file made here: what it says comes back
 *     test_file <file> <n>          every entity of a .swiftmodule file, then of n spoiled copies; run under the sanitizers
 */
#include "smod_file.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static uint64_t state = 88172645463325252u;
static uint64_t chance(uint64_t below) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state % below;
}

static const SmodKind kinds[] = {SMOD_K_TYPE, SMOD_K_DECL, SMOD_K_CONTEXT, SMOD_K_SIG, SMOD_K_ENV, SMOD_K_CONF,
                                 SMOD_K_ABSTRACT, SMOD_K_PACK, SMOD_K_LAYOUT, SMOD_K_SUBS, SMOD_K_CLANG};

/* Reads all there is. */
static bool read_all(const void *data, size_t size, const char **why) {
    Arena arena;
    arena_init(&arena, 0);
    SmodFile f;
    bool ok = smod_open(&f, &arena, data, size);
    for (uint32_t k = 0; ok && k < sizeof kinds / sizeof *kinds; k++) {
        for (uint32_t i = 1; ok && i <= f.tables[kinds[k]].count; i++) {
            const SmodEntity *e = smod_entity(&f, kinds[k], i);
            ok = e && e->count;
            smod_main(e);
        }
    }
    for (uint32_t i = 0; ok && i < f.index[SMOD_I_IDENTIFIERS].count; i++) {
        StrView s;
        ok = smod_identifier(&f, SMOD_ID_FIRST + i, &s);
    }
    static char text[200];
    snprintf(text, sizeof text, "%s", f.why ? f.why : "");
    *why = text;
    arena_free(&arena);
    return ok;
}

static void blob(BitsWriter *w, uint32_t code, const char *s) { bits_blob(w, code, NULL, 0, s, strlen(s)); }

/* `struct A {}` and little else. */
static BitsWriter small(Arena *arena) {
    BitsWriter w;
    bits_start(&w, arena, smod_magic);
    bits_begin(&w, SMOD_BLOCK_MODULE);
    bits_begin(&w, SMOD_BLOCK_CONTROL);
    blob(&w, 2, "M");
    bits_blob(&w, 1, (uint64_t[]){SMOD_MAJOR, SMOD_MINOR, 5, 5, 0, 0, 0, 0}, 8, "x", 1);
    blob(&w, 3, "arm64-apple-macosx14.0");
    bits_end(&w);
    bits_begin(&w, SMOD_BLOCK_DECLS);
    uint64_t decl = bits_at(&w);
    bits_record(&w, SMOD_STRUCT_DECL, (uint64_t[]){SMOD_ID_FIRST, 0, 0, 0, 0, 4, 0, 0}, 8);
    bits_record(&w, SMOD_MEMBERS, NULL, 0);
    uint64_t type = bits_at(&w);
    bits_record(&w, SMOD_NOMINAL_TYPE, (uint64_t[]){1, 0}, 2);
    bits_end(&w);
    bits_begin(&w, SMOD_BLOCK_IDENTIFIERS);
    bits_blob(&w, 1, NULL, 0, "\0A\0", 3);
    bits_end(&w);
    bits_begin(&w, SMOD_BLOCK_INDEX);
    bits_record(&w, SMOD_K_TYPE, &type, 1);
    bits_record(&w, SMOD_K_DECL, &decl, 1);
    bits_record(&w, SMOD_I_IDENTIFIERS, (uint64_t[]){1}, 1);
    bits_end(&w);
    bits_end(&w);
    return w;
}

static void spoil(const uint8_t *data, size_t size, uint32_t rounds) {
    uint32_t bad = 0;
    for (uint32_t i = 0; i < rounds; i++) {
        const char *why;
        size_t part = i % 4 ? size : chance(size / 4 + 1) * 4;
        uint8_t *copy = malloc(part + 1);
        CHECK(copy);
        memcpy(copy, data, part);
        for (uint32_t k = 0, n = 1 + (uint32_t)chance(6); i % 4 && k < n; k++) copy[chance(part)] ^= (uint8_t)(1u << chance(8));
        if (!read_all(copy, part, &why)) {
            CHECK(*why);
            bad++;
        }
        free(copy);
    }
    printf("test_file: %u of %u spoiled files refused with a reason, none crashed\n", bad, rounds);
}

int main(int argc, char **argv) {
    Arena arena;
    arena_init(&arena, 0);
    const char *why = "";
    if (argc > 2) {
        FILE *f = fopen(argv[1], "rb");
        CHECK(f && !fseek(f, 0, SEEK_END));
        size_t size = (size_t)ftell(f);
        rewind(f);
        uint8_t *data = arena_alloc(&arena, size, 8);
        CHECK(fread(data, 1, size, f) == size);
        fclose(f);
        bool ok = read_all(data, size, &why);
        if (!ok) printf("%s: %s\n", argv[1], why);
        CHECK(ok);
        spoil(data, size, (uint32_t)atoi(argv[2]));
    } else {
        BitsWriter w = small(&arena);
        SmodFile f;
        StrView name;
        CHECK(smod_open(&f, &arena, w.bytes.items, w.bytes.count));
        CHECK(f.name.len == 1 && *f.name.ptr == 'M' && f.tables[SMOD_K_DECL].count == 1);
        const SmodEntity *e = smod_entity(&f, SMOD_K_DECL, 1);
        CHECK(e && e->count == 2 && smod_main(e)->code == SMOD_STRUCT_DECL && smod_find(e, SMOD_MEMBERS));
        CHECK(smod_identifier(&f, smod_main(e)->ops[0], &name) && name.len == 1 && *name.ptr == 'A');
        CHECK(!smod_entity(&f, SMOD_K_TYPE, 0) && !f.why);
        CHECK(!smod_entity(&f, SMOD_K_TYPE, 2) && f.why);
        spoil(w.bytes.items, w.bytes.count, 4000);
    }
    arena_free(&arena);
    return 0;
}
