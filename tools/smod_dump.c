/* smod_dump: prints the records of a .swiftmodule, .swiftdoc or .swiftsourceinfo file.
 *   smod_dump FILE              every record: block, name, numbers, text
 *   smod_dump --formats FILE    the fields that the file's own abbreviations give each kind of record
 *   smod_dump --tree FILE       the content, without numbers of the file: see tools/smod_tree.c
 *   smod_dump --count FILE..    how often each kind of record occurs in all the files together
 *
 * Build: clang -std=c11 -O2 -Icompiler -Ione tools/smod_dump.c tools/smod_tree.c one/smod_bits.c one/smod_file.c one/one.c compiler/arena.c \
 *            -Wl,-dead_strip
 */
#include "smod_bits.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

bool smod_tree(const void *data, size_t size, Arena *arena, const char **why);

static const uint8_t magics[][4] = {{0xE2, 0x9C, 0xA8, 0x0E}, {0xE2, 0x9C, 0xA8, 0x07}, {0xF0, 0x9F, 0x8F, 0x8E}};

typedef struct Tally { uint32_t block, code; uint64_t count, ops; uint32_t files; StrView block_name, name; const char *last; } Tally;
typedef ONE_VEC(Tally) Tallies;

static void *slurp(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    void *p = malloc((size_t)n + 1);
    *size = p ? fread(p, 1, (size_t)n, f) : 0;
    fclose(f);
    return p;
}

static void text(StrView s) {
    putchar('\'');
    for (uint32_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (c == 0) fputs("\\0", stdout);
        else if (isprint(c) && c != '\\') putchar(c);
        else printf("\\x%02x", c);
    }
    putchar('\'');
}

static void name(uint32_t number, StrView s) {
    if (s.len) printf("%.*s", (int)s.len, s.ptr);
    else printf("#%u", number);
}

static bool dump(BitsReader *r, Arena *arena, Tallies *tallies, const char *path) {
    uint32_t number = 0;
    for (;;) {
        BitsRecord rec;
        uint64_t at = r->at;
        int depth = (int)r->levels.count;
        switch (bits_next(r, &rec)) {
        case BITS_BLOCK:
            if (!tallies) {
                printf("%*s<", depth * 2, "");
                name(r->block, bits_block_name(r, r->block));
                printf(" block=%u>\n", r->block);
            }
            if (!bits_enter(r)) return false;
            number = 0;
            break;
        case BITS_END_BLOCK:
            if (!tallies) printf("%*s</>\n", (depth - 1) * 2, "");
            break;
        case BITS_RECORD: {
            uint32_t block = r->levels.items[r->levels.count - 1].block;
            if (tallies) {
                Tally *t = NULL;
                for (uint32_t i = 0; i < tallies->count && !t; i++)
                    if (tallies->items[i].block == block && tallies->items[i].code == rec.code) t = &tallies->items[i];
                if (!t) {
                    t = ONE_PUSH(arena, tallies);
                    *t = (Tally){.block = block, .code = rec.code, .block_name = bits_block_name(r, block), .name = bits_code_name(r, block, rec.code)};
                }
                t->count++;
                t->ops += rec.count;
                if (t->last != path) { t->last = path; t->files++; }
                break;
            }
            printf("%*s%u @%llu ", depth * 2, "", number++, (unsigned long long)at);
            name(rec.code, bits_code_name(r, block, rec.code));
            printf("(%u)", rec.code);
            for (uint32_t i = 0; i < rec.count; i++) printf(" %llu", (unsigned long long)rec.ops[i]);
            if (rec.has_blob) { putchar(' '); text(rec.blob); }
            putchar('\n');
            break;
        }
        case BITS_END: return true;
        case BITS_BAD: return false;
        }
    }
}

/* Fields as the abbreviations have them, printed when a block ends. */
static bool formats(BitsReader *r) {
    static const char *const kinds[] = {"=", "f", "v", "[]", "c6", "blob"};
    for (;;) {
        BitsRecord rec;
        BitsLevel level = r->levels.count ? r->levels.items[r->levels.count - 1] : (BitsLevel){0};
        switch (bits_next(r, &rec)) {
        case BITS_BLOCK: if (!bits_enter(r)) return false; break;
        case BITS_END_BLOCK:
            for (uint32_t i = 0; i < level.abbrevs.count; i++) {
                const BitsAbbrev *a = &level.abbrevs.items[i];
                name(level.block, bits_block_name(r, level.block));
                putchar(' ');
                if (a->ops[0].kind == 0) name((uint32_t)a->ops[0].value, bits_code_name(r, level.block, (uint32_t)a->ops[0].value));
                printf("(%llu):", (unsigned long long)a->ops[0].value);
                for (uint32_t k = 1; k < a->count; k++) {
                    printf(" %s", a->ops[k].kind < 6 ? kinds[a->ops[k].kind] : "?");
                    if (a->ops[k].kind < 3) printf("%llu", (unsigned long long)a->ops[k].value);
                }
                putchar('\n');
            }
            break;
        case BITS_RECORD: break;
        case BITS_END: return true;
        case BITS_BAD: return false;
        }
    }
}

int main(int argc, char **argv) {
    bool count = argc > 1 && !strcmp(argv[1], "--count"), layout = argc > 1 && !strcmp(argv[1], "--formats");
    bool tree = argc > 1 && !strcmp(argv[1], "--tree");
    int first = count || layout || tree ? 2 : 1, status = 0;
    if (first >= argc) return fputs("usage: smod_dump [--formats | --count | --tree]| --count] file..\n", stderr), 2;
    Arena arena;
    arena_init(&arena, 1 << 16);
    Tallies tallies = {0};
    for (int i = first; i < argc; i++) {
        size_t size = 0;
        void *data = slurp(argv[i], &size);
        if (tree) {
            const char *why = NULL;
            if (data && smod_tree(data, size, &arena, &why)) continue;
            fprintf(stderr, "%s: %s\n", argv[i], !data ? "cannot be read" : why ? why : "damaged");
            status = 1;
            continue;
        }
        BitsReader r;
        bool ok = false;
        for (size_t m = 0; data && !ok && m < sizeof(magics) / sizeof(*magics); m++) ok = bits_open(&r, &arena, data, size, magics[m]);
        if (!ok || !(layout ? formats(&r) : dump(&r, &arena, count ? &tallies : NULL, argv[i]))) {
            fprintf(stderr, "%s: %s\n", argv[i], !data ? "cannot be read" : r.why ? r.why : "damaged");
            status = 1;
        }
    }
    for (uint32_t i = 0; i < tallies.count; i++) {
        const Tally *t = &tallies.items[i];
        printf("%u.%u ", t->block, t->code);
        name(t->block, t->block_name);
        putchar(' ');
        name(t->code, t->name);
        printf(" records=%llu files=%u numbers=%llu\n", (unsigned long long)t->count, t->files, (unsigned long long)t->ops);
    }
    return status;
}
