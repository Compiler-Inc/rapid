#include "../linker/macho_archive.h"

#include <limits.h>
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

static bool success(MaStatus status, const char *action) {
    if (status == MA_OK) return true;
    fprintf(stderr, "%s: %s\n", action, ma_status_string(status));
    return false;
}

static bool same(const char *a, const char *b) {
    return a && b && !strcmp(a, b);
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (i * 8));
}

static const MaArch arm = {MA_CPU_ARM64, MA_ARM64_ALL};
static const MaArch enhanced = {MA_CPU_ARM64, MA_ARM64E};
static const MaArch capable = {MA_CPU_ARM64, UINT32_C(0x80000000) | MA_ARM64E};
static const MaArch other = {MA_CPU_X86_64, MA_X86_64_ALL};
static const char long_name[] = "a-very-long-object-name-with-spaces and suffix.o";

/* One text section and four nlist_64 records. Only the external section
 * definition and the external absolute symbol belong in the archive index. */
enum {
    SEGMENT = 32, SECTION = SEGMENT + 72, SYMTAB = SECTION + 80,
    CODE = SYMTAB + 24, SYMBOLS = CODE + 8, STRINGS = SYMBOLS + 4 * 16,
    OBJECT_SIZE = STRINGS + 30
};

static MaBytes object(uint8_t *p, MaArch arch, bool second) {
    static const char names[][30] = {
        "\0_local\0_zulu\0_data\0_required", "\0_local\0_beta\0_able\0_required"
    };
    memset(p, 0, OBJECT_SIZE);
    put32(p, UINT32_C(0xfeedfacf));
    put32(p + 4, arch.cpu_type);
    put32(p + 8, arch.cpu_subtype);
    put32(p + 12, 1);
    put32(p + 16, 2);
    put32(p + 20, CODE - SEGMENT);

    put32(p + SEGMENT, 0x19);
    put32(p + SEGMENT + 4, SYMTAB - SEGMENT);
    put32(p + SEGMENT + 32, 8);
    put32(p + SEGMENT + 40, CODE);
    put32(p + SEGMENT + 48, 8);
    put32(p + SEGMENT + 56, 7);
    put32(p + SEGMENT + 60, 7);
    put32(p + SEGMENT + 64, 1);
    memcpy(p + SECTION, "__text", 6);
    memcpy(p + SECTION + 16, "__TEXT", 6);
    put32(p + SECTION + 40, 8);
    put32(p + SECTION + 48, CODE);
    put32(p + SECTION + 52, 2);
    put32(p + SECTION + 64, UINT32_C(0x80000400));
    put32(p + SYMTAB, 2);
    put32(p + SYMTAB + 4, 24);
    put32(p + SYMTAB + 8, SYMBOLS);
    put32(p + SYMTAB + 12, 4);
    put32(p + SYMTAB + 16, STRINGS);
    put32(p + SYMTAB + 20, OBJECT_SIZE - STRINGS);
    put32(p + CODE, arch.cpu_type == MA_CPU_ARM64 ? UINT32_C(0xd65f03c0) : 0xc3);

    uint8_t *n = p + SYMBOLS;
    put32(n, 1);
    n[4] = 0x0e;
    n[5] = 1;
    put32(n + 16, 8);
    n[20] = 0x0f;
    n[21] = 1;
    put32(n + 32, 14);
    n[36] = 0x03;
    put32(n + 40, 123);
    put32(n + 48, 20);
    n[52] = 0x01;
    memcpy(p + STRINGS, names[second], sizeof(names[0]));
    return (MaBytes){p, OBJECT_SIZE};
}

static void check_archive(MaBytes file, MaIndexKind kind, const MaMember input[2]) {
    MaArchive *a = NULL;
    CHECK(file.size >= 8 && !memcmp(file.data, "!<arch>\n", 8));
    CHECK(success(ma_archive_open(file, &a), "open archive"));
    if (!a) return;
    CHECK(ma_archive_index_kind(a) == kind);
    CHECK(ma_archive_count(a) == 2);
    CHECK(ma_archive_symbol_count(a) == 4);
    CHECK(!ma_archive_member(a, 2));
    CHECK(!ma_archive_lookup(a, "_local"));
    CHECK(!ma_archive_lookup(a, "_required"));
    CHECK(!ma_archive_lookup(a, "_missing"));
    for (size_t i = 0; i < 2; ++i) {
        const MaMember *m = ma_archive_member(a, i);
        CHECK(m && same(m->name, input[i].name));
        if (!m) continue;
        CHECK(m->header_offset % 8 == 0 && m->header_offset <= file.size - 60);
        CHECK((size_t)(m->bytes.data - file.data) % 8 == 0);
        if (i == 1) CHECK(!memcmp(file.data + m->header_offset, "#1/", 3));
        CHECK(m->bytes.size >= OBJECT_SIZE && m->bytes.size <= OBJECT_SIZE + 7);
        CHECK(m->bytes.size >= OBJECT_SIZE && !memcmp(m->bytes.data, input[i].bytes.data, OBJECT_SIZE));
        for (size_t j = OBJECT_SIZE; j < m->bytes.size; ++j) CHECK(m->bytes.data[j] == '\n');
        CHECK(ma_archive_lookup(a, i ? "_beta" : "_zulu") == m);
        CHECK(ma_archive_lookup(a, i ? "_able" : "_data") == m);
    }
    static const char *const sorted[] = {"_able", "_beta", "_data", "_zulu"};
    static const char *const unsorted[] = {"_zulu", "_data", "_beta", "_able"};
    for (size_t i = 0; i < 4; ++i) {
        size_t owner = SIZE_MAX;
        const char *name = ma_archive_symbol(a, i, &owner);
        CHECK(name && owner < 2 && ma_archive_lookup(a, name) == ma_archive_member(a, owner));
        if (kind == MA_INDEX_SORTED || kind == MA_INDEX_SORTED64) CHECK(same(name, sorted[i]));
        if (kind == MA_INDEX_UNSORTED || kind == MA_INDEX_UNSORTED64) CHECK(same(name, unsorted[i]));
    }
    ma_archive_free(a);
}

static void test_archives(void) {
    static const MaIndexKind kinds[] = {
        MA_INDEX_NONE, MA_INDEX_UNSORTED, MA_INDEX_SORTED64, MA_INDEX_UNSORTED64, MA_INDEX_SORTED
    };
    uint8_t first[OBJECT_SIZE], second[OBJECT_SIZE];
    MaMember members[] = {{"a.o", object(first, arm, false), 99},
                          {long_name, object(second, arm, true), 42}};
    size_t count = sizeof(kinds) / sizeof(*kinds);
    for (size_t i = 0; i < count; ++i) {
        uint8_t *file = NULL, *updated = NULL;
        size_t size = 0, next_size = 0;
        CHECK(success(ma_archive_build(members, 2, kinds[i], &file, &size), "build archive"));
        if (!file) continue;
        check_archive((MaBytes){file, size}, kinds[i], members);
        MaIndexKind next = kinds[(i + 1) % count];
        CHECK(success(ma_archive_reindex((MaBytes){file, size}, next, &updated, &next_size),
                      "reindex archive"));
        free(file);
        if (updated) check_archive((MaBytes){updated, next_size}, next, members);
        free(updated);
    }
}

static void reject_archive(MaBytes bytes) {
    MaArchive *archive = NULL;
    CHECK(ma_archive_open(bytes, &archive) != MA_OK);
    if (archive) ma_archive_free(archive);
}

/* An independently encoded short name exercises the non-extended form. */
static void test_short_name(void) {
    uint8_t file[8 + 60 + OBJECT_SIZE];
    memset(file, ' ', 68);
    memcpy(file, "!<arch>\nitem.o/", 15);
    char decimal[32];
    snprintf(decimal, sizeof(decimal), "%u", (unsigned)OBJECT_SIZE);
    memcpy(file + 56, decimal, strlen(decimal));
    memcpy(file + 66, "\x60\n", 2);
    object(file + 68, arm, false);
    MaArchive *a = NULL;
    CHECK(ma_archive_open((MaBytes){file, sizeof(file)}, &a) == MA_OK);
    if (a) {
        const MaMember *m = ma_archive_lookup(a, "_zulu");
        CHECK(m && same(m->name, "item.o") && m->header_offset == 8);
        CHECK(!ma_archive_lookup(a, "_required"));
        ma_archive_free(a);
    }
}

static void test_reindex_and_errors(void) {
    uint8_t obj[OBJECT_SIZE];
    MaMember member = {long_name, object(obj, arm, false), 0};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(ma_archive_build(&member, 1, MA_INDEX_SORTED, &file, &size) == MA_OK);
    if (!file) return;
    MaArchive *archive = NULL;
    CHECK(ma_archive_open((MaBytes){file, size}, &archive) == MA_OK);
    const MaMember *m = archive ? ma_archive_member(archive, 0) : NULL;
    if (m && m->bytes.size >= OBJECT_SIZE) {
        size_t header = m->header_offset, data = (size_t)(m->bytes.data - file);
        ma_archive_free(archive);
        archive = NULL;
        reject_archive((MaBytes){file, data + OBJECT_SIZE - 1});
        file[header + 58] = '!';
        reject_archive((MaBytes){file, size});
        file[header + 58] = 0x60;
        uint8_t original = file[header + 48];
        file[header + 48] = 'x';
        reject_archive((MaBytes){file, size});
        file[header + 48] = original;

        /* Keep the old index in place but rename an actual definition. */
        memcpy(file + data + STRINGS + 8, "_next", 5);
        uint8_t *fresh = NULL;
        size_t length = 0;
        CHECK(ma_archive_reindex((MaBytes){file, size}, MA_INDEX_UNSORTED64,
                                 &fresh, &length) == MA_OK);
        if (fresh) {
            CHECK(ma_archive_open((MaBytes){fresh, length}, &archive) == MA_OK);
            if (archive) {
                CHECK(ma_archive_lookup(archive, "_next"));
                CHECK(!ma_archive_lookup(archive, "_zulu"));
                ma_archive_free(archive);
                archive = NULL;
            }
            free(fresh);
        }
        /* The first field after the index member name is the ranlib byte count. */
        size_t toc = 8 + 60;
        if (!memcmp(file + 8, "#1/", 3)) {
            char n[14] = {0};
            memcpy(n, file + 11, 13);
            toc += (size_t)strtoul(n, NULL, 10);
        }
        if (toc <= size - 4) {
            put32(file + toc, UINT32_MAX);
            reject_archive((MaBytes){file, size});
        }
    } else {
        CHECK(m && m->bytes.size >= OBJECT_SIZE);
    }
    if (archive) ma_archive_free(archive);
    file[0] = '?';
    reject_archive((MaBytes){file, size});
    free(file);
    const char bad_name[] = "!<arch>\n#1/99           0           0     0     100644  2         \x60\nxy";
    reject_archive((MaBytes){(const uint8_t *)bad_name, sizeof(bad_name) - 1});
    /* Match the native index for external symbols with section attributes. */
    member.bytes = object(obj, arm, false);
    put32(obj + SECTION + 64, UINT32_C(0x4000000b));
    file = NULL;
    CHECK(ma_archive_build(&member, 1, MA_INDEX_SORTED, &file, &size) == MA_OK);
    if (file) {
        CHECK(ma_archive_open((MaBytes){file, size}, &archive) == MA_OK);
        CHECK(ma_archive_lookup(archive, "_zulu") != NULL);
        ma_archive_free(archive);
        free(file);
    }
    obj[SYMBOLS + 21] = 2;
    CHECK(ma_archive_build(&member, 1, MA_INDEX_SORTED, &file, &size) == MA_BAD_OBJECT);
    CHECK(!file && !size);
    const size_t invalid[] = {SEGMENT + 4, SYMTAB + 8, SYMTAB + 12, SYMBOLS + 16};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        member.bytes = object(obj, arm, false);
        put32(obj + invalid[i], i ? UINT32_MAX : 0);
        file = NULL;
        CHECK(ma_archive_build(&member, 1, MA_INDEX_SORTED, &file, &size) != MA_OK);
        free(file);
    }
}

static void test_fat(bool wide) {
    uint8_t objects[3][OBJECT_SIZE];
    MaSlice inputs[] = {
        {arm, object(objects[0], arm, false), 3, 0},
        {capable, object(objects[1], capable, true), 12, 0},
        {other, object(objects[2], other, false), 6, 0}
    };
    uint8_t *file = NULL;
    size_t size = 0, count = 0;
    bool is64 = !wide;
    CHECK(ma_fat_build(inputs, 3, wide, &file, &size) == MA_OK);
    if (!file) return;
    MaBytes bytes = {file, size};
    CHECK(!memcmp(file, wide ? "\xca\xfe\xba\xbf" : "\xca\xfe\xba\xbe", 4));
    CHECK(ma_fat_count(bytes, &count, &is64) == MA_OK && is64 == wide && count == 3);
    MaSlice found = {0};
    for (size_t i = 0; i < 3; ++i) {
        CHECK(ma_fat_slice(bytes, i, &found) == MA_OK);
        CHECK(found.arch.cpu_type == inputs[i].arch.cpu_type);
        CHECK(found.arch.cpu_subtype == inputs[i].arch.cpu_subtype);
        CHECK(found.align_log2 == inputs[i].align_log2);
        CHECK(found.offset % (UINT64_C(1) << inputs[i].align_log2) == 0);
        CHECK(found.bytes.size == OBJECT_SIZE && !memcmp(found.bytes.data, objects[i], OBJECT_SIZE));
    }
    CHECK(ma_fat_slice(bytes, 3, &found) == MA_NO_MATCH);
    CHECK(ma_fat_select(bytes, enhanced, true, &found) == MA_OK &&
          found.arch.cpu_subtype == capable.cpu_subtype);
    CHECK(ma_fat_select(bytes, enhanced, false, &found) == MA_OK &&
          found.arch.cpu_subtype == capable.cpu_subtype);
    CHECK(ma_fat_select(bytes, arm, true, &found) == MA_OK && found.arch.cpu_subtype == 0);
    CHECK(ma_fat_select(bytes, other, false, &found) == MA_OK &&
          found.arch.cpu_type == MA_CPU_X86_64);
    CHECK(ma_fat_count((MaBytes){file, size - 1}, &count, NULL) == MA_BAD_FAT);
    size_t stride = wide ? 32 : 20;
    memcpy(file + 8 + 2 * stride + 8, file + 8 + stride + 8, wide ? 8 : 4);
    CHECK(ma_fat_count(bytes, &count, NULL) == MA_BAD_FAT);
    memset(file + 4, 0xff, 4);
    CHECK(ma_fat_count(bytes, &count, NULL) == MA_BAD_FAT);
    free(file);

    for (size_t i = 0; i < 2; ++i) {
        file = NULL;
        CHECK(ma_fat_build(&inputs[i], 1, wide, &file, &size) == MA_OK);
        if (!file) continue;
        bytes = (MaBytes){file, size};
        MaArch missing = i ? arm : enhanced;
        CHECK(ma_fat_select(bytes, missing, false, &found) == MA_NO_MATCH);
        CHECK(ma_fat_select(bytes, missing, true, &found) == (i ? MA_NO_MATCH : MA_OK));
        CHECK(ma_fat_select(bytes, other, true, &found) == MA_NO_MATCH);
        free(file);
    }
    inputs[0].arch = enhanced;
    inputs[0].bytes = object(objects[0], enhanced, false);
    file = NULL;
    CHECK(ma_fat_build(inputs, 2, wide, &file, &size) == MA_DUPLICATE);
    free(file);
}

static void test_fat_archive(void) {
    MaArch arch = {0};
    CHECK(ma_arch_from_name("arm64e", &arch) == MA_OK && arch.cpu_type == MA_CPU_ARM64 &&
          arch.cpu_subtype == MA_ARM64E);
    CHECK(ma_arch_from_name("unknown", &arch) != MA_OK);
    uint8_t obj[OBJECT_SIZE], *archive = NULL, *fat = NULL;
    MaMember member = {"item.o", object(obj, arm, false), 0};
    size_t length = 0, size = 0;
    CHECK(ma_archive_build(&member, 1, MA_INDEX_SORTED, &archive, &length) == MA_OK);
    if (!archive) return;
    MaSlice slice = {arm, {archive, length}, 3, 0};
    CHECK(ma_fat_build(&slice, 1, false, &fat, &size) == MA_OK);
    free(archive);
    if (!fat) return;
    MaArchive *a = NULL;
    CHECK(ma_archive_open_arch((MaBytes){fat, size}, enhanced, false, &a) == MA_NO_MATCH);
    if (a) ma_archive_free(a);
    a = NULL;
    CHECK(ma_archive_open_arch((MaBytes){fat, size}, enhanced, true, &a) == MA_OK);
    if (a) {
        CHECK(ma_archive_lookup(a, "_zulu"));
        ma_archive_free(a);
    }
    free(fat);
}

static void test_duplicate_definitions(void) {
    uint8_t x[OBJECT_SIZE], y[OBJECT_SIZE];
    MaMember members[] = {{"first.o", object(x, arm, false), 0},
                          {"second.o", object(y, arm, true), 0}};
    memcpy(y + STRINGS + 8, "_zulu", 5);
    y[SYMBOLS + 36] = 0x0b; /* N_INDR | N_EXT, alias _able refers to _zulu. */
    put32(y + SYMBOLS + 40, 8);
    const MaIndexKind kinds[] = {MA_INDEX_NONE, MA_INDEX_SORTED, MA_INDEX_UNSORTED64};
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i) {
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(ma_archive_build(members, 2, kinds[i], &file, &size) == MA_OK);
        if (!file) continue;
        MaArchive *a = NULL;
        CHECK(ma_archive_open((MaBytes){file, size}, &a) == MA_OK);
        if (a) {
            const MaMember *first = ma_archive_lookup(a, "_zulu");
            const MaMember *alias = ma_archive_lookup(a, "_able");
            if (kinds[i] == MA_INDEX_SORTED) CHECK(ma_archive_index_kind(a) == MA_INDEX_UNSORTED);
            CHECK(first && same(first->name, "first.o"));
            CHECK(alias && same(alias->name, "second.o"));
            ma_archive_free(a);
        }
        free(file);
    }
    MaMember bad[] = {{NULL, members[0].bytes, 0}, {"", members[0].bytes, 0},
                      {"bad\nname", members[0].bytes, 0}, {"__.SYMDEF", members[0].bytes, 0},
                      {"missing.o", {NULL, 1}, 0}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(ma_archive_build(&bad[i], 1, MA_INDEX_SORTED, &file, &size) == MA_INVALID_ARGUMENT);
        free(file);
    }
}

static void test_fat_reindex(bool wide) {
    uint8_t objects[2][OBJECT_SIZE], *archives[2] = {NULL, NULL};
    MaSlice slices[] = {{capable, {0}, 3, 0}, {other, {0}, 12, 0}};
    for (size_t i = 0; i < 2; ++i) {
        MaMember m = {"item.o", object(objects[i], slices[i].arch, i != 0), 0};
        MaIndexKind kind = i ? MA_INDEX_UNSORTED64 : MA_INDEX_NONE;
        CHECK(ma_archive_build(&m, 1, kind, &archives[i], &slices[i].bytes.size) == MA_OK);
        slices[i].bytes.data = archives[i];
    }
    uint8_t *fat = NULL, *updated = NULL;
    size_t size = 0, length = 0;
    CHECK(ma_fat_build(slices, 2, wide, &fat, &size) == MA_OK);
    free(archives[0]);
    free(archives[1]);
    if (!fat) return;

    /* The outer offset width and the inner ranlib width are independent. */
    MaIndexKind kind = wide ? MA_INDEX_SORTED : MA_INDEX_SORTED64;
    CHECK(success(ma_archive_reindex((MaBytes){fat, size}, kind, &updated, &length),
                  "reindex universal archive"));
    if (updated) {
        MaBytes output = {updated, length};
        size_t count = 0;
        bool is64 = !wide;
        CHECK(ma_fat_count(output, &count, &is64) == MA_OK && is64 == wide && count == 2);
        for (size_t i = 0; i < 2; ++i) {
            MaArch arch = i ? other : enhanced;
            MaSlice found;
            CHECK(ma_fat_select(output, arch, false, &found) == MA_OK &&
                  found.arch.cpu_subtype == slices[i].arch.cpu_subtype &&
                  found.align_log2 == slices[i].align_log2);
            MaArchive *a = NULL;
            CHECK(ma_archive_open_arch(output, arch, false, &a) == MA_OK);
            if (a) {
                CHECK(ma_archive_index_kind(a) == kind && ma_archive_count(a) == 1);
                CHECK(ma_archive_lookup(a, i ? "_beta" : "_zulu"));
                CHECK(!ma_archive_lookup(a, i ? "_zulu" : "_beta"));
                ma_archive_free(a);
            }
        }
        MaArchive *absent = NULL;
        CHECK(ma_archive_open_arch(output, arm, true, &absent) == MA_NO_MATCH);
        if (absent) ma_archive_free(absent);
        free(updated);
    }

    /* A bad later slice must not yield a partially reindexed file. */
    MaSlice last;
    if (ma_fat_slice((MaBytes){fat, size}, 1, &last) == MA_OK) {
        fat[last.offset] = '?';
        updated = NULL;
        length = 0;
        CHECK(ma_archive_reindex((MaBytes){fat, size}, kind, &updated, &length) != MA_OK);
        CHECK(!updated && !length);
        free(updated);
    }
    free(fat);
}

static void test_plist(void) {
    static const char xml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>XCFrameworkFormatVersion</key><string>1.0</string>\n"
        "<key>AvailableLibraries</key><array>\n"
        "<dict><key>LibraryIdentifier</key><string>ios-arm64</string>"
        "<key>LibraryPath</key><string>libShapes.a</string>"
        "<key>HeadersPath</key><string>Headers</string>"
        "<key>SupportedArchitectures</key><array><string>arm64</string></array>"
        "<key>SupportedPlatform</key><string>ios</string></dict>\n"
        "<!-- Same platform, different environment. -->\n"
        "<dict><key>SupportedPlatformVariant</key><string>simulator</string>"
        "<key>SupportedArchitectures</key><array><string>arm64</string>"
        "<string>x86_64</string></array>"
        "<key>SupportedPlatform</key><string>ios</string>"
        "<key>LibraryIdentifier</key><string>ios-arm64_x86_64-simulator</string>"
        "<key>LibraryPath</key><string>Shapes.framework</string>"
        "<key>BinaryPath</key><string>Shapes.framework/Shapes</string>"
        "</dict></array></dict></plist>";
    MaBytes bytes = {(const uint8_t *)xml, sizeof(xml) - 1};
    MaLibrary lib = {0};
    CHECK(ma_xcframework_find(bytes, "ios", NULL, "arm64", &lib) == MA_OK);
    CHECK(same(lib.identifier, "ios-arm64") && same(lib.library_path, "libShapes.a"));
    CHECK(same(lib.headers_path, "Headers"));
    ma_library_free(&lib);
    CHECK(ma_xcframework_find(bytes, "ios", "simulator", "arm64", &lib) == MA_OK);
    CHECK(same(lib.identifier, "ios-arm64_x86_64-simulator"));
    CHECK(same(lib.library_path, "Shapes.framework"));
    CHECK(same(lib.binary_path, "Shapes.framework/Shapes"));
    ma_library_free(&lib);
    CHECK(ma_xcframework_find(bytes, "ios", "simulator", "x86_64", &lib) == MA_OK);
    ma_library_free(&lib);
    CHECK(ma_xcframework_find(bytes, "ios", "", "x86_64", &lib) == MA_NO_MATCH);
    CHECK(ma_xcframework_find(bytes, "ios", "simulator", "arm64e", &lib) == MA_NO_MATCH);
    CHECK(ma_xcframework_find(bytes, "macos", NULL, "arm64", &lib) == MA_NO_MATCH);
    bytes.size -= 9;
    CHECK(ma_xcframework_find(bytes, "ios", NULL, "arm64", &lib) == MA_BAD_PLIST);
    ma_library_free(&lib);

    /* Two slices share one path. The first identifier uses UTF-16BE. */
    static const uint8_t binary[] =
        "bplist00" "\xd1\x01\x02" "\x5f\x10\x12" "AvailableLibraries" "\xa2\x03\x0d"
        "\xd4\x04\x05\x06\x07\x08\x09\x0a\x0b" "\x5f\x10\x11" "LibraryIdentifier"
        "\x5b" "LibraryPath" "\x5f\x10\x11" "SupportedPlatform"
        "\x5f\x10\x16" "SupportedArchitectures"
        "\x67\x00\x73\x00\x6c\x00\x69\x00\x63\x00\x65\x00\x2d\x03\xb1" "\x57" "lib/a.a"
        "\x53" "ios" "\xa1\x0c" "\x55" "arm64"
        "\xd5\x04\x05\x06\x07\x0e\x0f\x09\x0a\x0b\x10"
        "\x5f\x10\x18" "SupportedPlatformVariant" "\x57" "slice-b" "\x59" "simulator"
        "\x08\x0b\x20\x23\x2c\x40\x4c\x60\x79\x88\x90\x94\x96\x9c\xa7\xc2\xca"
        "\x00\x00\x00\x00\x00\x00\x01\x01\x00\x00\x00\x00\x00\x00\x00\x11"
        "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xd4";
    uint8_t copy[sizeof(binary) - 1];
    memcpy(copy, binary, sizeof(copy));
    bytes = (MaBytes){copy, sizeof(copy)};
    CHECK(ma_xcframework_find(bytes, "ios", "", "arm64", &lib) == MA_OK);
    CHECK(same(lib.identifier, "slice-\xce\xb1") && same(lib.library_path, "lib/a.a"));
    CHECK(!lib.headers_path && !lib.binary_path);
    ma_library_free(&lib);
    CHECK(ma_xcframework_find(bytes, "ios", "simulator", "arm64", &lib) == MA_OK);
    CHECK(same(lib.identifier, "slice-b"));
    ma_library_free(&lib);

    enum { ROOT_VALUE = 10, FIRST_REF = 33, SECOND_REF = 34, PATH_START = 137 };
    copy[SECOND_REF] = copy[FIRST_REF];
    CHECK(ma_xcframework_find(bytes, "ios", NULL, "arm64", &lib) == MA_DUPLICATE);
    copy[SECOND_REF] = 0xff;
    CHECK(ma_xcframework_find(bytes, "ios", NULL, "arm64", &lib) == MA_BAD_PLIST);
    copy[SECOND_REF] = binary[SECOND_REF];
    copy[ROOT_VALUE] = 0; /* Reference cycle. */
    CHECK(ma_xcframework_find(bytes, "ios", NULL, "arm64", &lib) == MA_BAD_PLIST);
    copy[ROOT_VALUE] = binary[ROOT_VALUE];
    memcpy(copy + PATH_START, "../b", 4);
    CHECK(ma_xcframework_find(bytes, "ios", NULL, "arm64", &lib) == MA_BAD_PLIST);
    ma_library_free(&lib);
}

static MaBytes read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    long length = -1;
    uint8_t *data = NULL;
    if (file) {
        if (!fseek(file, 0, SEEK_END)) length = ftell(file);
#if LONG_MAX > SIZE_MAX
        if (length > (long)SIZE_MAX) length = -1;
#endif
        if (length > 0 && !fseek(file, 0, SEEK_SET))
            data = malloc((size_t)length);
        if (data && fread(data, 1, (size_t)length, file) != (size_t)length) {
            free(data);
            data = NULL;
        }
        fclose(file);
    }
    if (!data) fprintf(stderr, "cannot read %s\n", path);
    return (MaBytes){data, data ? (size_t)length : 0};
}

static bool write_file(const char *path, MaBytes bytes) {
    FILE *file = fopen(path, "wb");
    bool ok = file && fwrite(bytes.data, 1, bytes.size, file) == bytes.size;
    if (file && fclose(file)) ok = false;
    if (!ok) fprintf(stderr, "cannot write %s\n", path);
    return ok;
}

static bool index_kind(const char *arg, MaIndexKind *kind) {
    if (same(arg, "none")) *kind = MA_INDEX_NONE;
    else if (same(arg, "sorted")) *kind = MA_INDEX_SORTED;
    else if (same(arg, "unsorted")) *kind = MA_INDEX_UNSORTED;
    else if (same(arg, "sorted64")) *kind = MA_INDEX_SORTED64;
    else if (same(arg, "unsorted64")) *kind = MA_INDEX_UNSORTED64;
    else return false;
    return true;
}

static bool archive_files(MaIndexKind kind, const char *path, size_t count, char **names) {
    MaMember *members = calloc(count, sizeof(*members));
    if (!members) return false;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const char *tail = strrchr(names[i], '/');
        members[i].name = tail ? tail + 1 : names[i];
        members[i].bytes = read_file(names[i]);
        if (!members[i].bytes.data) {
            ok = false;
            break;
        }
    }
    uint8_t *out = NULL;
    size_t size = 0;
    if (ok) ok = success(ma_archive_build(members, count, kind, &out, &size), "archive");
    if (ok) ok = write_file(path, (MaBytes){out, size});
    free(out);
    for (size_t i = 0; i < count; ++i) free((void *)members[i].bytes.data);
    free(members);
    return ok;
}

static bool reindex_file(MaIndexKind kind, const char *path, const char *source) {
    MaBytes input = read_file(source);
    if (!input.data) return false;
    uint8_t *out = NULL;
    size_t size = 0;
    bool ok = success(ma_archive_reindex(input, kind, &out, &size), "reindex");
    if (ok) ok = write_file(path, (MaBytes){out, size});
    free(out);
    free((void *)input.data);
    return ok;
}

static bool inspect_file(const char *path, int count, char **symbols) {
    MaBytes input = read_file(path);
    if (!input.data) return false;
    MaArchive *a = NULL;
    bool ok = success(ma_archive_open(input, &a), "inspect");
    if (ok) {
        printf("%zu members, %zu symbols, index %d\n", ma_archive_count(a),
               ma_archive_symbol_count(a), (int)ma_archive_index_kind(a));
        for (size_t i = 0; i < ma_archive_count(a); ++i) {
            const MaMember *m = ma_archive_member(a, i);
            if (m) printf("%zu %zu %s\n", m->header_offset, m->bytes.size, m->name);
            else ok = false;
        }
        for (int i = 0; i < count; ++i) {
            const MaMember *m = ma_archive_lookup(a, symbols[i]);
            if (m) printf("%s -> %s\n", symbols[i], m->name);
            else {
                fprintf(stderr, "missing symbol %s\n", symbols[i]);
                ok = false;
            }
        }
        ma_archive_free(a);
    }
    free((void *)input.data);
    return ok;
}

/* A thin header records capability bits that are absent from the short
 * architecture name. Retain them in the universal file's slice table. */
static bool read_arch(const char *name, MaBytes input, MaArch *arch) {
    if (!success(ma_arch_from_name(name, arch), name)) return false;
    MaArchive *a = NULL;
    if (input.size >= 8 && !memcmp(input.data, "!<arch>\n", 8) &&
        ma_archive_open(input, &a) == MA_OK) {
        const MaMember *first = ma_archive_member(a, 0);
        if (first) input = first->bytes;
    }
    bool ok = true;
    if (input.size >= 32 && get32(input.data) == UINT32_C(0xfeedfacf)) {
        uint32_t cpu = get32(input.data + 4), subtype = get32(input.data + 8);
        if (cpu != arch->cpu_type || (subtype & UINT32_C(0x00ffffff)) != arch->cpu_subtype) {
            fprintf(stderr, "input architecture does not match %s\n", name);
            ok = false;
        } else {
            arch->cpu_subtype = subtype;
        }
    }
    if (a) ma_archive_free(a);
    return ok;
}

static bool fat_files(bool wide, const char *path, size_t count, char **args) {
    MaSlice *slices = calloc(count, sizeof(*slices));
    if (!slices) return false;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        slices[i].align_log2 = 3;
        slices[i].bytes = read_file(args[2 * i + 1]);
        if (!slices[i].bytes.data || !read_arch(args[2 * i], slices[i].bytes, &slices[i].arch)) {
            ok = false;
            break;
        }
    }
    uint8_t *out = NULL;
    size_t size = 0;
    if (ok) ok = success(ma_fat_build(slices, count, wide, &out, &size), "fat");
    if (ok) ok = write_file(path, (MaBytes){out, size});
    free(out);
    for (size_t i = 0; i < count; ++i) free((void *)slices[i].bytes.data);
    free(slices);
    return ok;
}

static bool extract_file(const char *name, const char *path, const char *source) {
    MaArch arch;
    if (!success(ma_arch_from_name(name, &arch), name)) return false;
    MaBytes input = read_file(source);
    if (!input.data) return false;
    MaSlice slice;
    bool ok = success(ma_fat_select(input, arch, false, &slice), "extract");
    if (ok) ok = write_file(path, slice.bytes);
    free((void *)input.data);
    return ok;
}

static bool find_library(const char *path, const char *platform, const char *variant,
                         const char *arch) {
    MaBytes input = read_file(path);
    if (!input.data) return false;
    MaLibrary lib = {0};
    if (same(variant, "-")) variant = NULL;
    bool ok = success(ma_xcframework_find(input, platform, variant, arch, &lib), "plist");
    if (ok) {
        printf("identifier=%s library=%s headers=%s binary=%s\n", lib.identifier,
               lib.library_path, lib.headers_path ? lib.headers_path : "-",
               lib.binary_path ? lib.binary_path : "-");
        ma_library_free(&lib);
    }
    free((void *)input.data);
    return ok;
}

int main(int argc, char **argv) {
    if (argc == 1) {
        test_archives();
        test_short_name();
        test_reindex_and_errors();
        test_fat(false);
        test_fat(true);
        test_fat_archive();
        test_fat_reindex(false);
        test_fat_reindex(true);
        test_duplicate_definitions();
        test_plist();
        printf("%u checks, %u failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    MaIndexKind kind;
    if (same(argv[1], "archive") && argc >= 5 && index_kind(argv[2], &kind))
        return !archive_files(kind, argv[3], (size_t)argc - 4, argv + 4);
    if (same(argv[1], "reindex") && argc == 5 && index_kind(argv[2], &kind))
        return !reindex_file(kind, argv[3], argv[4]);
    if (same(argv[1], "inspect") && argc >= 3)
        return !inspect_file(argv[2], argc - 3, argv + 3);
    if (same(argv[1], "fat") && argc >= 6 && !(argc % 2) &&
        (same(argv[2], "32") || same(argv[2], "64")))
        return !fat_files(same(argv[2], "64"), argv[3], ((size_t)argc - 4) / 2, argv + 4);
    if (same(argv[1], "extract") && argc == 5)
        return !extract_file(argv[2], argv[3], argv[4]);
    if (same(argv[1], "plist") && argc == 6)
        return !find_library(argv[2], argv[3], argv[4], argv[5]);
    fprintf(stderr, "usage: %s [archive KIND OUT IN... | reindex KIND OUT IN | "
                    "inspect ARCHIVE [SYM...] | fat 32|64 OUT ARCH IN ... | "
                    "extract ARCH OUT FAT | plist PATH PLATFORM VARIANT_OR_DASH ARCH]\n", argv[0]);
    return 2;
}
