#include "../linker/macho_tools.h"
#include "../linker/codesign.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;

#define CHECK(test) do { \
    ++checks; \
    if (!(test)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); \
        ++failures; \
    } \
} while (0)

static bool success(MtStatus status) {
    if (status == MT_OK) return true;
    fprintf(stderr, "rewrite: %s\n", mt_status_string(status));
    return false;
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p) {
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

enum {
    TEXT = 32, SECTION = TEXT + 72, UUID = SECTION + 80, BUILD = UUID + 24,
    ID = BUILD + 32, DEP = ID + 32, KEEP = DEP + 32, DROP = KEEP + 24,
    SYM = DROP + 24, DYSYM = SYM + 24, LINKEDIT = DYSYM + 80, END = LINKEDIT + 72,
    CODE = 4096, SYMS = 16384, INDIRECT = SYMS + 64, STRINGS = INDIRECT + 8,
    FILE_SIZE = STRINGS + 32
};
static const uint64_t base = UINT64_C(0x100000000);
static const uint32_t rpath = UINT32_C(0x8000001c);
static uint8_t image[FILE_SIZE];

static void command(size_t offset, uint32_t type, uint32_t size) {
    put32(image + offset, type);
    put32(image + offset + 4, size);
}

static void path_command(size_t offset, uint32_t type, const char *path) {
    uint32_t start = type == rpath ? 12 : 24;
    command(offset, type, type == rpath ? 24 : 32);
    put32(image + offset + 8, start);
    if (type != rpath) {
        put32(image + offset + 12, 123);
        put32(image + offset + 16, 0x00030201);
        put32(image + offset + 20, 0x00010000);
    }
    memcpy(image + offset + start, path, strlen(path) + 1);
}

static void symbol(size_t index, uint32_t name, uint8_t type, uint8_t section, uint64_t address) {
    uint8_t *p = image + SYMS + 16 * index;
    put32(p, name);
    p[4] = type;
    p[5] = section;
    put64(p + 8, address);
}

/* A thin arm64 dylib with writable command padding and a final link-edit
 * segment. The VM base is deliberately above the 32-bit address range. */
static MtBytes fixture(void) {
    memset(image, 0, sizeof(image));
    put32(image, UINT32_C(0xfeedfacf));
    put32(image + 4, 0x0100000c);
    put32(image + 12, 6);
    put32(image + 16, 10);
    put32(image + 20, END - 32);
    put32(image + 24, 0x85);
    command(TEXT, 0x19, 152);
    memcpy(image + TEXT + 8, "__TEXT", 6);
    put64(image + TEXT + 24, base);
    put64(image + TEXT + 32, SYMS);
    put64(image + TEXT + 48, SYMS);
    put32(image + TEXT + 56, 5);
    put32(image + TEXT + 60, 5);
    put32(image + TEXT + 64, 1);
    memcpy(image + SECTION, "__text", 6);
    memcpy(image + SECTION + 16, "__TEXT", 6);
    put64(image + SECTION + 32, base + CODE);
    put64(image + SECTION + 40, 32);
    put32(image + SECTION + 48, CODE);
    put32(image + SECTION + 52, 2);
    put32(image + SECTION + 64, UINT32_C(0x80000400));
    for (size_t i = CODE; i < CODE + 32; i += 4) put32(image + i, UINT32_C(0xd65f03c0));

    command(UUID, 0x1b, 24);
    memset(image + UUID + 8, 0x55, 16);
    command(BUILD, 0x32, 32);
    put32(image + BUILD + 8, 1);
    put32(image + BUILD + 12, 0x000c0000);
    put32(image + BUILD + 16, 0x000e0100);
    put32(image + BUILD + 20, 1);
    put32(image + BUILD + 24, 3);
    put32(image + BUILD + 28, 0x00120000);
    path_command(ID, 0x0d, "/old/id");
    path_command(DEP, 0x0c, "/dep");
    path_command(KEEP, rpath, "/keep");
    path_command(DROP, rpath, "/drop");

    command(SYM, 2, 24);
    put32(image + SYM + 8, SYMS);
    put32(image + SYM + 12, 4);
    put32(image + SYM + 16, STRINGS);
    put32(image + SYM + 20, 32);
    command(DYSYM, 0x0b, 80);
    put32(image + DYSYM + 12, 2);
    put32(image + DYSYM + 16, 2);
    put32(image + DYSYM + 20, 1);
    put32(image + DYSYM + 24, 3);
    put32(image + DYSYM + 28, 1);
    put32(image + DYSYM + 56, INDIRECT);
    put32(image + DYSYM + 60, 2);
    put32(image + INDIRECT, 3);
    put32(image + INDIRECT + 4, 2);

    command(LINKEDIT, 0x19, 72);
    memcpy(image + LINKEDIT + 8, "__LINKEDIT", 10);
    put64(image + LINKEDIT + 24, base + SYMS);
    put64(image + LINKEDIT + 32, 16384);
    put64(image + LINKEDIT + 40, SYMS);
    put64(image + LINKEDIT + 48, FILE_SIZE - SYMS);
    put32(image + LINKEDIT + 56, 1);
    put32(image + LINKEDIT + 60, 1);
    static const char strings[] = "\0debug.c\0_private\0_entry\0_dep";
    memcpy(image + STRINGS, strings, sizeof(strings));
    symbol(0, 1, 0x64, 0, base + CODE);
    symbol(1, 9, 0x0e, 1, base + CODE + 16);
    symbol(2, 18, 0x0f, 1, base + CODE);
    symbol(3, 25, 0x01, 0, 0);
    image[SYMS + 3 * 16 + 7] = 1;
    return (MtBytes){image, sizeof(image)};
}

/* Read the emitted commands independently. Edits can move later commands. */
static const uint8_t *find_command(MtBytes file, uint32_t type, size_t minimum, const char *path) {
    if (file.size < 32 || get32(file.data + 20) > file.size - 32) return NULL;
    size_t end = 32 + (size_t)get32(file.data + 20);
    for (size_t i = 32; end - i >= 8;) {
        const uint8_t *p = file.data + i;
        size_t n = get32(p + 4);
        if (n < 8 || n > end - i) return NULL;
        if (get32(p) == type && n >= minimum) {
            if (!path) return p;
            size_t offset = get32(p + 8);
            if (offset < n && strlen(path) < n - offset &&
                !memcmp(p + offset, path, strlen(path) + 1)) return p;
        }
        i += n;
    }
    return NULL;
}

static void test_edits(void) {
    MtBytes input = fixture();
    uint8_t before[FILE_SIZE], first[16] = {0}, next[16] = {0};
    memcpy(before, image, sizeof(image));
    CHECK(mt_uuid(input, first) == MT_OK);
    CHECK((first[6] >> 4) == 8 && (first[8] >> 6) == 2);
    CHECK(mt_uuid(input, next) == MT_OK && !memcmp(first, next, 16));
    image[CODE + 3] ^= 1;
    CHECK(mt_uuid(input, next) == MT_OK && memcmp(first, next, 16));
    image[CODE + 3] ^= 1;
    static const MtEdit edits[] = {
        {MT_ID, NULL, "@rpath/Current.dylib"},
        {MT_CHANGE, "/dep", "@rpath/Dependency.dylib"},
        {MT_RPATH, "/keep", "/updated"},
        {MT_DELETE_RPATH, "/drop", NULL},
        {MT_ADD_RPATH, NULL, "@loader_path/Support"}
    };
    MtOptions options = {
        .edits = edits, .edit_count = sizeof(edits) / sizeof(*edits),
        .update_uuid = true, .update_build = true,
        .platform = 7, .minimum_os = 0x00110100, .sdk = 0x00120201
    };
    uint8_t *out = NULL;
    size_t size = 0;
    MtReport report = {0};
    CHECK(success(mt_rewrite(input, &options, &out, &size, &report)));
    CHECK(!memcmp(before, image, sizeof(image)));
    if (!out) return;
    MtBytes result = {out, size};
    CHECK(!report.signed_output && !find_command(result, 0x1d, 16, NULL));
    CHECK(report.commands_before == 10 && report.commands_after == 10);
    CHECK(report.symbols_before == 4 && report.symbols_after == 4);
    const uint8_t *id = find_command(result, 0x0d, 24, edits[0].to);
    CHECK(id && get32(id + 12) == 123 && get32(id + 16) == 0x00030201 &&
          get32(id + 20) == 0x00010000);
    CHECK(find_command(result, 0x0c, 24, edits[1].to));
    CHECK(find_command(result, rpath, 12, edits[2].to));
    CHECK(find_command(result, rpath, 12, edits[4].to));
    CHECK(!find_command(result, rpath, 12, "/drop"));
    CHECK(!find_command(result, rpath, 12, "/keep"));
    CHECK(!find_command(result, 0x0c, 24, "/dep"));
    const uint8_t *build = find_command(result, 0x32, 32, NULL);
    CHECK(build && get32(build + 8) == 7 && get32(build + 12) == options.minimum_os &&
          get32(build + 16) == options.sdk && !memcmp(build + 20, image + BUILD + 20, 12));
    const uint8_t *uuid = find_command(result, 0x1b, 24, NULL);
    CHECK(uuid && !memcmp(uuid + 8, first, 16) && !memcmp(report.uuid, first, 16));
    CHECK(mt_uuid(result, next) == MT_OK && !memcmp(first, next, 16));
    const uint8_t *text = find_command(result, 0x19, 152, NULL);
    CHECK(text && get64(text + 72 + 32) == base + CODE && get32(text + 72 + 48) == CODE);
    CHECK(size >= CODE + 32 && !memcmp(out + CODE, image + CODE, 32));
    free(out);
}

static bool has_symbol(MtBytes file, const char *name) {
    const uint8_t *cmd = find_command(file, 2, 24, NULL);
    if (!cmd) return false;
    size_t off = get32(cmd + 8), count = get32(cmd + 12);
    size_t strings = get32(cmd + 16), length = get32(cmd + 20);
    if (off > file.size || count > (file.size - off) / 16 ||
        strings > file.size || length > file.size - strings) return false;
    for (size_t i = 0; i < count; ++i) {
        size_t index = get32(file.data + off + i * 16);
        if (index < length && strlen(name) < length - index &&
            !memcmp(file.data + strings + index, name, strlen(name) + 1)) return true;
    }
    return false;
}

static void test_strip(unsigned mode) {
    MtBytes input = fixture();
    bool exports = mode == MT_STRIP_EXPORTED_ONLY;
    if (exports) {
        /* The undefined record is unused in this variant. */
        put32(image + DYSYM + 56, 0);
        put32(image + DYSYM + 60, 0);
    }
    MtOptions options = {.strip = mode};
    MtReport report = {0};
    uint8_t *out = NULL;
    size_t size = 0;
    CHECK(success(mt_rewrite(input, &options, &out, &size, &report)));
    if (!out) return;
    MtBytes file = {out, size};
    size_t locals = mode == MT_STRIP_DEBUG ? 1 : 0;
    size_t count = locals + 1 + (exports ? 0 : 1);
    CHECK(report.symbols_before == 4 && report.symbols_after == count);
    CHECK(!has_symbol(file, "debug.c"));
    CHECK(has_symbol(file, "_private") == (locals != 0));
    CHECK(has_symbol(file, "_entry"));
    CHECK(has_symbol(file, "_dep") == !exports);
    CHECK(size >= CODE + 32 && !memcmp(out + CODE, image + CODE, 32));
    const uint8_t *sym = find_command(file, 2, 24, NULL);
    const uint8_t *dyn = find_command(file, 0x0b, 80, NULL);
    CHECK(sym && get32(sym + 12) == count);
    CHECK(dyn && !get32(dyn + 8) && get32(dyn + 12) == locals);
    CHECK(dyn && get32(dyn + 16) == locals && get32(dyn + 20) == 1);
    CHECK(dyn && get32(dyn + 28) == (exports ? 0u : 1u));
    if (dyn && !exports) {
        CHECK(get32(dyn + 24) == locals + 1 && get32(dyn + 60) == 2);
        size_t off = get32(dyn + 56);
        CHECK(off <= size && size - off >= 8 && get32(out + off) == locals + 1 &&
              get32(out + off + 4) == locals);
    }
    free(out);
}

static void test_shared_strings(void) {
    MtBytes input = fixture();
    /* The short definition starts inside the longer name. The preceding
     * N_INDR alias references that same suffix via its n_value string index. */
    static const char strings[] = "\0debug.c\0_long_suffix\0_alias";
    memset(image + SYMS, 0, FILE_SIZE - SYMS);
    memcpy(image + STRINGS, strings, sizeof(strings));
    symbol(0, 1, 0x64, 0, base + CODE);
    symbol(1, 22, 0x0b, 0, 14);
    symbol(2, 9, 0x0f, 1, base + CODE);
    symbol(3, 14, 0x0f, 1, base + CODE + 16);
    put32(image + DYSYM + 12, 1);
    put32(image + DYSYM + 16, 1);
    put32(image + DYSYM + 20, 3);
    put32(image + DYSYM + 24, 4);
    put32(image + DYSYM + 28, 0);
    put32(image + DYSYM + 56, 0);
    put32(image + DYSYM + 60, 0);
    MtOptions options = {.strip = MT_STRIP_LOCAL};
    MtReport report = {0};
    uint8_t *out = NULL;
    size_t size = 0;
    CHECK(success(mt_rewrite(input, &options, &out, &size, &report)));
    if (!out) return;
    MtBytes file = {out, size};
    CHECK(report.symbols_after == 3 && !has_symbol(file, "debug.c"));
    CHECK(has_symbol(file, "_long_suffix") && has_symbol(file, "_suffix"));
    CHECK(has_symbol(file, "_alias"));
    const uint8_t *sym = find_command(file, 2, 24, NULL);
    bool resolved = false;
    if (sym) {
        size_t records = get32(sym + 8), pool = get32(sym + 16), n = get32(sym + 20);
        if (records <= size && size - records >= 48 && pool <= size && n <= size - pool) {
            for (size_t i = 0; i < 3; ++i) {
                const uint8_t *entry = out + records + i * 16;
                if (entry[4] != 0x0b) continue;
                uint64_t target = get64(entry + 8);
                resolved = target < n && n - target >= sizeof("_suffix") &&
                           !memcmp(out + pool + target, "_suffix", sizeof("_suffix"));
            }
        }
    }
    CHECK(resolved);
    free(out);
}

static void test_required_import(uint32_t sentinel) {
    /* Insert a writable page of non-lazy symbol pointers before __LINKEDIT.
     * Slot zero needs the import. Slot one holds a local or absolute pointer. */
    static uint8_t data[FILE_SIZE + SYMS];
    fixture();
    memset(data, 0, sizeof(data));
    memcpy(data, image, LINKEDIT);
    memcpy(data + LINKEDIT + 152, image + LINKEDIT, 72);
    memcpy(data + 2 * SYMS, image + SYMS, FILE_SIZE - SYMS);
    put32(data + 16, 11);
    put32(data + 20, END - 32 + 152);
    uint8_t *segment = data + LINKEDIT;
    put32(segment, 0x19);
    put32(segment + 4, 152);
    memcpy(segment + 8, "__DATA", 6);
    put64(segment + 24, base + SYMS);
    put64(segment + 32, SYMS);
    put64(segment + 40, SYMS);
    put64(segment + 48, SYMS);
    put32(segment + 56, 3);
    put32(segment + 60, 3);
    put32(segment + 64, 1);
    uint8_t *section = segment + 72;
    memcpy(section, "__nl_symbol_ptr", 15);
    memcpy(section + 16, "__DATA", 6);
    put64(section + 32, base + SYMS);
    put64(section + 40, 16);
    put32(section + 48, SYMS);
    put32(section + 52, 3);
    put32(section + 64, 6);
    put64(data + SYMS + 8, sentinel == UINT32_C(0x80000000) ? base + CODE + 16 : 123);
    put64(segment + 152 + 24, base + 2 * SYMS);
    put64(segment + 152 + 40, 2 * SYMS);
    put32(data + SYM + 8, 2 * SYMS);
    put32(data + SYM + 16, SYMS + STRINGS);
    put32(data + DYSYM + 56, SYMS + INDIRECT);
    put32(data + SYMS + INDIRECT + 4, sentinel);

    MtOptions options = {.strip = MT_STRIP_EXPORTED_ONLY};
    MtReport report = {0};
    uint8_t *out = NULL;
    size_t size = 0;
    CHECK(success(mt_rewrite((MtBytes){data, sizeof(data)}, &options, &out, &size, &report)));
    if (!out) return;
    MtBytes file = {out, size};
    CHECK(report.symbols_after == 2 && has_symbol(file, "_entry") && has_symbol(file, "_dep"));
    CHECK(!has_symbol(file, "_private") && !has_symbol(file, "debug.c"));
    const uint8_t *dyn = find_command(file, 0x0b, 80, NULL);
    CHECK(dyn && get32(dyn + 24) == 1 && get32(dyn + 28) == 1 && get32(dyn + 60) == 2);
    if (dyn) {
        size_t off = get32(dyn + 56);
        CHECK(off <= size && size - off >= 8 && get32(out + off) == 1 &&
              get32(out + off + 4) == sentinel);
    }
    CHECK(size >= SYMS + 16 && !memcmp(out + SYMS, data + SYMS, 16));
    char *map = NULL;
    size_t length = 0;
    CHECK(mt_image_map(file, "example", &map, &length) == MT_OK);
    CHECK(map && strstr(map, "_dep.got") && !strstr(map, "_private"));
    free(map);
    free(out);
}

static void check_noop(MtBytes input, bool signed_input) {
    MtOptions options = {0};
    MtReport report = {0};
    uint8_t *out = NULL;
    size_t size = 0;
    CHECK(success(mt_rewrite(input, &options, &out, &size, &report)));
    CHECK(out && size == input.size && !memcmp(out, input.data, size));
    CHECK(report.commands_before == report.commands_after &&
          report.symbols_before == report.symbols_after && report.signed_output == signed_input);
    free(out);
}

static void test_signing(void) {
    MtBytes input = fixture();
    check_noop(input, false);
    MtOptions options = {.sign_identifier = "org.example.fixture"};
    MtReport report = {0};
    uint8_t *first = NULL, *second = NULL;
    size_t first_size = 0, second_size = 0;
    CHECK(success(mt_rewrite(input, &options, &first, &first_size, &report)));
    if (!first) return;
    CsInfo info = {0};
    CHECK(report.signed_output && cs_verify_macho((CsBytes){first, first_size},
          (CsBytes){0}, &info) == CS_OK);
    CHECK(info.identifier && !strcmp(info.identifier, options.sign_identifier));

    /* Growing a dependency moves the symbol commands before stripping.
     * The signature must describe both the new commands and the packed tables. */
    MtEdit edits[] = {
        {MT_CHANGE, "/dep", "@loader_path/auxiliary/Dependency.dylib"},
        {MT_ADD_RPATH, NULL, "/extra"}
    };
    MtOptions refresh = {.edits = edits, .edit_count = 2, .update_uuid = true,
                         .strip = MT_STRIP_LOCAL};
    CHECK(success(mt_rewrite((MtBytes){first, first_size}, &refresh, &second,
                             &second_size, &report)));
    if (second) {
        CHECK(report.signed_output && cs_verify_macho((CsBytes){second, second_size},
              (CsBytes){0}, &info) == CS_OK);
        CHECK(info.identifier && !strcmp(info.identifier, options.sign_identifier));
        MtBytes updated = {second, second_size};
        CHECK(find_command(updated, 0x0c, 24, edits[0].to));
        CHECK(find_command(updated, rpath, 12, edits[1].to));
        CHECK(report.symbols_before == 4 && report.symbols_after == 2);
        const uint8_t *sym = find_command(updated, 2, 24, NULL);
        CHECK(sym && (size_t)(sym - second) > SYM && get32(sym + 12) == 2);
        CHECK(has_symbol(updated, "_entry") && has_symbol(updated, "_dep"));
        CHECK(!has_symbol(updated, "_private") && !has_symbol(updated, "debug.c"));
        CHECK(second_size >= CODE + 32 && !memcmp(second + CODE, input.data + CODE, 32));
        CHECK(cs_verify_macho((CsBytes){first, first_size}, (CsBytes){0}, NULL) == CS_OK);
        check_noop(updated, true);
        free(second);
    }
    if (first_size > CODE) {
        first[CODE] ^= 1;
        second = NULL;
        CHECK(mt_rewrite((MtBytes){first, first_size}, &refresh, &second,
                         &second_size, &report) == MT_BAD_SIGNATURE);
        free(second);
    }
    free(first);
}

static MtStatus rewrite_status(MtBytes input, const MtOptions *options) {
    uint8_t *out = NULL;
    size_t size = 0;
    MtReport report = {0};
    MtStatus status = mt_rewrite(input, options, &out, &size, &report);
    if (status != MT_OK) CHECK(!out && !size);
    free(out);
    return status;
}

static void test_failures(void) {
    MtBytes input = fixture();
    MtEdit edits[] = {{MT_ID, NULL, "/new"}, {MT_DELETE_RPATH, "/missing", NULL}};
    MtOptions options = {.edits = edits, .edit_count = 2};
    CHECK(rewrite_status(input, &options) == MT_NOT_FOUND);
    CHECK(!strcmp((char *)image + ID + 24, "/old/id"));
    edits[1] = (MtEdit){MT_ADD_RPATH, NULL, "/keep"};
    CHECK(rewrite_status(input, &options) == MT_DUPLICATE);
    edits[1] = (MtEdit){MT_RPATH, "/keep", "/drop"};
    CHECK(rewrite_status(input, &options) == MT_DUPLICATE);
    edits[1] = (MtEdit){MT_CHANGE, "/dep", ""};
    CHECK(rewrite_status(input, &options) == MT_INVALID_ARGUMENT);
    char large[CODE];
    memset(large, 'a', sizeof(large) - 1);
    large[sizeof(large) - 1] = 0;
    edits[1] = (MtEdit){MT_ADD_RPATH, NULL, large};
    CHECK(rewrite_status(input, &options) == MT_NO_HEADER_SPACE);
    edits[1].to = "/extra";
    image[END] = 1;
    CHECK(rewrite_status(input, &options) == MT_NO_HEADER_SPACE);

    options = (MtOptions){.strip = MT_STRIP_LOCAL};
    const size_t invalid[] = {0, 16, 20, TEXT + 4, SECTION + 48, ID + 8, BUILD + 20,
                              SYM + 8, SYM + 12, SYM + 20, SYMS + 32, DYSYM + 56};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        input = fixture();
        put32(image + invalid[i], UINT32_MAX);
        if (rewrite_status(input, &options) == MT_OK) {
            fprintf(stderr, "accepted malformed field at %zu\n", invalid[i]);
            CHECK(false);
        }
    }
    input = fixture();
    CHECK(rewrite_status((MtBytes){input.data, 31}, &options) != MT_OK);
    CHECK(rewrite_status((MtBytes){input.data, input.size - 1}, &options) != MT_OK);
    memset(image + DEP + 24, 'x', 8);
    CHECK(rewrite_status(input, &options) != MT_OK);
}

static void test_multiple_builds(void) {
    MtBytes input = fixture();
    /* Insert the second platform record immediately after the first. */
    const size_t extra = ID;
    memmove(image + extra + 24, image + extra, END - extra);
    command(extra, 0x32, 24);
    put32(image + extra + 8, 6);
    put32(image + extra + 12, 0x000e0000);
    put32(image + extra + 16, 0x00110000);
    put32(image + extra + 20, 0);
    put32(image + 16, 11);
    put32(image + 20, END - 32 + 24);

    MtOptions options = {.update_build = true, .minimum_os = 0x00100200, .sdk = 0x00120400};
    for (size_t i = 0; i < 2; ++i) {
        size_t changed = i ? extra : BUILD, preserved = i ? BUILD : extra;
        options.platform = i ? 6 : 1;
        uint8_t *out = NULL;
        size_t size = 0;
        MtReport report = {0};
        CHECK(success(mt_rewrite(input, &options, &out, &size, &report)));
        CHECK(out && size == input.size && report.commands_after == 11);
        if (out && size >= extra + 24) {
            CHECK(!memcmp(out + preserved, image + preserved, get32(image + preserved + 4)));
            CHECK(get32(out + changed + 8) == options.platform &&
                  get32(out + changed + 12) == options.minimum_os &&
                  get32(out + changed + 16) == options.sdk);
        }
        free(out);
    }
    options.platform = 99;
    CHECK(rewrite_status(input, &options) == MT_NOT_FOUND);
}

static void test_insert_commands(bool legacy) {
    MtBytes input = fixture();
    /* Remove LC_UUID. Either omit the version command too, or replace it
     * with a 16-byte LC_VERSION_MIN_MACOSX command. */
    size_t next = UUID;
    if (legacy) {
        command(UUID, 0x24, 16);
        put32(image + UUID + 8, 0x000b0000);
        put32(image + UUID + 12, 0x000c0000);
        next += 16;
    }
    size_t removed = ID - next;
    memmove(image + next, image + ID, END - ID);
    memset(image + END - removed, 0, removed);
    put32(image + 16, legacy ? 9 : 8);
    put32(image + 20, (uint32_t)(END - 32 - removed));
    MtOptions options = {.update_uuid = true, .update_build = true, .platform = 1,
                         .minimum_os = 0x000c0000, .sdk = 0x000e0000};
    MtReport report = {0};
    uint8_t *out = NULL;
    size_t size = 0;
    CHECK(success(mt_rewrite(input, &options, &out, &size, &report)));
    if (!out) return;
    MtBytes file = {out, size};
    CHECK(report.commands_before == (legacy ? 9u : 8u) && report.commands_after == 10);
    CHECK(!find_command(file, 0x24, 16, NULL));
    const uint8_t *uuid = find_command(file, 0x1b, 24, NULL);
    CHECK(uuid && !memcmp(uuid + 8, report.uuid, 16));
    CHECK(uuid && (uuid[14] >> 4) == 8 && (uuid[16] >> 6) == 2);
    const uint8_t *build = find_command(file, 0x32, 24, NULL);
    CHECK(build && get32(build + 8) == 1 && get32(build + 12) == options.minimum_os &&
          get32(build + 16) == options.sdk && get32(build + 20) == 0);
    free(out);
}

static void test_dead_strip(void) {
    /* A reachable cycle, a separate unreachable cycle and a retained atom. */
    const bool roots[] = {true, false, false, false, false, true, false};
    const MtEdge edges[] = {{1, 2}, {2, 1}, {0, 1}, {3, 4}, {4, 3}, {4, 0}, {5, 6}, {5, 6}};
    bool live[7] = {0};
    CHECK(mt_dead_strip(roots, 7, edges, sizeof(edges) / sizeof(*edges), live) == MT_OK);
    CHECK(live[0] && live[1] && live[2] && !live[3] && !live[4] && live[5] && live[6]);
    CHECK(mt_dead_strip(roots, 7, NULL, 0, live) == MT_OK);
    for (size_t i = 0; i < 7; ++i) CHECK(live[i] == roots[i]);
    const MtEdge bad[] = {{0, 7}, {SIZE_MAX, 1}};
    CHECK(mt_dead_strip(roots, 7, bad, 1, live) == MT_INVALID_ARGUMENT);
    CHECK(mt_dead_strip(roots, 7, bad + 1, 1, live) == MT_INVALID_ARGUMENT);
}

static void test_compaction(void) {
    static const uint8_t source[] = {1, 2, 3, 4, 5, 6, 7, 8};
    static const uint8_t expected[] = {1, 2, 3, 0, 7, 8};
    MtAtom atoms[] = {
        {{source, 3}, 0, true}, {{source + 3, 3}, 4, false}, {{source + 6, 2}, 2, false}
    };
    const MtEdge edge = {0, 2};
    size_t offsets[3] = {0}, size = 0;
    uint8_t *out = NULL;
    CHECK(mt_compact_atoms(atoms, 3, &edge, 1, offsets, &out, &size) == MT_OK);
    CHECK(offsets[0] == 0 && offsets[1] == SIZE_MAX && offsets[2] == 4);
    CHECK(out && size == sizeof(expected) && !memcmp(out, expected, size));
    free(out);
    out = NULL;
    atoms[0].root = false;
    CHECK(mt_compact_atoms(atoms, 3, &edge, 1, offsets, &out, &size) == MT_OK);
    CHECK(!size && offsets[0] == SIZE_MAX && offsets[1] == SIZE_MAX && offsets[2] == SIZE_MAX);
    free(out);
}

static void test_maps(void) {
    const char *objects[] = {"linker", "part.o"};
    MtSection section = {"__TEXT", "__text", base + CODE, 32};
    MtSymbol symbols[] = {{"_entry", base + CODE, 32, 1, false}, {"_discarded", 0, 4, 1, true}};
    MtLinkMap map = {"result.dylib", "arm64", objects, 2, &section, 1, symbols, 2};
    char *text = NULL;
    size_t size = 0;
    CHECK(mt_link_map(&map, &text, &size) == MT_OK && text);
    if (text) {
        CHECK(size == strlen(text));
        CHECK(strstr(text, "result.dylib") && strstr(text, "arm64") && strstr(text, "part.o"));
        CHECK(strstr(text, "__TEXT") && strstr(text, "__text") && strstr(text, "_entry"));
        const char *dead = strstr(text, "Dead Stripped Symbols");
        CHECK(dead && strstr(dead, "_discarded"));
        free(text);
    }
    text = NULL;
    symbols[0].object = map.object_count;
    CHECK(mt_link_map(&map, &text, &size) == MT_INVALID_ARGUMENT);
    free(text);
    text = NULL;
    CHECK(mt_image_map(fixture(), "image.dylib", &text, &size) == MT_OK && text);
    if (text) {
        CHECK(size == strlen(text) && strstr(text, "image.dylib") && strstr(text, "arm64"));
        CHECK(strstr(text, "__TEXT") && strstr(text, "__text") && strstr(text, "_entry"));
        CHECK(strstr(text, "_private") && !strstr(text, "_dep") && !strstr(text, "debug.c"));
        CHECK(strstr(text, "0x100001000\t0x00000010\t[  1] _entry"));
        CHECK(strstr(text, "0x100001010\t0x00000010\t[  1] _private"));
        free(text);
    }
}

static void test_map_literals(void) {
    MtBytes input = fixture();
    static const char literals[] = "x\n\ty\0second";
    memcpy(image + CODE, literals, sizeof(literals));
    put32(image + SECTION + 64, 2);
    put32(image + SECTION + 52, 0);
    put64(image + SECTION + 40, sizeof(literals));
    char *map = NULL;
    size_t length = 0;
    CHECK(mt_image_map(input, "sample", &map, &length) == MT_OK);
    CHECK(map && strstr(map, "literal string: x\\n\\ty\n"));
    CHECK(map && strstr(map, "0x100001005\t0x00000007\t[  0] literal string: second\n"));
    free(map);
}

static bool number(const char *arg, uint32_t *out) {
    if (!*arg || *arg == '-') return false;
    char *end;
    errno = 0;
    unsigned long long value = strtoull(arg, &end, 0);
    if (errno || *end || value > UINT32_MAX) return false;
    *out = (uint32_t)value;
    return true;
}

static bool parse_options(int argc, char **argv, MtOptions *options, MtEdit *edits) {
    options->edits = edits;
    int i = 3;
    while (i < argc) {
        const char *arg = argv[i++];
        if (!strcmp(arg, "-x")) options->strip |= MT_STRIP_LOCAL;
        else if (!strcmp(arg, "-S")) options->strip |= MT_STRIP_DEBUG;
        else if (!strcmp(arg, "-exports")) options->strip |= MT_STRIP_EXPORTED_ONLY;
        else if (!strcmp(arg, "-uuid")) options->update_uuid = true;
        else if (!strcmp(arg, "-build")) {
            if (argc - i < 3 || !number(argv[i], &options->platform) ||
                !number(argv[i + 1], &options->minimum_os) ||
                !number(argv[i + 2], &options->sdk)) return false;
            options->update_build = true;
            i += 3;
        } else if (!strcmp(arg, "-sign")) {
            if (i == argc) return false;
            options->sign_identifier = argv[i++];
        } else {
            MtEdit *edit = edits + options->edit_count++;
            if (!strcmp(arg, "-id")) edit->kind = MT_ID;
            else if (!strcmp(arg, "-change")) edit->kind = MT_CHANGE;
            else if (!strcmp(arg, "-add_rpath")) edit->kind = MT_ADD_RPATH;
            else if (!strcmp(arg, "-delete_rpath")) edit->kind = MT_DELETE_RPATH;
            else if (!strcmp(arg, "-rpath")) edit->kind = MT_RPATH;
            else return false;
            if (edit->kind != MT_ID && edit->kind != MT_ADD_RPATH) {
                if (i == argc) return false;
                edit->from = argv[i++];
            }
            if (edit->kind != MT_DELETE_RPATH) {
                if (i == argc) return false;
                edit->to = argv[i++];
            }
        }
    }
    return true;
}

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long length = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    uint8_t *bytes = NULL;
    if (length > 0 && !fseek(f, 0, SEEK_SET)) {
        *size = (size_t)length;
        bytes = malloc(*size);
        if (bytes && fread(bytes, 1, *size, f) != *size) {
            free(bytes);
            bytes = NULL;
        }
    }
    fclose(f);
    return bytes;
}

static bool write_file(const char *path, MtBytes file) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(file.data, 1, file.size, f) == file.size;
    return !fclose(f) && ok;
}

static int run(int argc, char **argv) {
    bool map = !strcmp(argv[1], "-map");
    MtOptions options = {0};
    MtEdit *edits = calloc((size_t)argc, sizeof(*edits));
    if (!edits) return 1;
    if (argc < 3 || (map ? argc != 3 : !parse_options(argc, argv, &options, edits))) {
        fprintf(stderr, "usage: %s input output [options...] | %s -map input\n", argv[0], argv[0]);
        free(edits);
        return 2;
    }
    const char *path = map ? argv[2] : argv[1];
    size_t length = 0;
    uint8_t *input = read_file(path, &length);
    bool ok = false;
    if (!input) {
        fprintf(stderr, "cannot read %s\n", path);
    } else if (map) {
        size_t size = 0;
        char *text = NULL;
        MtStatus status = mt_image_map((MtBytes){input, length}, path, &text, &size);
        if (status == MT_OK) ok = fwrite(text, 1, size, stdout) == size;
        else fprintf(stderr, "map: %s\n", mt_status_string(status));
        free(text);
    } else {
        MtReport report = {0};
        size_t size = 0;
        uint8_t *out = NULL;
        if (success(mt_rewrite((MtBytes){input, length}, &options, &out, &size, &report))) {
            ok = write_file(argv[2], (MtBytes){out, size});
            if (!ok) fprintf(stderr, "cannot write %s\n", argv[2]);
            else printf("commands %zu -> %zu, symbols %zu -> %zu, %s, %zu bytes\n",
                        report.commands_before, report.commands_after, report.symbols_before,
                        report.symbols_after, report.signed_output ? "signed" : "unsigned", size);
        }
        free(out);
    }
    free(input);
    free(edits);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc > 1) return run(argc, argv);
    test_edits();
    test_multiple_builds();
    test_insert_commands(false);
    test_insert_commands(true);
    test_strip(MT_STRIP_DEBUG);
    test_strip(MT_STRIP_LOCAL);
    test_strip(MT_STRIP_EXPORTED_ONLY);
    test_shared_strings();
    test_required_import(UINT32_C(0x80000000));
    test_required_import(UINT32_C(0xc0000000));
    test_signing();
    test_failures();
    test_dead_strip();
    test_compaction();
    test_maps();
    test_map_literals();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
