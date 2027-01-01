#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../tools/dsym_emit.h"

#include <errno.h>
#include <fcntl.h>
#include <mach-o/stab.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned checks, failures;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static const char *const files[] = {"Main.swift", "Answer.swift"};
static const char *const names[] = {"_main", "_answer"};
static const char *const locals[] = {"seed", "result"};
static const char *const paths[] = {"main.o", "answer.o"};
static const DebugType integer = {
    .kind = DEBUG_BASE, .name = "Int32", .byte_size = 4, .encoding = DEBUG_SIGNED
};
typedef struct Unit {
    DebugFunction fn;
    DebugVariable local;
    DebugLine rows[2];
} Unit;

static DebugUnit prepare(Unit *u, unsigned which, uint64_t start) {
    uint32_t line = which ? 20 : 10;
    u->local = (DebugVariable){locals[which], 1, 0, line, false, DEBUG_REGISTER, 0};
    u->rows[0] = (DebugLine){start, 0, line, 1, 0};
    u->rows[1] = (DebugLine){start + 4, 0, line + 1, 1, 0};
    u->fn = (DebugFunction){
        .name = names[which] + 1, .linkage_name = names[which],
        .offset = start, .size = 8, .line = line, .return_type = 1,
        .variables = &u->local, .variable_count = 1, .lines = u->rows, .line_count = 2
    };
    return (DebugUnit){"/src", "debug fixture", files + which, 1, &integer, 1, &u->fn, 1, NULL};
}

static bool emit_object(unsigned which, bool prefix) {
    Unit u;
    DebugUnit unit = prepare(&u, which, 0);
    MeBuilder m;
    me_init(&m);
    if (prefix) me_emit_u64(&m, me_sec(&m, "__TEXT", "__const", 3, 0), 42);
    int text = me_sec(&m, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    me_def_here(&m, names[which], text, true, false, false);
    if (which) {
        me_emit_u32(&m, text, me_add_w_imm(0, 0, 2));
        me_emit_u32(&m, text, 0xd65f03c0);
    } else {
        me_emit_u32(&m, text, me_movz_w(0, 40));
        me_emit_b(&m, text, "_answer");
    }
    bool ok = me_ok(&m) && debug_info_emit(&m, text, &unit) &&
              me_write_obj(&m, paths[which], 12u << 16, 15u << 16);
    me_free(&m);
    return ok;
}

enum { IMAGE_SIZE = 0x4000, TEXT_OFFSET = 0x1000, LAST = TEXT_OFFSET + 0x78 };
typedef struct Image {
    struct mach_header_64 header;
    struct segment_command_64 segment;
    struct section_64 section;
    struct build_version_command version;
    struct uuid_command uuid;
} Image;

static const uint8_t uuid[16] = {1, 3, 5, 7, 9, 11, 0x4d, 15, 0x81, 2, 4, 6, 8, 10, 12, 14};

static void make_image(uint8_t *bytes, uint64_t base, bool dylib, bool with_uuid) {
    Image im = {
        .header = {
            MH_MAGIC_64, CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64_ALL, dylib ? MH_DYLIB : MH_EXECUTE,
            with_uuid ? 3u : 2u, sizeof(Image) - sizeof(struct mach_header_64) -
                (with_uuid ? 0 : sizeof(struct uuid_command)), MH_DYLDLINK | MH_NOUNDEFS, 0
        },
        .segment = {
            .cmd = LC_SEGMENT_64, .cmdsize = sizeof(im.segment) + sizeof(im.section),
            .segname = "__TEXT", .vmaddr = base, .vmsize = IMAGE_SIZE, .filesize = IMAGE_SIZE,
            .maxprot = 5, .initprot = 5, .nsects = 1
        },
        .section = {
            .sectname = "__text", .segname = "__TEXT", .addr = base + TEXT_OFFSET,
            .size = LAST + 8 - TEXT_OFFSET, .offset = TEXT_OFFSET, .align = 2,
            .flags = S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS
        },
        .version = {LC_BUILD_VERSION, sizeof(im.version), PLATFORM_MACOS, 12u << 16, 15u << 16, 0},
        .uuid = {.cmd = LC_UUID, .cmdsize = sizeof(im.uuid)}
    };
    memcpy(im.uuid.uuid, uuid, sizeof(uuid));
    memset(bytes, 0, IMAGE_SIZE);
    memcpy(bytes, &im, sizeof(im.header) + im.header.sizeofcmds);
    const uint32_t entry[] = {me_movz_w(0, 40), 0x14000000u | ((LAST - TEXT_OFFSET - 4) / 4)};
    const uint32_t answer[] = {me_add_w_imm(0, 0, 2), 0xd65f03c0};
    memcpy(bytes + TEXT_OFFSET, entry, sizeof(entry));
    memcpy(bytes + LAST, answer, sizeof(answer));
}

static uint8_t *read_file(const char *path, size_t *size) {
    *size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long length = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    uint8_t *data = NULL;
    if (length > 0 && !fseek(f, 0, SEEK_SET)) {
        size_t n = (size_t)length;
        data = malloc(n + 1);
        if (data && fread(data, 1, n, f) == n) {
            data[n] = 0;
            *size = n;
        } else {
            free(data);
            data = NULL;
        }
    }
    fclose(f);
    return data;
}

enum { INFO, ABBREV, STR, LINE, LINE_STR, ADDR, LISTS, RANGES, COUNT };
static const char *const sections[COUNT] = {
    "__debug_info", "__debug_abbrev", "__debug_str", "__debug_line",
    "__debug_line_str", "__debug_addr", "__debug_rnglists", "__debug_ranges"
};

static bool collect(DsBytes bytes, DsBytes *debug, const uint64_t *pc) {
    bool companion = pc != NULL, mirrored = false;
    struct mach_header_64 h;
    if (bytes.size < sizeof(h)) return false;
    memcpy(&h, bytes.data, sizeof(h));
    if (h.magic != MH_MAGIC_64 || h.cputype != CPU_TYPE_ARM64 ||
        h.filetype != (companion ? MH_DSYM : MH_OBJECT) ||
        h.sizeofcmds > bytes.size - sizeof(h)) return false;
    size_t at = sizeof(h), end = at + h.sizeofcmds;
    unsigned ids = 0;
    for (uint32_t i = 0; i < h.ncmds; ++i) {
        struct load_command lc;
        if (end - at < sizeof(lc)) return false;
        memcpy(&lc, bytes.data + at, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || lc.cmdsize % 8 || lc.cmdsize > end - at) return false;
        if (lc.cmd == LC_UUID) {
            if (lc.cmdsize != sizeof(struct uuid_command) ||
                memcmp(bytes.data + at + sizeof(lc), uuid, sizeof(uuid))) return false;
            ++ids;
        } else if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 seg;
            if (lc.cmdsize < sizeof(seg)) return false;
            memcpy(&seg, bytes.data + at, sizeof(seg));
            if (seg.nsects > (lc.cmdsize - sizeof(seg)) / sizeof(struct section_64)) return false;
            for (uint32_t j = 0; j < seg.nsects; ++j) {
                struct section_64 sec;
                memcpy(&sec, bytes.data + at + sizeof(seg) + j * sizeof(sec), sizeof(sec));
                if (companion && !strncmp(sec.segname, "__TEXT", 16) &&
                    !strncmp(sec.sectname, "__text", 16)) {
                    if (seg.filesize || sec.offset || sec.addr != pc[0] ||
                        sec.size != pc[1] + 8 - pc[0]) return false;
                    mirrored = true;
                }
                if (strncmp(sec.segname, "__DWARF", 16)) continue;
                if (companion && (strncmp(seg.segname, "__DWARF", 16) || sec.nreloc)) return false;
                if (sec.offset > bytes.size || sec.size > bytes.size - sec.offset) return false;
                for (unsigned k = 0; k < COUNT; ++k) {
                    if (strncmp(sec.sectname, sections[k], 16)) continue;
                    if (debug[k].data || !sec.size) return false;
                    debug[k] = (DsBytes){bytes.data + sec.offset, (size_t)sec.size};
                }
            }
        }
        at += lc.cmdsize;
    }
    for (unsigned k = 0; k < COUNT; ++k)
        if (!debug[k].size) return false;
    return at == end && (!companion || (ids == 1 && mirrored));
}

static uint64_t number(DsBytes bytes, size_t offset, size_t width) {
    if (width > 8 || offset > bytes.size || width > bytes.size - offset) return UINT64_MAX;
    uint64_t value = 0;
    while (width) value = (value << 8) | bytes.data[offset + --width];
    return value;
}

static bool string_at(DsBytes s, uint64_t offset, const char *name) {
    size_t len = strlen(name) + 1;
    return offset <= s.size && len <= s.size - offset && !memcmp(s.data + offset, name, len);
}

/* The fixture's abbreviation codes, tags, forms and ULEBs fit in one byte.
 * Follow each CU's own abbreviation table and resolve DW_FORM_ref4 locally. */
enum {
    LOCATION = 2, NAME = 3, STATEMENTS = 0x10, LOW_PC = 0x11, HIGH_PC = 0x12,
    DIRECTORY = 0x1b, DECL_LINE = 0x3b, TYPE_REF = 0x49, RANGE_LIST = 0x55,
    LINKAGE = 0x6e, ADDR_BASE = 0x73
};

static bool read_die(DsBytes unit, size_t *cursor, DsBytes abbrev, uint8_t tag, uint64_t *attr) {
    if (*cursor >= unit.size) return false;
    unsigned code = unit.data[(*cursor)++];
    size_t off = (size_t)number(unit, 8, 4);
    memset(attr, 0, 128 * sizeof(*attr));
    while (off < abbrev.size && abbrev.size - off >= 3) {
        unsigned id = abbrev.data[off], kind = abbrev.data[off + 1];
        if (!id) return false;
        off += 3;
        for (;;) {
            if (abbrev.size - off < 2) return false;
            unsigned key = abbrev.data[off++], form = abbrev.data[off++];
            if (!key && !form) break;
            if (id != code) continue;
            if (key >= 128) return false;
            size_t n;
            switch (form) {
                case 1: case 7: n = 8; break;
                case 5: n = 2; break;
                case 0x0b: case 0x0f: n = 1; break;
                case 0x0e: case 0x13: case 0x17: n = 4; break;
                case 0x18:
                    if (*cursor >= unit.size) return false;
                    n = unit.data[(*cursor)++];
                    break;
                default: return false;
            }
            if (!n || n > 8 || unit.size - *cursor < n) return false;
            attr[key] = number(unit, *cursor, n);
            *cursor += n;
        }
        if (id == code) return kind == tag;
    }
    return false;
}

static bool check_rows(DsBytes lines, DsBytes strings, size_t off, unsigned index, uint64_t pc) {
    uint64_t len = number(lines, off, 4);
    if (len > lines.size || off > lines.size - len || lines.size - off - len < 4) return false;
    DsBytes table = {lines.data + off, (size_t)len + 4};
    uint64_t header = number(table, 8, 4);
    if (header < 32 || header > len || number(table, 4, 2) != 5) return false;
    size_t start = 12 + (size_t)header;
    if (!string_at(strings, number(table, 34, 4), "/src") ||
        !string_at(strings, number(table, start - 5, 4), files[index])) return false;
    /* Set address, select file 0 and column 1, emit both rows four bytes
     * apart, then end the sequence exactly at the function's upper bound. */
    const uint8_t rows[] = {4, 0, 5, 1, 3, index ? 19 : 9, 1, 75, 2, 4, 0, 1, 1};
    return start + 11 + sizeof(rows) == table.size && number(table, start, 3) == 0x020900 &&
           number(table, start + 3, 8) == pc && !memcmp(table.data + start + 11, rows, sizeof(rows));
}

static void inspect(DsBytes file, const uint64_t pc[2], unsigned count) {
    DsBytes s[COUNT] = {0};
    bool ok = collect(file, s, pc);
    CHECK(ok);
    if (!ok) return;
    size_t at = 0;
    unsigned seen = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t n = number(s[INFO], at, 4);
        if (n < 12 || n > s[INFO].size - at || s[INFO].size - at - n < 4) {
            CHECK(false);
            return;
        }
        DsBytes unit = {s[INFO].data + at, (size_t)n + 4};
        at += unit.size;
        CHECK(number(unit, 4, 2) == 5 && unit.data[6] == 1 && unit.data[7] == 8);
        size_t pos = 12;
        uint64_t a[128];
        ok = read_die(unit, &pos, s[ABBREV], 0x11, a);
        CHECK(ok);
        if (!ok) return;
        unsigned index = string_at(s[STR], a[NAME], files[0]) ? 0 : 1;
        CHECK(string_at(s[STR], a[NAME], files[index]));
        seen |= 1u << index;
        uint64_t address = count == 2 ? pc[index] : pc[0] + 8 * i;
        CHECK(string_at(s[STR], a[DIRECTORY], "/src"));
        CHECK(check_rows(s[LINE], s[LINE_STR], a[STATEMENTS], index, address));
        /* One address and one range contribution per unit. Identical
         * range payloads must still refer to the correct contribution. */
        CHECK(a[ADDR_BASE] == 16 * i + 8 && a[RANGE_LIST] == 16 * i + 12);
        CHECK(number(s[ADDR], a[ADDR_BASE], 8) == address);
        CHECK(number(s[LISTS], a[RANGE_LIST], 4) == 0x00080003);
        CHECK(number(s[RANGES], 32 * i, 8) == address);
        CHECK(number(s[RANGES], 32 * i + 8, 8) == address + 8);
        CHECK(!number(s[RANGES], 32 * i + 16, 8) && !number(s[RANGES], 32 * i + 24, 8));

        size_t type_pos = pos;
        CHECK(read_die(unit, &pos, s[ABBREV], 0x24, a) && string_at(s[STR], a[NAME], "Int32"));
        CHECK(read_die(unit, &pos, s[ABBREV], 0x2e, a));
        CHECK(string_at(s[STR], a[NAME], names[index] + 1));
        CHECK(string_at(s[STR], a[LINKAGE], names[index]));
        CHECK(a[LOW_PC] == address && a[HIGH_PC] == 8);
        CHECK(a[TYPE_REF] == type_pos && a[DECL_LINE] == (index ? 20u : 10u));
        CHECK(read_die(unit, &pos, s[ABBREV], 0x34, a));
        CHECK(string_at(s[STR], a[NAME], locals[index]));
        CHECK(a[TYPE_REF] == type_pos && a[LOCATION] == 0x50);
        CHECK(pos + 2 == unit.size && number(unit, pos, 2) == 0);
    }
    CHECK(at == s[INFO].size && seen == (count == 2 ? 3u : 1u));
}

#define BUNDLE "Sample.dSYM"
#define CONTENTS BUNDLE "/Contents"
#define RESOURCES CONTENTS "/Resources"
#define DWARF_DIR RESOURCES "/DWARF"
#define OUTPUT DWARF_DIR "/Sample"
#define PLIST CONTENTS "/Info.plist"

static void valid(const DsOptions *opt, const uint64_t pc[2], bool bundle) {
    uint8_t *a = NULL, *b = NULL;
    size_t n = 0, m = 0;
    DsStatus result = dsym_build(opt, &a, &n);
    if (result != DS_OK) fprintf(stderr, "dsym_build failed (%s)\n", dsym_status_string(result));
    CHECK(result == DS_OK && a && n);
    if (result != DS_OK || !a || !n) { free(a); return; }
    inspect((DsBytes){a, n}, pc, 2);
    CHECK(dsym_build(opt, &b, &m) == DS_OK && b && n == m && !memcmp(a, b, n));
    free(b);
    if (bundle) {
        CHECK(dsym_write(opt, BUNDLE, "../escape") != DS_OK);
        CHECK(dsym_write(opt, BUNDLE, "..") != DS_OK);
        CHECK(access(BUNDLE, F_OK) != 0);
        CHECK(dsym_write(opt, BUNDLE, "Sample") == DS_OK);
        CHECK(dsym_write(opt, BUNDLE, "Sample") == DS_IO);
        b = read_file(OUTPUT, &m);
        CHECK(b && n == m && !memcmp(a, b, n));
        free(b);
        b = read_file(PLIST, &m);
        CHECK(b && strstr((const char *)b, "CFBundlePackageType") && strstr((const char *)b, "dSYM"));
        free(b);
        CHECK(access(RESOURCES "/escape", F_OK) != 0);
    }
    free(a);
}

static DsStatus status(const DsOptions *opt) {
    uint8_t *data = NULL;
    size_t n = 0;
    DsStatus result = dsym_build(opt, &data, &n);
    if (result != DS_OK) CHECK(!data && !n);
    free(data);
    return result;
}

static const uint64_t base = UINT64_C(0x100000000);
static void check_units(uint8_t *image) {
    const uint64_t pc[] = {base + TEXT_OFFSET, base + LAST};
    Unit u[2];
    DebugUnit units[] = {prepare(&u[0], 0, pc[0]), prepare(&u[1], 1, pc[1])};
    DsOptions opt = {.image = {image, IMAGE_SIZE}, .units = units, .unit_count = 2};
    make_image(image, base, false, true);
    valid(&opt, pc, false);
    CHECK(u[1].fn.offset == pc[1] && u[1].rows[1].offset == pc[1] + 4);

    CHECK(status(NULL) == DS_INVALID_ARGUMENT);
    opt.units = NULL;
    CHECK(status(&opt) == DS_INVALID_ARGUMENT);
    opt.units = units;
    u[1].rows[1].offset = pc[1] + 8;
    CHECK(status(&opt) != DS_OK);
    units[1] = prepare(&u[1], 1, base + IMAGE_SIZE);
    CHECK(status(&opt) != DS_OK);
    units[1] = prepare(&u[1], 1, pc[1]);
    opt.image.size = sizeof(struct mach_header_64);
    CHECK(status(&opt) != DS_OK);
    opt.image.size = IMAGE_SIZE;
    image[0] = 0;
    CHECK(status(&opt) != DS_OK);
    make_image(image, base, false, false);
    CHECK(status(&opt) == DS_NO_UUID);
}

static void check_objects(uint8_t *image) {
    uint64_t pc[] = {base + TEXT_OFFSET, base + LAST};
    DsMapping map[] = {{0, pc[0], 8}, {8, pc[1], 8}};
    DsObject obj[2] = {0};
    DsOptions opt = {.image = {image, IMAGE_SIZE}, .objects = obj, .object_count = 2};
    uint8_t *raw[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        /* In the second object __text follows eight bytes of constants. */
        CHECK(emit_object(i, i != 0));
        obj[i].name = paths[i];
        obj[i].map = &map[i];
        obj[i].map_count = 1;
        raw[i] = read_file(paths[i], &obj[i].object.size);
        obj[i].object.data = raw[i];
        CHECK(raw[i]);
    }
    if (!raw[0] || !raw[1]) goto done;
    make_image(image, base, false, true);
    valid(&opt, pc, true);

    /* Reuse the same immutable object bytes with a zero-based dylib. */
    make_image(image, 0, true, true);
    for (unsigned i = 0; i < 2; ++i) {
        pc[i] -= base;
        map[i].linked_address = pc[i];
    }
    valid(&opt, pc, false);
    for (unsigned i = 0; i < 2; ++i) {
        size_t size;
        uint8_t *original = read_file(paths[i], &size);
        CHECK(original && size == obj[i].object.size && !memcmp(original, raw[i], size));
        free(original);
    }

    DsMapping saved = map[1];
    const DsMapping bad[] = {
        {8, pc[1], 0}, {8, pc[1], 4}, {8, IMAGE_SIZE, 8},
        {UINT64_MAX - 3, pc[1], 8}, {8, UINT64_MAX - 3, 8}
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        map[1] = bad[i];
        CHECK(status(&opt) != DS_OK);
    }
    map[1] = saved;
    obj[1].map = (DsMapping[]){{8, pc[1], 8}, {12, pc[0] + 8, 4}};
    obj[1].map_count = 2;
    CHECK(status(&opt) != DS_OK);
    obj[1].map = &map[1];
    obj[1].map_count = 1;
    size_t length = obj[1].object.size;
    obj[1].object.size = 16;
    CHECK(status(&opt) != DS_OK);
    obj[1].object.size = length;
    DsBytes debug[COUNT] = {0};
    bool ok = collect(obj[1].object, debug, NULL) && debug[INFO].size >= 4;
    CHECK(ok);
    if (ok) {
        size_t at = (size_t)(debug[INFO].data - raw[1]);
        memset(raw[1] + at, 0xff, 4);
        CHECK(status(&opt) != DS_OK);
    }
done:
    free(raw[0]);
    free(raw[1]);
}

#define LINKED "Linked"
#define LINK_BUNDLE LINKED ".dSYM"
#define LINK_CONTENTS LINK_BUNDLE "/Contents"
#define LINK_RESOURCES LINK_CONTENTS "/Resources"
#define LINK_DWARF LINK_RESOURCES "/DWARF"
#define LINK_OUTPUT LINK_DWARF "/" LINKED

static DsStatus emit_mapped(const uint8_t *image, const char *destination) {
    FILE *out = fopen(LINKED, "wb");
    CHECK(out);
    if (!out) return DS_INVALID_ARGUMENT;
    bool ok = fwrite(image, 1, 2 * IMAGE_SIZE, out) == 2 * IMAGE_SIZE;
    ok = !fclose(out) && ok;
    CHECK(ok);
    return ok ? dsym_emit(LINKED, destination) : DS_INVALID_ARGUMENT;
}

static uint32_t add_name(uint8_t *image, struct symtab_command *st, const char *name) {
    uint32_t index = st->strsize;
    size_t n = strlen(name) + 1;
    memcpy(image + st->stroff + index, name, n);
    st->strsize += (uint32_t)n;
    return index;
}

#define BATCH_A "BatchA.dSYM"
#define BATCH_B "BatchB.dSYM"
#define BATCH_FILE "/Contents/Resources/DWARF/" LINKED

/* Reuse the first debug-map group with a different destination each time.
 * The odd count also exercises a partial final batch of work. */
static void check_many(uint8_t *image, struct symtab_command st, uint32_t missing) {
    enum { GROUPS = 97 };
    struct nlist_64 group[4];
    memcpy(group, image + st.symoff, sizeof(group));
    const uint64_t pc[] = {base + TEXT_OFFSET, base + TEXT_OFFSET + 8 * (GROUPS - 1)};
    Image im;
    memcpy(&im, image, sizeof(im));
    im.section.size = 8 * GROUPS;
    memcpy(image, &im, sizeof(im));
    st.nsyms = 4 * GROUPS;
    uint32_t strings = st.symoff + GROUPS * sizeof(group);
    memmove(image + strings, image + st.stroff, st.strsize);
    st.stroff = strings;
    memcpy(image + sizeof(im) + sizeof(struct segment_command_64), &st, sizeof(st));
    for (unsigned i = 0; i < GROUPS; ++i) {
        group[1].n_value = pc[0] + 8 * i;
        memcpy(image + st.symoff + i * sizeof(group), group, sizeof(group));
        if (i) memcpy(image + TEXT_OFFSET + i * 8, image + TEXT_OFFSET, 8);
    }
    uint8_t *middle = image + st.symoff + (GROUPS / 2) * sizeof(group);
    memcpy(middle, &missing, sizeof(missing));
    CHECK(emit_mapped(image, BATCH_A) == DS_IO);
    CHECK(access(BATCH_A, F_OK) != 0);
    memcpy(middle, group, sizeof(group[0]));
    CHECK(emit_mapped(image, BATCH_A) == DS_OK);
    CHECK(dsym_emit(LINKED, BATCH_B) == DS_OK);
    size_t n, m;
    uint8_t *first = read_file(BATCH_A BATCH_FILE, &n);
    uint8_t *second = read_file(BATCH_B BATCH_FILE, &m);
    CHECK(first && second && n == m && !memcmp(first, second, n));
    if (first) inspect((DsBytes){first, n}, pc, GROUPS);
    free(first);
    free(second);
}

static void check_emit(void) {
    const uint64_t pc[] = {base + TEXT_OFFSET, base + LAST};
    uint8_t *image = calloc(2, IMAGE_SIZE);
    CHECK(image);
    if (!image) return;
    make_image(image, base, false, true);
    struct segment_command_64 link = {
        .cmd = LC_SEGMENT_64, .cmdsize = sizeof(link), .segname = "__LINKEDIT",
        .vmaddr = base + IMAGE_SIZE, .vmsize = IMAGE_SIZE, .fileoff = IMAGE_SIZE,
        .filesize = IMAGE_SIZE, .maxprot = 1, .initprot = 1
    };
    struct nlist_64 symbols[10] = {0};
    struct symtab_command st = {
        .cmd = LC_SYMTAB, .cmdsize = sizeof(st), .symoff = IMAGE_SIZE, .nsyms = 10,
        .stroff = IMAGE_SIZE + sizeof(symbols), .strsize = 1
    };
    struct mach_header_64 h;
    memcpy(&h, image, sizeof(h));
    h.ncmds += 2;
    h.sizeofcmds += sizeof(link) + sizeof(st);
    memcpy(image, &h, sizeof(h));
    memcpy(image + sizeof(Image), &link, sizeof(link));
    uint32_t missing = add_name(image, &st, "absent.o");
    for (unsigned i = 0; i < 2; ++i) {
        struct nlist_64 *group = symbols + 4 * i;
        group[0].n_type = N_OSO;
        group[0].n_desc = 1;
        group[0].n_un.n_strx = add_name(image, &st, paths[i]);
        group[1].n_type = N_FUN;
        group[1].n_sect = 1;
        group[1].n_value = pc[i];
        group[1].n_un.n_strx = add_name(image, &st, names[i]);
        group[2].n_type = N_FUN;
        group[2].n_value = 8;
        group[3].n_type = N_SO;
        symbols[8 + i] = group[1];
        symbols[8 + i].n_type = N_SECT | N_EXT;
    }
    memcpy(image + sizeof(Image) + sizeof(link), &st, sizeof(st));

    /* Fail partway through the second object. No partial bundle may remain. */
    uint32_t saved = symbols[4].n_un.n_strx;
    symbols[4].n_un.n_strx = missing;
    memcpy(image + st.symoff, symbols, sizeof(symbols));
    CHECK(emit_mapped(image, NULL) == DS_IO);
    CHECK(access(LINK_BUNDLE, F_OK) != 0);
    symbols[4].n_un.n_strx = st.strsize;
    memcpy(image + st.symoff, symbols, sizeof(symbols));
    CHECK(emit_mapped(image, NULL) == DS_BAD_IMAGE);
    CHECK(access(LINK_BUNDLE, F_OK) != 0);
    symbols[4].n_un.n_strx = saved;
    memcpy(image + st.symoff, symbols, sizeof(symbols));
    image[st.stroff + st.strsize - 1] = 'x';
    CHECK(emit_mapped(image, NULL) == DS_BAD_IMAGE);
    CHECK(access(LINK_BUNDLE, F_OK) != 0);
    image[st.stroff + st.strsize - 1] = 0;
    CHECK(emit_mapped(image, NULL) == DS_OK);
    CHECK(dsym_emit(LINKED, NULL) == DS_IO);
    CHECK(access(LINK_CONTENTS "/Info.plist", F_OK) == 0);
    size_t n;
    uint8_t *output = read_file(LINK_OUTPUT, &n);
    CHECK(output);
    if (output) inspect((DsBytes){output, n}, pc, 2);

    /* The caller can also supply the object bytes directly and resolve the
     * definitions through the normal symbol table. Both paths must agree. */
    DsObject objects[2] = {0};
    DsOptions opt = {.image = {image, 2 * IMAGE_SIZE}, .objects = objects, .object_count = 2};
    for (unsigned i = 0; i < 2; ++i)
        objects[i].object.data = read_file(paths[i], &objects[i].object.size);
    uint8_t *auto_map = NULL;
    size_t length;
    CHECK(dsym_build(&opt, &auto_map, &length) == DS_OK);
    CHECK(auto_map && output && length == n && !memcmp(auto_map, output, n));
    free(auto_map);
    for (unsigned i = 0; i < 2; ++i) free((void *)objects[i].object.data);
    free(output);
    check_many(image, st, missing);
    free(image);
}

static void cleanup(void) {
    const char *const files_to_remove[] = {
        paths[0], paths[1], OUTPUT, PLIST, RESOURCES "/escape",
        LINKED, LINK_OUTPUT, LINK_CONTENTS "/Info.plist",
        BATCH_A BATCH_FILE, BATCH_A "/Contents/Info.plist",
        BATCH_B BATCH_FILE, BATCH_B "/Contents/Info.plist"
    };
    const char *const dirs[] = {
        DWARF_DIR, RESOURCES, CONTENTS, BUNDLE,
        LINK_DWARF, LINK_RESOURCES, LINK_CONTENTS, LINK_BUNDLE,
        BATCH_A "/Contents/Resources/DWARF", BATCH_A "/Contents/Resources", BATCH_A "/Contents", BATCH_A,
        BATCH_B "/Contents/Resources/DWARF", BATCH_B "/Contents/Resources", BATCH_B "/Contents", BATCH_B
    };
    for (size_t i = 0; i < sizeof(files_to_remove) / sizeof(*files_to_remove); ++i)
        CHECK(unlink(files_to_remove[i]) == 0 || errno == ENOENT);
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); ++i)
        CHECK(rmdir(dirs[i]) == 0 || errno == ENOENT);
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--fixture")) {
        if ((mkdir(argv[2], 0700) && errno != EEXIST) || chdir(argv[2])) {
            perror(argv[2]);
            return 1;
        }
        return emit_object(0, false) && emit_object(1, false) ? 0 : 1;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--fixture dir]\n", argv[0]);
        return 2;
    }
    int original = open(".", O_RDONLY);
    if (original < 0) return 1;
    char scratch[] = "dsym-test.XXXXXX";
    if (!mkdtemp(scratch)) {
        close(original);
        return 1;
    }
    if (chdir(scratch)) {
        close(original);
        rmdir(scratch);
        return 1;
    }
    uint8_t image[IMAGE_SIZE];
    check_units(image);
    check_objects(image);
    check_emit();
    cleanup();
    CHECK(!fchdir(original) && !rmdir(scratch));
    close(original);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
