/* Tests physical iPhone target (PLATFORM_IOS = 2, arm64-ios) support in rapid-ld
 * and tbd_parse. Uses synthetic arm64 Mach-O objects, TBD stubs, and an XCFramework
 * with separate device and simulator slices, so it runs without needing an iPhone.
 * usage: test_ext_rapid_ld_ios path/to/rapid-ld */
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../linker/codesign.h"
#include "../linker/macho_archive.h"
#include "../linker/tbd_parse.h"

#include <errno.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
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

static uint32_t get32be(const uint8_t *p) {
    return (uint32_t)p[3] | (uint32_t)p[2] << 8 |
           (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24;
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

static int run(char *const argv[], bool quiet) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (!pid) {
        if (quiet) {
            if (!freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr))
                _exit(126);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Build a minimal arm64 Mach-O object exporting `name` with optional BRANCH26
 * call to `call`, plus a __LD,__compact_unwind entry so __unwind_info is emitted. */
enum {
    SEG = 32,
    SEC_TEXT = SEG + 72,
    SEC_UNW = SEC_TEXT + 80,
    BUILD = SEC_UNW + 80,
    SYM = BUILD + 24,
    DYN = SYM + 24,
    CODE = DYN + 80,
    UNW = CODE + 16,
    RELOC_TEXT = UNW + 32,
    RELOC_UNW = RELOC_TEXT + 16,
    SYMBOLS = RELOC_UNW + 16,
    STRINGS = SYMBOLS + 64,
    OBJECT = STRINGS + 96
};

static void add_sym(uint8_t *obj, unsigned slot, uint8_t type, uint8_t sect,
                    uint32_t value, uint32_t *next, const char *name) {
    uint8_t *n = obj + SYMBOLS + 16 * slot;
    put32(n, *next);
    n[4] = type;
    n[5] = sect;
    put32(n + 8, value);
    size_t len = strlen(name) + 1;
    memcpy(obj + STRINGS + *next, name, len);
    *next += (uint32_t)len;
}

static size_t make_obj(uint8_t *obj, uint32_t platform, const char *name,
                       const char *call, unsigned ret_val, bool with_unwind) {
    memset(obj, 0, OBJECT);
    uint32_t nsects = with_unwind ? 2 : 1;
    uint32_t seg_size = 72 + 80 * nsects;
    uint32_t build_off = SEG + seg_size;
    uint32_t sym_off = build_off + 24;
    uint32_t dyn_off = sym_off + 24;
    uint32_t cmd_end = dyn_off + 80;

    put32(obj, MH_MAGIC_64);
    put32(obj + 4, CPU_TYPE_ARM64);
    put32(obj + 12, MH_OBJECT);
    put32(obj + 16, 4);
    put32(obj + 20, cmd_end - 32);
    put32(obj + 24, MH_SUBSECTIONS_VIA_SYMBOLS);

    /* LC_SEGMENT_64 */
    put32(obj + SEG, LC_SEGMENT_64);
    put32(obj + SEG + 4, seg_size);
    put32(obj + SEG + 32, (RELOC_TEXT - CODE)); /* vmsize */
    put32(obj + SEG + 40, CODE); /* fileoff */
    put32(obj + SEG + 48, (RELOC_TEXT - CODE)); /* filesize */
    put32(obj + SEG + 56, 7);
    put32(obj + SEG + 60, 7);
    put32(obj + SEG + 64, nsects);

    /* __TEXT,__text */
    uint32_t code_len = call ? 4 : 8;
    memcpy(obj + SEC_TEXT, "__text", 6);
    memcpy(obj + SEC_TEXT + 16, "__TEXT", 6);
    put32(obj + SEC_TEXT + 40, code_len);
    put32(obj + SEC_TEXT + 48, CODE);
    put32(obj + SEC_TEXT + 52, 2);
    if (call) {
        put32(obj + SEC_TEXT + 56, RELOC_TEXT);
        put32(obj + SEC_TEXT + 60, 1);
    }
    put32(obj + SEC_TEXT + 64, UINT32_C(0x80000400)); /* S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS */

    /* __LD,__compact_unwind */
    if (with_unwind) {
        memcpy(obj + SEC_UNW, "__compact_unwind", 16);
        memcpy(obj + SEC_UNW + 16, "__LD", 4);
        put32(obj + SEC_UNW + 32, 0x10); /* addr after __text */
        put32(obj + SEC_UNW + 40, 32);
        put32(obj + SEC_UNW + 48, UNW);
        put32(obj + SEC_UNW + 52, 3);
        put32(obj + SEC_UNW + 56, RELOC_UNW);
        put32(obj + SEC_UNW + 60, 1);
        put32(obj + SEC_UNW + 64, S_ATTR_DEBUG);
    }

    /* LC_BUILD_VERSION */
    put32(obj + build_off, LC_BUILD_VERSION);
    put32(obj + build_off + 4, 24);
    put32(obj + build_off + 8, platform);
    put32(obj + build_off + 12, 0x00110000u); /* 17.0 */
    put32(obj + build_off + 16, 0x001b0300u); /* 27.3 */

    /* LC_SYMTAB */
    uint32_t nsyms = call ? 2 : 1;
    put32(obj + sym_off, LC_SYMTAB);
    put32(obj + sym_off + 4, 24);
    put32(obj + sym_off + 8, SYMBOLS);
    put32(obj + sym_off + 12, nsyms);
    put32(obj + sym_off + 16, STRINGS);
    put32(obj + sym_off + 20, 96);

    /* LC_DYSYMTAB */
    put32(obj + dyn_off, LC_DYSYMTAB);
    put32(obj + dyn_off + 4, 80);
    put32(obj + dyn_off + 8, 0);              /* ilocalsym */
    put32(obj + dyn_off + 12, 0);             /* nlocalsym */
    put32(obj + dyn_off + 16, 0);             /* iextdefsym */
    put32(obj + dyn_off + 20, 1);             /* nextdefsym */
    put32(obj + dyn_off + 24, 1);             /* iundefsym */
    put32(obj + dyn_off + 28, call ? 1 : 0);  /* nundefsym */

    /* Instructions */
    if (call) {
        put32(obj + CODE, 0x14000000u); /* b target */
        put32(obj + RELOC_TEXT, 0);
        put32(obj + RELOC_TEXT + 4, 1 | (1u << 24) | (2u << 25) | (1u << 27) | (2u << 28)); /* ARM64_RELOC_BRANCH26 */
    } else {
        put32(obj + CODE, 0x52800000u | (ret_val << 5)); /* mov w0, #ret_val */
        put32(obj + CODE + 4, 0xd65f03c0u);              /* ret */
    }

    /* Compact unwind entry (frameless leaf) */
    if (with_unwind) {
        put32(obj + UNW + 8, code_len);
        put32(obj + UNW + 12, 0x02000000u); /* UNWIND_ARM64_MODE_FRAMELESS */
        put32(obj + RELOC_UNW, 0);
        put32(obj + RELOC_UNW + 4, 0 | (3u << 25) | (1u << 27) | (0u << 28)); /* ARM64_RELOC_UNSIGNED -> sym 0 */
    }

    /* Symbols */
    uint32_t next = 1;
    add_sym(obj, 0, N_EXT | N_SECT, 1, 0, &next, name);
    if (call) add_sym(obj, 1, N_EXT, 0, 0, &next, call);
    return OBJECT;
}

typedef struct {
    uint32_t filetype, platform, minos, sdk;
    bool has_uuid, has_cs, has_unwind;
    uint8_t uuid[16];
    uint32_t cs_off, cs_size, page_shift;
} Info;

static void inspect(const char *path, Info *out) {
    memset(out, 0, sizeof(*out));
    size_t sz = 0;
    uint8_t *buf = read_file(path, &sz);
    CHECK(buf != NULL && sz >= 32);
    if (!buf) return;
    CHECK(get32(buf) == MH_MAGIC_64);
    CHECK(get32(buf + 4) == CPU_TYPE_ARM64);
    out->filetype = get32(buf + 12);
    uint32_t ncmds = get32(buf + 16);
    uint32_t pos = 32;
    for (uint32_t i = 0; i < ncmds; ++i) {
        uint32_t cmd = get32(buf + pos);
        uint32_t cmdsize = get32(buf + pos + 4);
        CHECK(cmdsize >= 8 && pos + cmdsize <= sz);
        if (cmd == LC_BUILD_VERSION) {
            out->platform = get32(buf + pos + 8);
            out->minos = get32(buf + pos + 12);
            out->sdk = get32(buf + pos + 16);
        } else if (cmd == LC_UUID && cmdsize == 24) {
            out->has_uuid = true;
            memcpy(out->uuid, buf + pos + 8, 16);
        } else if (cmd == LC_CODE_SIGNATURE && cmdsize == 16) {
            out->has_cs = true;
            out->cs_off = get32(buf + pos + 8);
            out->cs_size = get32(buf + pos + 12);
        } else if (cmd == LC_SEGMENT_64 && cmdsize >= 72) {
            uint32_t nsects = get32(buf + pos + 64);
            for (uint32_t j = 0; j < nsects; ++j) {
                const uint8_t *s = buf + pos + 72 + (size_t)j * 80;
                if (!strncmp((const char *)s, "__unwind_info", 16) &&
                    !strncmp((const char *)s + 16, "__TEXT", 16))
                    out->has_unwind = true;
            }
        }
        pos += cmdsize;
    }
    if (out->has_cs && out->cs_off + 12 <= sz) {
        /* Locate CSMAGIC_CODEDIRECTORY inside CSMAGIC_EMBEDDED_SIGNATURE */
        const uint8_t *sb = buf + out->cs_off;
        if (get32be(sb) == 0xfade0cc0u) {
            uint32_t count = get32be(sb + 8);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t type = get32be(sb + 12 + i * 8);
                uint32_t off = get32be(sb + 16 + i * 8);
                if (type == 0 && out->cs_off + off + 40 <= sz) {
                    const uint8_t *cd = sb + off;
                    if (get32be(cd) == 0xfade0c02u) out->page_shift = cd[39];
                }
            }
        }
    }
    free(buf);
}

static void test_tbd_matching(void) {
    static const char stub[] =
        "{\n"
        "  \"main_library\": {\n"
        "    \"exported_symbols\": [\n"
        "      {\"targets\":[\"arm64-ios\"],\"text\":{\"global\":[\"_device_only\"]}},\n"
        "      {\"targets\":[\"arm64-ios-simulator\"],\"text\":{\"global\":[\"_sim_only\"]}},\n"
        "      {\"targets\":[\"arm64-ios\",\"arm64-ios-simulator\"],\"text\":{\"global\":[\"_shared\"]}}\n"
        "    ],\n"
        "    \"install_names\": [{\"name\":\"/usr/lib/libDevTest.dylib\"}],\n"
        "    \"target_info\": [{\"target\":\"arm64-ios\"},{\"target\":\"arm64-ios-simulator\"}]\n"
        "  },\n"
        "  \"tapi_tbd_version\": 5\n"
        "}\n";
    static const char *const ios_targets[] = {"arm64-ios", "arm64-apple-ios"};
    for (size_t i = 0; i < 2; ++i) {
        TbdIndex *tbd = tbd_create(ios_targets[i], 0x00110000u);
        CHECK(tbd != NULL);
        if (!tbd) continue;
        size_t off = 0;
        CHECK(tbd_parse(tbd, stub, sizeof(stub) - 1, &off) == TBD_OK);
        CHECK(tbd_lookup_sym(tbd, "_device_only", NULL));
        CHECK(tbd_lookup_sym(tbd, "_shared", NULL));
        CHECK(!tbd_lookup_sym(tbd, "_sim_only", NULL));
        tbd_free(tbd);
    }

    static const char arm64e_stub[] =
        "{\n"
        "  \"main_library\": {\n"
        "    \"exported_symbols\": [\n"
        "      {\"targets\":[\"arm64e-ios\"],\"text\":{\"global\":[\"_dev_e\"]}}\n"
        "    ],\n"
        "    \"install_names\": [{\"name\":\"/usr/lib/libDevE.dylib\"}],\n"
        "    \"target_info\": [{\"target\":\"arm64e-ios\"}]\n"
        "  },\n"
        "  \"tapi_tbd_version\": 5\n"
        "}\n";
    TbdIndex *te = tbd_create("arm64-apple-ios", 0x00110000u);
    CHECK(te != NULL);
    if (te) {
        size_t off = 0;
        CHECK(tbd_parse(te, arm64e_stub, sizeof(arm64e_stub) - 1, &off) == TBD_OK);
        CHECK(tbd_lookup_sym(te, "_dev_e", NULL));
        tbd_free(te);
    }
}

static void test_link_device_targets(void) {
    uint8_t obj[OBJECT];
    CHECK(write_file("main.o", obj, make_obj(obj, 2, "_main", "_device_only", 0, true)));
    CHECK(write_file("main_sim.o", obj, make_obj(obj, 2, "_main", "_sim_only", 0, false)));
    CHECK(write_file("main_xc.o", obj, make_obj(obj, 2, "_main", "_xc_dev", 0, true)));
    CHECK(write_file("dev_lib.o", obj, make_obj(obj, 2, "_xc_dev", NULL, 7, true)));
    CHECK(write_file("sim_lib.o", obj, make_obj(obj, 7, "_xc_sim", NULL, 9, false)));

    static const char stub[] =
        "{\n"
        "  \"main_library\": {\n"
        "    \"exported_symbols\": [\n"
        "      {\"targets\":[\"arm64-ios\"],\"text\":{\"global\":[\"_device_only\"]}},\n"
        "      {\"targets\":[\"arm64-ios-simulator\"],\"text\":{\"global\":[\"_sim_only\"]}}\n"
        "    ],\n"
        "    \"install_names\": [{\"name\":\"/usr/lib/libDevTest.dylib\"}],\n"
        "    \"target_info\": [{\"target\":\"arm64-ios\"},{\"target\":\"arm64-ios-simulator\"}]\n"
        "  },\n"
        "  \"tapi_tbd_version\": 5\n"
        "}\n";
    CHECK(write_file("libDevTest.tbd", stub, sizeof(stub) - 1));

    /* --platform ios --minos 17.0 --sdk 27.3 with TBD slice selection & unwind */
    CHECK(run((char *[]){linker, "--platform", "ios", "--minos", "17.0", "--sdk", "27.3",
                         "--identifier", "dev_test", "-j1", "main.o", "libDevTest.tbd", "-o", "dev_j1", NULL}, false) == 0);
    CHECK(run((char *[]){linker, "--platform", "ios", "--minos", "17.0", "--sdk", "27.3",
                         "--identifier", "dev_test", "-j4", "main.o", "libDevTest.tbd", "-o", "dev_j4", NULL}, false) == 0);
    Info j1, j4;
    inspect("dev_j1", &j1);
    inspect("dev_j4", &j4);
    CHECK(j1.filetype == MH_EXECUTE);
    CHECK(j1.platform == 2);
    CHECK(j1.minos == 0x00110000u);
    CHECK(j1.sdk == 0x001b0300u);
    CHECK(j1.has_uuid && j4.has_uuid && !memcmp(j1.uuid, j4.uuid, 16));
    CHECK(j1.has_cs && j1.page_shift == 14); /* 16384-byte default pages */
    CHECK(j1.has_unwind);
    CHECK(run((char *[]){"/usr/bin/codesign", "--verify", "--strict", "dev_j1", NULL}, false) == 0);
    CHECK(run((char *[]){"/usr/bin/xcrun", "llvm-objdump", "--macho", "--unwind-info", "dev_j1", NULL}, true) == 0);
    CHECK(run((char *[]){"/usr/bin/xcrun", "dyld_info", "-validate_only", "dev_j1", NULL}, true) == 0);

    /* Simulator-only symbol in TBD must NOT satisfy --platform ios */
    CHECK(run((char *[]){linker, "--platform", "ios", "--minos", "17.0", "--sdk", "27.3",
                         "main_sim.o", "libDevTest.tbd", "-o", "bad_sim", NULL}, true) != 0);

    /* -platform_version ios / iphoneos / 2 and -iphoneos_version_min */
    const char *const forms[][4] = {
        {"-platform_version", "ios", "18.0", "27.3"},
        {"-platform_version", "iphoneos", "18.0", "27.3"},
        {"-platform_version", "2", "18.0", "27.3"},
    };
    for (size_t i = 0; i < 3; ++i) {
        char out[32];
        snprintf(out, sizeof(out), "dev_pv_%zu", i);
        CHECK(run((char *[]){linker, (char *)forms[i][0], (char *)forms[i][1],
                             (char *)forms[i][2], (char *)forms[i][3],
                             "main.o", "libDevTest.tbd", "-o", out, NULL}, false) == 0);
        Info im;
        inspect(out, &im);
        CHECK(im.platform == 2 && im.minos == 0x00120000u && im.sdk == 0x001b0300u);
        CHECK(im.page_shift == 14);
    }
    CHECK(run((char *[]){linker, "-iphoneos_version_min", "18.2",
                         "main.o", "libDevTest.tbd", "-o", "dev_min", NULL}, false) == 0);
    {
        Info im;
        inspect("dev_min", &im);
        CHECK(im.platform == 2 && im.minos == 0x00120200u);
    }

    /* Device dylib */
    CHECK(run((char *[]){linker, "--platform", "ios", "--minos", "17.0", "--sdk", "27.3",
                         "-dylib", "-install_name", "@rpath/libdev.dylib",
                         "dev_lib.o", "-o", "libdev.dylib", NULL}, false) == 0);
    Info dl;
    inspect("libdev.dylib", &dl);
    CHECK(dl.filetype == MH_DYLIB && dl.platform == 2 && dl.page_shift == 14 && dl.has_unwind);
    CHECK(run((char *[]){"/usr/bin/codesign", "--verify", "--strict", "libdev.dylib", NULL}, false) == 0);
    CHECK(run((char *[]){"/usr/bin/xcrun", "dyld_info", "-validate_only", "libdev.dylib", NULL}, true) == 0);

    /* XCFramework slice selection: picks ios-arm64 (device), not ios-arm64-simulator */
    CHECK(mkdir("Mix.xcframework", 0755) == 0);
    CHECK(mkdir("Mix.xcframework/ios-arm64", 0755) == 0);
    CHECK(mkdir("Mix.xcframework/ios-arm64-simulator", 0755) == 0);
    CHECK(rename("dev_lib.o", "Mix.xcframework/ios-arm64/libmix.o") == 0);
    CHECK(rename("sim_lib.o", "Mix.xcframework/ios-arm64-simulator/libmix.o") == 0);
    static const char info_plist[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict><key>AvailableLibraries</key><array>\n"
        "<dict><key>LibraryIdentifier</key><string>ios-arm64</string>"
        "<key>LibraryPath</key><string>libmix.o</string>"
        "<key>SupportedPlatform</key><string>ios</string>"
        "<key>SupportedArchitectures</key><array><string>arm64</string></array></dict>\n"
        "<dict><key>LibraryIdentifier</key><string>ios-arm64-simulator</string>"
        "<key>LibraryPath</key><string>libmix.o</string>"
        "<key>SupportedPlatform</key><string>ios</string>"
        "<key>SupportedPlatformVariant</key><string>simulator</string>"
        "<key>SupportedArchitectures</key><array><string>arm64</string></array></dict>\n"
        "</array></dict></plist>\n";
    CHECK(write_file("Mix.xcframework/Info.plist", info_plist, sizeof(info_plist) - 1));
    CHECK(run((char *[]){linker, "--platform", "ios", "--minos", "17.0", "--sdk", "27.3",
                         "main_xc.o", "Mix.xcframework", "-o", "dev_xc", NULL}, false) == 0);
    Info xc;
    inspect("dev_xc", &xc);
    CHECK(xc.platform == 2 && xc.has_cs && xc.page_shift == 14 && xc.has_unwind);
    CHECK(run((char *[]){"/usr/bin/codesign", "--verify", "--strict", "dev_xc", NULL}, false) == 0);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s path/to/rapid-ld\n", argv[0]);
        return 2;
    }
    if (!realpath(argv[1], linker)) {
        perror(argv[1]);
        return 2;
    }
    char dir[] = "/tmp/rapid-ld-ios.XXXXXX";
    if (!mkdtemp(dir) || chdir(dir)) {
        perror("mkdtemp");
        return 2;
    }
    test_tbd_matching();
    test_link_device_targets();
    char cmd[PATH_MAX + 32];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    if (system(cmd) != 0) perror("cleanup");
    printf("rapid-ld-ios: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
