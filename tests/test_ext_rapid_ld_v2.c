#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../linker/codesign.h"
#include "../linker/macho_archive.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned checks, failures;
static char linker[PATH_MAX];

#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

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

static bool write_file(const char *name, const void *p, size_t n) {
    FILE *f = fopen(name, "wb");
    if (!f) return false;
    bool ok = fwrite(p, 1, n, f) == n;
    return !fclose(f) && ok;
}

static uint8_t *read_file(const char *name, size_t *size) {
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    long n = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    uint8_t *p = NULL;
    if (n > 0 && !fseek(f, 0, SEEK_SET)) {
        *size = (size_t)n;
        p = malloc(*size + 1);
        if (p && fread(p, 1, *size, f) != *size) {
            free(p);
            p = NULL;
        }
        if (p) p[*size] = 0;
    }
    fclose(f);
    return p;
}

/* A tail call uses one BRANCH26 relocation. A second private function
 * optionally shares the section with the entry point. */
enum {
    SEG = 32, SEC = SEG + 72, BUILD = SEC + 80, SYM = BUILD + 24, DYN = SYM + 24,
    CODE = DYN + 80, RELOC = CODE + 16, SYMBOLS = RELOC + 16, STRINGS = SYMBOLS + 80,
    OBJECT = STRINGS + 96, DEAD = 0x4444, UNUSED_BRIDGE = 0x2222, UNUSED_ANSWER = 0x3333
};

static uint32_t mov_imm(unsigned value) {
    return UINT32_C(0x52800000) | value << 5;
}

static void add_symbol(uint8_t *obj, unsigned slot, uint8_t type, uint32_t value,
                       uint32_t *next, const char *name) {
    uint8_t *n = obj + SYMBOLS + 16 * slot;
    put32(n, *next);
    n[4] = type;
    n[5] = type == 1 ? 0 : 1;
    put32(n + 8, value);
    size_t len = strlen(name) + 1;
    memcpy(obj + STRINGS + *next, name, len);
    *next += (uint32_t)len;
}

static MaBytes object(uint8_t *obj, const char *name, const char *call, unsigned value, bool dead) {
    memset(obj, 0, OBJECT);
    uint32_t defined = dead ? 2 : 1, length = call ? 4 : 8;
    uint32_t total = length + (dead ? 8 : 0);
    put32(obj, UINT32_C(0xfeedfacf));
    put32(obj + 4, MA_CPU_ARM64);
    put32(obj + 12, 1);
    put32(obj + 16, 4);
    put32(obj + 20, CODE - 32);
    put32(obj + 24, 0x2000); /* MH_SUBSECTIONS_VIA_SYMBOLS */
    put32(obj + SEG, 0x19);
    put32(obj + SEG + 4, 152);
    put32(obj + SEG + 32, total);
    put32(obj + SEG + 40, CODE);
    put32(obj + SEG + 48, total);
    put32(obj + SEG + 56, 7);
    put32(obj + SEG + 60, 7);
    put32(obj + SEG + 64, 1);
    memcpy(obj + SEC, "__text", 6);
    memcpy(obj + SEC + 16, "__TEXT", 6);
    put32(obj + SEC + 40, total);
    put32(obj + SEC + 48, CODE);
    put32(obj + SEC + 52, 2);
    put32(obj + SEC + 64, UINT32_C(0x80000400));
    put32(obj + BUILD, 0x32);
    put32(obj + BUILD + 4, 24);
    put32(obj + BUILD + 8, 1);
    put32(obj + BUILD + 12, 0x000c0000);
    put32(obj + BUILD + 16, 0x000f0000);
    put32(obj + SYM, 2);
    put32(obj + SYM + 4, 24);
    put32(obj + SYM + 8, SYMBOLS);
    put32(obj + SYM + 12, defined + (call != NULL));
    put32(obj + SYM + 16, STRINGS);
    put32(obj + SYM + 20, OBJECT - STRINGS);
    put32(obj + DYN, 0x0b);
    put32(obj + DYN + 4, 80);
    put32(obj + DYN + 20, defined);
    put32(obj + DYN + 24, defined);
    put32(obj + DYN + 28, call != NULL);
    uint32_t next = 1;
    add_symbol(obj, 0, 0x0f, 0, &next, name);
    if (dead) {
        put32(obj + CODE + length, mov_imm(DEAD));
        put32(obj + CODE + length + 4, UINT32_C(0xd65f03c0));
        add_symbol(obj, 1, 0x1f, length, &next, "_same_section_dead");
    }
    if (call) {
        put32(obj + CODE, 0x14000000);
        put32(obj + SEC + 56, RELOC);
        put32(obj + SEC + 60, 1);
        put32(obj + RELOC + 4, 0x2d000000 | defined);
        add_symbol(obj, defined, 1, 0, &next, call);
    } else {
        put32(obj + CODE, mov_imm(value));
        put32(obj + CODE + 4, UINT32_C(0xd65f03c0));
    }
    return (MaBytes){obj, OBJECT};
}

static bool fat(const char *path, MaBytes x86, MaBytes arm, bool wide) {
    MaSlice slices[] = {
        {{MA_CPU_X86_64, MA_X86_64_ALL}, x86, 3, 0},
        {{MA_CPU_ARM64, MA_ARM64_ALL}, arm, 3, 0}
    };
    uint8_t *file = NULL;
    size_t size = 0;
    bool ok = ma_fat_build(slices, 2, wide, &file, &size) == MA_OK &&
              write_file(path, file, size);
    free(file);
    return ok;
}

#define XC "Unit.xcframework"
#define XC_DIR XC "/macos-arm64"
#define XC_LIB XC_DIR "/libAnswer.a"

static bool library_fixtures(void) {
    uint8_t a[OBJECT], b[OBJECT], c[OBJECT], d[OBJECT], x[OBJECT];
    MaMember bridge[] = {
        {"unused_bridge.o", object(a, "_unused_bridge", NULL, UNUSED_BRIDGE, false), 0},
        {"long_bridge_member_name.o", object(b, "_bridge", "_answer", 0, false), 0}
    };
    MaMember answer[] = {
        {"answer.o", object(c, "_answer", NULL, 42, false), 0},
        {"unused_answer.o", object(d, "_unused_answer", NULL, UNUSED_ANSWER, false), 0}
    };
    MaMember foreign = {"answer.o", object(x, "_answer", NULL, 0, false), 0};
    put32(x + 4, MA_CPU_X86_64);
    put32(x + 8, MA_X86_64_ALL);
    memcpy(x + CODE, "\xb8\x01\0\0\0\xc3\x90\x90", 8);
    uint8_t *one = NULL, *two = NULL, *three = NULL;
    size_t n = 0, m = 0, k = 0;
    bool ok = ma_archive_build(bridge, 2, MA_INDEX_SORTED, &one, &n) == MA_OK &&
              ma_archive_build(answer, 2, MA_INDEX_UNSORTED64, &two, &m) == MA_OK &&
              ma_archive_build(&foreign, 1, MA_INDEX_SORTED, &three, &k) == MA_OK &&
              write_file("libBridge.a", one, n) && write_file("libAnswer.a", two, m) &&
              write_file("answer.o", c, sizeof(c)) && write_file(XC_LIB, two, m) &&
              fat("wide.a", (MaBytes){three, k}, (MaBytes){two, m}, true);
    free(one);
    free(two);
    free(three);
    return ok;
}

static bool fixtures(void) {
    static const char plist[] =
        "<plist version=\"1.0\"><dict><key>AvailableLibraries</key><array>"
        "<dict><key>LibraryIdentifier</key><string>ios-arm64</string>"
        "<key>LibraryPath</key><string>libOther.a</string>"
        "<key>SupportedPlatform</key><string>ios</string>"
        "<key>SupportedArchitectures</key><array><string>arm64</string></array></dict>"
        "<dict><key>LibraryIdentifier</key><string>macos-arm64</string>"
        "<key>LibraryPath</key><string>libAnswer.a</string>"
        "<key>SupportedPlatform</key><string>macos</string>"
        "<key>SupportedArchitectures</key><array><string>arm64</string></array></dict>"
        "</array><key>XCFrameworkFormatVersion</key><string>1.0</string></dict></plist>";
    static const char files[] = "main.o\nlibAnswer.a\nlibBridge.a\n";
    uint8_t main_obj[OBJECT], foreign[OBJECT], missing[OBJECT];
    MaBytes entry = object(main_obj, "_main", "_bridge", 0, true);
    MaBytes x86 = object(foreign, "_main", NULL, 0, false);
    put32(foreign + 4, MA_CPU_X86_64);
    put32(foreign + 8, MA_X86_64_ALL);
    memcpy(foreign + CODE, "\xb8\x01\0\0\0\xc3\x90\x90", 8);

    /* Only the first atom calls the absent import. The live entry follows
     * it, so stripping must also relocate the entry to its compacted address. */
    object(missing, "_main", "_unresolved_dead", 0, true);
    put32(missing + SYMBOLS + 8, 4);
    put32(missing + SYMBOLS + 16 + 8, 0);
    put32(missing + CODE + 4, mov_imm(42));
    return !mkdir(XC, 0700) && !mkdir(XC_DIR, 0700) &&
           write_file(XC "/Info.plist", plist, sizeof(plist) - 1) &&
           write_file("inputs.list", files, sizeof(files) - 1) &&
           write_file("main.o", main_obj, sizeof(main_obj)) &&
           write_file("missing.o", missing, sizeof(missing)) &&
           write_file("foreign.o", foreign, sizeof(foreign)) &&
           write_file("truncated.o", main_obj, 31) &&
           write_file("broken.fat", "\xca\xfe\xba\xbf\0\0\0\1", 8) &&
           write_file("broken.a", "!<arch>\n#1/42", 13) &&
           fat("universal.o", x86, entry, false) && library_fixtures();
}

/* Invoke tools directly, without a shell or a fallback linker. Distinguish
 * an expected diagnostic from a crash, timeout, or failed exec. */
static int run(char *const args[], bool quiet) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        alarm(3);
        if (quiet) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) {
                if (dup2(fd, STDERR_FILENO) < 0) _exit(127);
                if (fd != STDERR_FILENO) close(fd);
            }
        }
        execv(args[0], args);
        _exit(127);
    }
    int status = 0;
    pid_t result;
    do {
        result = waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
    if (result != child || !WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

#define COMMON linker, "-j4", "-arch", "arm64", "--platform", "macos", \
               "--minos", "12.0", "--sdk", "15.0", "--identifier", "org.example.fixture"
#define LINK(path, ...) run((char *[]){COMMON, "-o", path, __VA_ARGS__, NULL}, false)
#define REJECT(...) do { \
    int status = run((char *[]){COMMON, "-o", "invalid", __VA_ARGS__, NULL}, true); \
    CHECK(status > 0 && status < 126); \
    CHECK(access("invalid", F_OK) != 0); \
} while (0)

static bool contains(MaBytes text, unsigned value) {
    for (size_t i = 0; i + 4 <= text.size; i += 4)
        if (get32(text.data + i) == mov_imm(value)) return true;
    return false;
}

typedef struct Image {
    MaBytes text;
    uint64_t entry, text_offset;
    const uint8_t *uuid;
    uint32_t type, platform, minimum, sdk;
    bool public_root, private_root, has_dependency;
} Image;

static bool read_exports(MaBytes file, const uint8_t *cmd, Image *im) {
    size_t off = get32(cmd + 8), count = get32(cmd + 12);
    size_t strings = get32(cmd + 16), size = get32(cmd + 20);
    if (off > file.size || count > (file.size - off) / 16 ||
        strings > file.size || size > file.size - strings) return false;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *sym = file.data + off + i * 16;
        if (sym[4] != 0x0f) continue; /* N_SECT | N_EXT */
        size_t index = get32(sym);
        if (index >= size) return false;
        const char *name = (const char *)file.data + strings + index;
        if (!memchr(name, 0, size - index)) return false;
        if (!strcmp(name, "_public_root")) im->public_root = true;
        if (!strcmp(name, "_same_section_dead")) im->private_root = true;
    }
    return true;
}

static bool image_info(MaBytes file, Image *out) {
    if (file.size < 32 || get32(file.data) != UINT32_C(0xfeedfacf) ||
        get32(file.data + 4) != MA_CPU_ARM64 || get32(file.data + 20) > file.size - 32)
        return false;
    size_t end = 32 + (size_t)get32(file.data + 20);
    out->type = get32(file.data + 12);
    size_t pos = 32;
    for (uint32_t left = get32(file.data + 16); left; --left) {
        if (end - pos < 8) return false;
        const uint8_t *cmd = file.data + pos;
        size_t n = get32(cmd + 4);
        if (n < 8 || n > end - pos || n % 8) return false;
        uint32_t type = get32(cmd);
        if (type == 2 && (n != 24 || !read_exports(file, cmd, out))) return false;
        if (type == 0x0c && n >= 24) out->has_dependency = true;
        if (type == 0x1b) {
            if (n != 24 || out->uuid) return false;
            out->uuid = cmd + 8;
        }
        if (type == UINT32_C(0x80000028) && n == 24) out->entry = get64(cmd + 8);
        if (type == 0x32 && n >= 24) {
            out->platform = get32(cmd + 8);
            out->minimum = get32(cmd + 12);
            out->sdk = get32(cmd + 16);
        }
        if (type == 0x19 && n >= 72) {
            for (size_t s = 72; n - s >= 80; s += 80) {
                const uint8_t *section = cmd + s;
                if (memcmp(section, "__text\0", 7) || memcmp(section + 16, "__TEXT\0", 7)) continue;
                size_t off = get32(section + 48);
                uint64_t length = get64(section + 40);
                if (off > file.size || length > file.size - off) return false;
                out->text = (MaBytes){file.data + off, (size_t)length};
                out->text_offset = off;
            }
        }
        pos += n;
    }
    return pos == end && out->text.data != NULL;
}

/* Follow the entry's tail branches independently of the symbol table. */
static bool returns_42(const Image *im) {
    if (im->entry < im->text_offset || im->entry - im->text_offset >= im->text.size)
        return false;
    int64_t at = (int64_t)(im->entry - im->text_offset);
    for (unsigned jumps = 0; jumps <= 2; ++jumps) {
        if (at < 0 || at % 4 || (uint64_t)at > im->text.size || im->text.size - (size_t)at < 4)
            return false;
        const uint8_t *p = im->text.data + at;
        uint32_t word = get32(p);
        if (word == mov_imm(42))
            return im->text.size - (size_t)at >= 8 && get32(p + 4) == UINT32_C(0xd65f03c0);
        if ((word & UINT32_C(0xfc000000)) != 0x14000000) return false;
        int64_t delta = word & 0x03ffffff;
        if (delta & 0x02000000) delta -= 0x04000000;
        at += 4 * delta;
    }
    return false;
}

enum {
    KEEP_DEAD = 1, LOAD_BRIDGE = 2, LOAD_ANSWER = 4, DYLIB = 8, SMALL_PAGE = 16,
    NO_UUID = 32, PUBLIC_ROOT = 64, GAP = 128, DEAD_CYCLE = 256, LIVE_CYCLE = 512
};

static void inspect(const char *path, unsigned flags, uint8_t *uuid) {
    size_t size = 0;
    uint8_t *file = read_file(path, &size);
    CHECK(file != NULL);
    if (!file) return;
    CsInfo info = {0};
    CHECK(cs_verify_macho((CsBytes){file, size}, (CsBytes){0}, &info) == CS_OK);
    CHECK(info.page_size == ((flags & SMALL_PAGE) ? 4096u : 16384u));
    CHECK(info.identifier && !strcmp(info.identifier, "org.example.fixture"));
    Image im = {0};
    bool ok = image_info((MaBytes){file, size}, &im);
    CHECK(ok);
    if (ok) {
        CHECK(im.platform == 1 && im.minimum == 0x000c0000 && im.sdk == 0x000f0000);
        CHECK(im.type == ((flags & DYLIB) ? 6u : 2u));
        if (!(flags & DYLIB)) CHECK(returns_42(&im));
        else CHECK(im.has_dependency);
        CHECK(contains(im.text, 42));
        CHECK(contains(im.text, DEAD) == ((flags & KEEP_DEAD) != 0));
        CHECK(contains(im.text, UNUSED_BRIDGE) == ((flags & (LOAD_BRIDGE | PUBLIC_ROOT)) != 0));
        CHECK(im.public_root == ((flags & PUBLIC_ROOT) != 0));
        CHECK(!im.private_root);
        CHECK(contains(im.text, UNUSED_ANSWER) == ((flags & LOAD_ANSWER) != 0));
        if (flags & GAP) {
            CHECK(im.text.size == 24 && get32(im.text.data + 4) == 0 &&
                  get32(im.text.data + 8) == mov_imm(UNUSED_ANSWER));
        }
        if (flags & DEAD_CYCLE) CHECK(im.text.size == 8);
        if (flags & LIVE_CYCLE) {
            CHECK(im.text.size == 16 && get32(im.text.data + 8) == 0x14000001 &&
                  get32(im.text.data + 12) == 0x17ffffff);
        }
        CHECK((im.uuid == NULL) == ((flags & NO_UUID) != 0));
        if (im.uuid) {
            CHECK(memcmp(im.uuid, (const uint8_t[16]){0}, 16) != 0);
            if (uuid) memcpy(uuid, im.uuid, 16);
        }
    }
    free(file);
}

static void check_map(const char *path, bool stripped) {
    size_t size = 0;
    char *map = (char *)read_file(path, &size);
    CHECK(map && size);
    if (!map) return;
    CHECK(strstr(map, "arm64") && strstr(map, "__text") && strstr(map, "main.o"));
    CHECK(strstr(map, "_main") && strstr(map, "_bridge") && strstr(map, "_answer"));
    CHECK(!strstr(map, "_unused_bridge") && !strstr(map, "_unused_answer"));
    const char *dead = strstr(map, "# Dead Stripped Symbols:");
    const char *marker = strstr(map, "_same_section_dead");
    CHECK(marker && (stripped ? (dead && marker > dead) : (!dead || marker < dead)));
    free(map);
}

static void check_links(void) {
    uint8_t baseline[16] = {0}, repeated[16] = {0}, stripped[16] = {0};
    /* The provider of _answer appears before its first reference. */
    CHECK(LINK("lazy", "-uuid", "-map", "lazy.map", "main.o", "libAnswer.a", "libBridge.a") == 0);
    inspect("lazy", KEEP_DEAD, baseline);
    check_map("lazy.map", false);
    CHECK(run((char *[]){"/usr/bin/codesign", "--verify", "--strict", "./lazy", NULL}, false) == 0);
    CHECK(run((char *[]){"./lazy", NULL}, false) == 42);

    CHECK(LINK("again", "-j1", "-uuid", "-filelist", "inputs.list") == 0);
    inspect("again", KEEP_DEAD, repeated);
    CHECK(!memcmp(baseline, repeated, sizeof(baseline)));
    CHECK(LINK("stripped", "-uuid", "-map", "stripped.map", "-dead_strip",
               "main.o", "libAnswer.a", "libBridge.a") == 0);
    inspect("stripped", 0, stripped);
    check_map("stripped.map", true);
    CHECK(memcmp(baseline, stripped, sizeof(baseline)) != 0);
    CHECK(run((char *[]){"./stripped", NULL}, false) == 42);

    REJECT("missing.o");
    CHECK(LINK("pruned", "-dead_strip", "missing.o") == 0);
    inspect("pruned", 0, NULL);
    CHECK(run((char *[]){"./pruned", NULL}, false) == 42);

    CHECK(LINK("universal", "universal.o", "libBridge.a", "wide.a") == 0);
    inspect("universal", KEEP_DEAD, NULL);
    CHECK(run((char *[]){"./universal", NULL}, false) == 42);
    CHECK(LINK("selected", "-platform_version", "macos", "12.0", "15.0",
               "-e", "_main", "main.o", "libBridge.a", XC) == 0);
    inspect("selected", KEEP_DEAD, NULL);

    CHECK(LINK("forced", "-force_load", "libBridge.a", "main.o", "libAnswer.a") == 0);
    inspect("forced", KEEP_DEAD | LOAD_BRIDGE, NULL);
    CHECK(LINK("all", "-all_load", "-L.", "-lBridge", "-lAnswer", "main.o") == 0);
    inspect("all", KEEP_DEAD | LOAD_BRIDGE | LOAD_ANSWER, NULL);

    CHECK(LINK("unit.dylib", "-dylib", "-install_name", "@rpath/unit.dylib",
               "--codesign-page-size", "4096", "answer.o") == 0);
    inspect("unit.dylib", DYLIB | SMALL_PAGE, NULL);
    CHECK(LINK("dynamic", "-rpath", "@loader_path", "-dead_strip", "-uuid",
               "main.o", "libBridge.a", "unit.dylib") == 0);
    CHECK(run((char *[]){"./dynamic", NULL}, false) == 42);

    REJECT("main.o", "libBridge.a");
    REJECT("main.o", "broken.a", "libBridge.a", "libAnswer.a");
    REJECT("main.o", "truncated.o", "libBridge.a", "libAnswer.a");
    REJECT("main.o", "broken.fat", "libBridge.a", "libAnswer.a");
    REJECT("foreign.o");
    REJECT("--codesign-page-size", "8192", "main.o", "libBridge.a", "libAnswer.a");
}

static void check_roots(void) {
    /* No loose object references either archive. The entry pulls _bridge,
     * which pulls _answer. Only -u references the second answer member. */
    CHECK(LINK("entry", "-dead_strip", "-uuid", "-no_uuid", "-e", "_bridge",
               "libAnswer.a", "libBridge.a") == 0);
    inspect("entry", NO_UUID, NULL);
    CHECK(LINK("retained", "-e", "_bridge", "-dead_strip", "-u", "_unused_answer",
               "libAnswer.a", "libBridge.a") == 0);
    inspect("retained", LOAD_ANSWER, NULL);
    CHECK(run((char *[]){"./retained", NULL}, false) == 42);
    REJECT("-dead_strip", "-e", "_bridge", "-u", "_absent", "libAnswer.a", "libBridge.a");
    REJECT("-e", "_absent", "libAnswer.a");

    /* Both functions in roots.o are unreferenced. Exporting the public
     * function must not keep its private neighbor in the same section. */
    uint8_t roots[OBJECT];
    object(roots, "_public_root", NULL, UNUSED_BRIDGE, true);
    CHECK(write_file("roots.o", roots, sizeof(roots)));
    CHECK(LINK("local", "-e", "_answer", "-dead_strip", "answer.o", "roots.o") == 0);
    inspect("local", 0, NULL);
    CHECK(LINK("public", "-e", "_answer", "-dead_strip", "-export_dynamic",
               "answer.o", "roots.o") == 0);
    inspect("public", PUBLIC_ROOT, NULL);
    CHECK(LINK("roots.dylib", "-dylib", "-install_name", "@rpath/roots.dylib",
               "-dead_strip", "answer.o", "roots.o") == 0);
    inspect("roots.dylib", DYLIB | PUBLIC_ROOT, NULL);

    CHECK(LINK("searched", "-F.", "-framework", "Unit", "main.o", "libBridge.a") == 0);
    inspect("searched", KEEP_DEAD, NULL);
}

static void check_strip_graph(void) {
    /* The dead branch at +4 becomes padding for the 8-byte-aligned tail.
     * Even with unchanged section size its relocation must disappear. */
    uint8_t obj[OBJECT];
    object(obj, "_main", NULL, 0, true);
    uint32_t next = 1;
    add_symbol(obj, 0, 0x0f, 0, &next, "_main");
    add_symbol(obj, 1, 0x1f, 4, &next, "_gap");
    add_symbol(obj, 2, 0x0f, 8, &next, "_tail");
    add_symbol(obj, 3, 1, 0, &next, "_answer");
    add_symbol(obj, 4, 1, 0, &next, "_absent");
    put32(obj + SYM + 12, 5);
    put32(obj + DYN + 20, 3);
    put32(obj + DYN + 24, 3);
    put32(obj + DYN + 28, 2);
    put32(obj + SEC + 52, 3);
    put32(obj + SEC + 56, RELOC);
    put32(obj + SEC + 60, 2);
    put32(obj + CODE, 0x14000000);
    put32(obj + CODE + 4, 0x14000000);
    put32(obj + CODE + 8, mov_imm(UNUSED_ANSWER));
    put32(obj + RELOC, 4);
    put32(obj + RELOC + 4, 0x2d000004);
    put32(obj + RELOC + 8, 0);
    put32(obj + RELOC + 12, 0x2d000003);
    CHECK(write_file("gap.o", obj, sizeof(obj)));
    REJECT("gap.o", "answer.o");
    CHECK(LINK("aligned", "-dead_strip", "-u", "_tail", "gap.o", "answer.o") == 0);
    inspect("aligned", GAP | LOAD_ANSWER, NULL);
    CHECK(run((char *[]){"./aligned", NULL}, false) == 42);

    /* A cycle must not root itself. Rooting either end keeps both edges. */
    object(obj, "_left", "_right", 0, false);
    CHECK(write_file("left.o", obj, sizeof(obj)));
    object(obj, "_right", "_left", 0, false);
    CHECK(write_file("right.o", obj, sizeof(obj)));
    CHECK(LINK("unrooted", "-dead_strip", "-e", "_answer",
               "answer.o", "left.o", "right.o") == 0);
    inspect("unrooted", DEAD_CYCLE, NULL);
    CHECK(LINK("rooted", "-dead_strip", "-e", "_answer", "-u", "_right",
               "answer.o", "left.o", "right.o") == 0);
    inspect("rooted", LIVE_CYCLE, NULL);
}

static void check_bad_members(void) {
    /* Change only the selected object's bytes, preserving the valid index
     * and the reference from main.o that triggers lazy extraction. */
    static const struct { size_t offset; uint32_t value; } changes[] = {
        {SYMBOLS + 16, OBJECT - STRINGS}, /* name beyond the string table */
        {RELOC + 4, 0x2d000002},         /* nonexistent symbol index */
        {RELOC, 4},                     /* branch beyond the section */
        {SEG + 4, 0}                    /* non-advancing load command */
    };
    size_t size = 0;
    uint8_t *file = read_file("libBridge.a", &size);
    MaArchive *archive = NULL;
    CHECK(file && ma_archive_open((MaBytes){file, size}, &archive) == MA_OK);
    const MaMember *member = archive ? ma_archive_lookup(archive, "_bridge") : NULL;
    CHECK(member && member->bytes.size >= OBJECT);
    if (member && member->bytes.size >= OBJECT) {
        size_t start = (size_t)(member->bytes.data - file);
        for (size_t i = 0; i < sizeof(changes) / sizeof(*changes); ++i) {
            uint8_t *word = file + start + changes[i].offset;
            uint32_t saved = get32(word);
            put32(word, changes[i].value);
            CHECK(write_file("bad-member.a", file, size));
            put32(word, saved);
            REJECT("main.o", "bad-member.a", "libAnswer.a");
        }
    }
    MaArchive *lazy = NULL;
    CHECK(file && ma_archive_open_lazy((MaBytes){file, size}, &lazy) == MA_OK);
    if (archive && lazy) {
        CHECK(ma_archive_symbol_count(archive) == ma_archive_symbol_count(lazy));
        for (size_t i = 0; i < ma_archive_symbol_count(archive); ++i) {
            const char *key = ma_archive_symbol(archive, i, NULL);
            const MaMember *a = ma_archive_lookup(archive, key);
            const MaMember *b = ma_archive_lookup(lazy, key);
            CHECK(a && b && a->header_offset == b->header_offset);
        }
        CHECK(!ma_archive_lookup(lazy, "_absent"));
        const MaMember *unused = ma_archive_lookup(lazy, "_unused_bridge");
        CHECK(unused && unused->bytes.size >= OBJECT);
        if (unused && unused->bytes.size >= OBJECT) {
            /* The index remains valid. Only a forced load needs the bad member. */
            put32(file + (unused->bytes.data - file) + SEG + 4, 0);
            CHECK(write_file("bad-member.a", file, size));
            CHECK(LINK("skipped", "main.o", "bad-member.a", "libAnswer.a") == 0);
            inspect("skipped", KEEP_DEAD, NULL);
            REJECT("-all_load", "main.o", "bad-member.a", "libAnswer.a");
        }
    }
    ma_archive_free(lazy);
    ma_archive_free(archive);
    free(file);
}

static void check_map_aliases(void) {
    REJECT("-map", "invalid", "main.o", "libBridge.a", "libAnswer.a");
    REJECT("-map", "./invalid", "main.o", "libBridge.a", "libAnswer.a");
    size_t size = 0, after_size = 0;
    uint8_t *before = read_file("libBridge.a", &size);
    CHECK(before != NULL);
    CHECK(link("libBridge.a", "alias.map") == 0);
    REJECT("-map", "alias.map", "main.o", "libBridge.a", "libAnswer.a");
    uint8_t *after = read_file("libBridge.a", &after_size);
    CHECK(before && after && size == after_size && !memcmp(before, after, size));
    free(after);
    free(before);
}

static bool cleanup(void) {
    static const char *const files[] = {
        "main.o", "missing.o", "foreign.o", "answer.o", "truncated.o", "broken.a",
        "libBridge.a", "libAnswer.a", "wide.a", "universal.o", "inputs.list", "broken.fat",
        XC "/Info.plist", XC_LIB, "lazy", "lazy.map", "again", "stripped", "stripped.map",
        "pruned", "universal", "selected", "forced", "all", "unit.dylib", "dynamic", "invalid",
        "entry", "retained", "roots.o", "local", "public", "roots.dylib", "searched",
        "gap.o", "aligned", "left.o", "right.o", "unrooted", "rooted",
        "bad-member.a", "alias.map", "skipped"
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); ++i)
        if (unlink(files[i]) && errno != ENOENT) ok = false;
    if (rmdir(XC_DIR) && errno != ENOENT) ok = false;
    if (rmdir(XC) && errno != ENOENT) ok = false;
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 2 || !realpath(argv[1], linker) || access(linker, X_OK)) {
        fprintf(stderr, "usage: %s path/to/rapid-ld\n", argv[0]);
        return 2;
    }
    int original = open(".", O_RDONLY);
    if (original < 0) return 1;
    char directory[] = "./rapid-ld-v2.XXXXXX";
    if (!mkdtemp(directory)) {
        perror("mkdtemp");
        close(original);
        return 1;
    }
    if (chdir(directory)) {
        perror("chdir");
        rmdir(directory);
        close(original);
        return 1;
    }
    bool ready = fixtures();
    CHECK(ready);
    if (ready) {
        check_links();
        check_roots();
        check_strip_graph();
        check_bad_members();
        check_map_aliases();
    }
    CHECK(cleanup());
    int restored = fchdir(original);
    close(original);
    CHECK(!restored && !rmdir(directory));
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
