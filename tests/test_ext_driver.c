/* Compile this standalone test and pass the driver path as its first argument, and the images of the macOS and the iOS
 * SDK as the second and the third. With them everything is checked on both paths, without them on the older one alone.
 * Only the module used to type-check the caller comes from the reference compiler. */
#define _DARWIN_C_SOURCE
#include "../compiler/macho_emit.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static char compiler_path[PATH_MAX];
static bool older = true;                     /* the path that is being checked */
static const char *images[2];                 /* of macOS and iOS */

static void fail_check(int line, const char *check) {
    fprintf(stderr, "line %d: %s\n", line, check);
    FILE *f = fopen("error.txt", "rb");
    if (f) {
        char linebuf[512];
        while (fgets(linebuf, sizeof(linebuf), f)) fputs(linebuf, stderr);
        fclose(f);
    }
    exit(1);
}

#define CHECK(c) do { if (!(c)) fail_check(__LINE__, #c); } while (0)

typedef struct { unsigned char *data; size_t length; } FileImage;

static FileImage read_image(const char *path) {
    FILE *file = fopen(path, "rb");
    CHECK(file && !fseek(file, 0, SEEK_END));
    long length = ftell(file);
    CHECK(length >= 0 && !fseek(file, 0, SEEK_SET));
    FileImage img = {malloc((size_t)length + 1), (size_t)length};
    CHECK(img.data && fread(img.data, 1, img.length, file) == img.length);
    img.data[img.length] = 0;
    CHECK(fclose(file) == 0);
    return img;
}

static void expect_text(const char *path, const char *text) {
    FileImage data = read_image(path);
    if (!strstr((const char *)data.data, text)) fprintf(stderr, "%s has no '%s':\n%.2000s\n", path, text, (const char *)data.data);
    CHECK(strstr((const char *)data.data, text) != NULL);
    free(data.data);
}

static void put_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fputs(text, f) >= 0 && !fclose(f));
}

static void expect_same(const char *first, const char *second) {
    FileImage a = read_image(first), b = read_image(second);
    CHECK(a.length == b.length && !memcmp(a.data, b.data, a.length));
    free(a.data);
    free(b.data);
}

static void check_writer(void) {
    MeBuilder m;
    me_init(&m);
    m.subsections_via_symbols = true;
    uint32_t code = S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS;
    int text = me_sec(&m, "__TEXT", "__text", 2, code);
    int extra = me_sec(&m, "__TEXT", "__extra", 4, code);
    int data = me_sec(&m, "__DATA", "__const", 3, S_REGULAR);
    CHECK(text == 0 && extra == 1 && data == 2);
    /* Deliberately interleave the symbol groups. Output must remap indices
     * without modifying the input, even on a second write. */
    CHECK(me_undef(&m, "_other") == 0);
    CHECK(me_def_here(&m, "_entry", text, true, false, false) == 1);
    me_emit_bl(&m, text, "_other");
    me_emit_u32(&m, text, 0xd65f03c0u);
    me_emit_u32(&m, extra, 0x14000002u);
    me_emit_u32(&m, extra, 42);
    me_emit_u32(&m, extra, 0xd65f03c0u);
    CHECK(me_add_data_in_code(&m, extra, 4, 4, DICE_KIND_DATA));
    CHECK(me_def_here(&m, "l_base", data, false, false, false) == 2);
    me_emit_rel32(&m, data, "_other", "l_base", 0);
    me_emit_ptr(&m, data, "_entry");
    CHECK(me_add_framework(&m, "Sample"));
    CHECK(me_add_library(&m, "z") && me_add_library(&m, "z"));
    CHECK(me_ok(&m) && !me_error(&m));
    const uint32_t platforms[] = {PLATFORM_MACOS, PLATFORM_MACOS, PLATFORM_IOS, PLATFORM_IOSSIMULATOR};
    uint8_t first[2048], bytes[2048];
    size_t original = 0;
    for (size_t i = 0; i < sizeof(platforms) / sizeof(*platforms); i++) {
        const char *path = "writer.o";
        uint32_t minos = i < 2 ? 0x000e0000u : 0x00110000u;
        CHECK(me_write_obj_plat(&m, path, platforms[i], minos, 0x001b0300u));
        CHECK(m.secs[text].rels[0].r_symbolnum == 0);
        CHECK(m.secs[data].rels[0].r_type == ARM64_RELOC_SUBTRACTOR);
        CHECK(m.secs[data].rels[0].r_symbolnum == 2);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        size_t n = fread(bytes, 1, sizeof(bytes), f);
        CHECK(n >= sizeof(struct mach_header_64) && feof(f) && !ferror(f));
        CHECK(fclose(f) == 0 && remove(path) == 0);
        if (!i) { original = n; memcpy(first, bytes, n); }
        if (i == 1) CHECK(n == original && !memcmp(first, bytes, n));
        struct mach_header_64 mh;
        memcpy(&mh, bytes, sizeof(mh));
        CHECK(mh.magic == MH_MAGIC_64 && mh.cputype == CPU_TYPE_ARM64 && mh.filetype == MH_OBJECT);
        CHECK((mh.flags & MH_SUBSECTIONS_VIA_SYMBOLS) && mh.sizeofcmds <= n - sizeof(mh));
        size_t at = sizeof(mh);
        unsigned seen = 0;
        for (uint32_t k = 0; k < mh.ncmds; k++) {
            struct load_command lc;
            CHECK(at <= n && sizeof(lc) <= n - at);
            memcpy(&lc, bytes + at, sizeof(lc));
            CHECK(lc.cmdsize && !(lc.cmdsize & 7) && lc.cmdsize <= n - at);
            if (lc.cmd == LC_BUILD_VERSION) {
                struct build_version_command bv;
                CHECK(lc.cmdsize == sizeof(bv));
                memcpy(&bv, bytes + at, sizeof(bv));
                CHECK(bv.platform == platforms[i] && bv.minos == minos && bv.sdk == 0x001b0300u);
                seen |= 1;
            } else if (lc.cmd == LC_LINKER_OPTION) {
                struct linker_option_command option;
                CHECK(lc.cmdsize >= sizeof(option));
                memcpy(&option, bytes + at, sizeof(option));
                const char *args = (const char *)bytes + at + sizeof(option);
                size_t size = lc.cmdsize - sizeof(option);
                if (option.count == 2) {
                    static const char framework[] = "-framework\0Sample";
                    CHECK(size >= sizeof(framework) && !memcmp(args, framework, sizeof(framework)));
                    seen |= 2;
                } else {
                    CHECK(option.count == 1 && size >= 4 && !memcmp(args, "-lz", 4));
                    seen |= 4;
                }
            } else if (lc.cmd == LC_DATA_IN_CODE) {
                struct linkedit_data_command cmd;
                struct data_in_code_entry e;
                CHECK(lc.cmdsize == sizeof(cmd));
                memcpy(&cmd, bytes + at, sizeof(cmd));
                CHECK(cmd.datasize == sizeof(e) && cmd.dataoff <= n - sizeof(e));
                memcpy(&e, bytes + cmd.dataoff, sizeof(e));
                CHECK(e.offset == 20 && e.length == 4 && e.kind == DICE_KIND_DATA);
                seen |= 8;
            } else if (lc.cmd == LC_SEGMENT_64) {
                struct section_64 sections[3];
                CHECK(lc.cmdsize == sizeof(struct segment_command_64) + sizeof(sections));
                memcpy(sections, bytes + at + sizeof(struct segment_command_64), sizeof(sections));
                CHECK(sections[extra].addr == 16 && sections[extra].size == 12);
                struct relocation_info r[3];
                CHECK(sections[data].nreloc == 3 && sections[data].reloff <= n - sizeof(r));
                memcpy(r, bytes + sections[data].reloff, sizeof(r));
                CHECK(r[0].r_address == 4 && r[0].r_symbolnum == 1);
                CHECK(r[1].r_address == 0 && r[1].r_type == ARM64_RELOC_SUBTRACTOR && r[1].r_symbolnum == 0);
                CHECK(r[2].r_address == 0 && r[2].r_type == ARM64_RELOC_UNSIGNED && r[2].r_symbolnum == 2);
                seen |= 16;
            }
            at += lc.cmdsize;
        }
        CHECK(seen == 31 && mh.ncmds == 7 && at == sizeof(mh) + mh.sizeofcmds);
    }
    CHECK(!me_write_obj_plat(&m, "bad.o", 0, 0, 0));
    CHECK(!me_add_data_in_code(&m, extra, 7, 4, DICE_KIND_DATA));
    CHECK(!me_ok(&m) && me_error(&m) && !me_write_obj(&m, "bad.o", 0, 0));
    me_free(&m);
    me_init(&m);
    text = me_sec(&m, "__TEXT", "__text", 2, code);
    CHECK(me_emit(&m, text, NULL, SIZE_MAX) == SIZE_MAX && !me_ok(&m));
    me_free(&m);
    me_init(&m);
    text = me_sec(&m, "__TEXT", "__text", 2, code);
    me_emit_b_ph(&m, text);
    me_patch_b(&m, text, SIZE_MAX, 0);
    CHECK(!me_ok(&m));
    me_free(&m);
    me_init(&m);
    data = me_sec(&m, "__DATA", "__const", 3, S_REGULAR);
    int sym = me_def_here(&m, "l_only", data, false, false, false);
    me_emit_u32(&m, data, 0);
    me_add_reloc(&m, data, 0, sym, 0, 2, 1, ARM64_RELOC_SUBTRACTOR);
    CHECK(!me_write_obj(&m, "bad.o", 0, 0));
    me_free(&m);
    me_init(&m);
    for (int i = 0; i < ME_MAX_SECS; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "__s%d", i);
        CHECK(me_sec(&m, "__DATA", name, 0, S_REGULAR) == i);
    }
    CHECK(me_sec(&m, "__DATA", "__overflow", 0, S_REGULAR) == -1 && !me_ok(&m));
    me_free(&m);
}

static void invoke(char *const args[], int expected) {
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    int flags = O_CREAT | O_WRONLY | O_TRUNC;
    CHECK(!posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "output.txt", flags, 0600));
    CHECK(!posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "error.txt", flags, 0600));
    pid_t pid;
    CHECK(!posix_spawnp(&pid, "timeout", &actions, NULL, args, environ));
    CHECK(!posix_spawn_file_actions_destroy(&actions));
    int status = 0;
    pid_t child;
    do child = waitpid(pid, &status, 0); while (child < 0 && errno == EINTR);
    if (child != pid || !WIFEXITED(status) || WEXITSTATUS(status) != expected) {
        for (size_t i = 0; args[i]; ++i) fprintf(stderr, "%s ", args[i]);
        fprintf(stderr, "(status %d, expected %d)\n", status, expected);
        fail_check(__LINE__, "unexpected process result");
    }
}

#define RUN(status, ...) invoke((char *const[]){"timeout", "5", __VA_ARGS__, NULL}, status)
/* Optimization is closed on the new path, so there it is checked that the rest does not depend on it. */
#define LEVEL(level) (older ? (level) : "-Onone")
/* Every object of the stock compiler asks for five libraries by itself. So do those of the new path. */
#define HINTS(on_older, on_stock) (older ? (on_older) : (on_stock))
#define WITH(status, os, ...) \
    RUN(status, compiler_path, "-swift-version", "6", older ? "--one=off" : "--one=only", older ? "-Onone" : "--one-open=all", \
        older ? "-Onone" : "--sdk-image", older ? "-Onone" : images[os], __VA_ARGS__)
enum { MACOS, PHONE };
#define COMPILE(os, ...) WITH(0, os, __VA_ARGS__)

static void check_object(const char *path, uint32_t platform, uint32_t minos,
                         uint32_t sdk, unsigned options, bool debug) {
    FileImage image = read_image(path);
    CHECK(image.length >= sizeof(struct mach_header_64));
    const struct mach_header_64 *h = (const void *)image.data;
    CHECK(h->magic == MH_MAGIC_64 && h->cputype == CPU_TYPE_ARM64 && h->filetype == MH_OBJECT);
    CHECK(h->sizeofcmds <= image.length - sizeof(*h));
    size_t cursor = sizeof(*h);
    unsigned build = 0, hints = 0;
    bool line = false;
    for (uint32_t i = 0; i < h->ncmds; ++i) {
        CHECK(cursor + sizeof(struct load_command) <= image.length && cursor % 8 == 0);
        const struct load_command *lc = (const void *)(image.data + cursor);
        CHECK(lc->cmdsize >= sizeof(*lc) && lc->cmdsize <= image.length - cursor);
        if (lc->cmd == LC_BUILD_VERSION) {
            const struct build_version_command *v = (const void *)lc;
            CHECK(lc->cmdsize >= sizeof(*v));
            CHECK(v->platform == platform && v->minos == minos && v->sdk == sdk);
            ++build;
        } else if (lc->cmd == LC_LINKER_OPTION) {
            ++hints;
        } else if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const void *)lc;
            const struct section_64 *sections = (const void *)(seg + 1);
            CHECK(lc->cmdsize >= sizeof(*seg) &&
                  seg->nsects <= (lc->cmdsize - sizeof(*seg)) / sizeof(*sections));
            for (uint32_t k = 0; k < seg->nsects; ++k) {
                if (!strncmp(sections[k].sectname, "__debug_line", 16))
                    line = sections[k].size > 0;
            }
        }
        cursor += lc->cmdsize;
    }
    CHECK(cursor == sizeof(*h) + h->sizeofcmds && build == 1 && hints == options && line == debug);
    free(image.data);
}

/* The new path reads the declarations of a real SDK and refuses one that they do not belong to. */
static void check_made_up_sdk(void) {
    /* No SDK path assumptions. An unversioned directory can be the target
     * of a versioned symlink, and settings can carry a newer patch level. */
    CHECK(!mkdir("Host.sdk", 0700) && !symlink("Host.sdk", "Host27.1.sdk"));
    put_text("Host.sdk/SDKSettings.json",
             "{\"Target\":{\"Version\":\"1.0\"},\"Version\" : \"27.2.9\"}");
    put_text("Host.sdk/Included.h", "extern long plusTwo(long n);\n");
    put_text("Bridge.h", "#include <Included.h>\n");
    put_text("Use.swift", "public func hall(_ v: Int) -> Int { plusTwo(v) }\n");
    COMPILE(MACOS, "-target", "arm64-unknown-macosx15", "-sdk", "Host27.1.sdk", "-Xcc", "-I",
            "-Xcc", "Host.sdk", "-import-objc-header", "Bridge.h", "-parse-as-library",
            "-emit-objc-header-path", "Use.h", "-Osize", "-c", "Use.swift");
    check_object("Use.o", PLATFORM_MACOS, 0xf0000, 0x1b0209, HINTS(0, 5), false);
    expect_text("Use.h", "#ifndef");
    RUN(0, "nm", "Use.o");
    expect_text("output.txt", "U _plusTwo");
    CHECK(!unlink("Host.sdk/SDKSettings.json") && !unlink("Host.sdk/Included.h"));
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-sdk", "Host27.1.sdk",
            "-parse-as-library", "-Osize", "-c", "-o", "Small.o", "Second.swift");
    check_object("Small.o", PLATFORM_MACOS, 0xe0000, 0x1b0100, HINTS(0, 5), false);
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-sdk", "Host27.1.sdk",
            "-parse-as-library", "-O", "-c", "-o", "Fast.o", "Second.swift");
    struct stat small, fast;
    CHECK(!stat("Small.o", &small) && !stat("Fast.o", &fast) && small.st_size < fast.st_size);
    CHECK(!unlink("Host27.1.sdk") && !rmdir("Host.sdk"));
}

static void check_cli(void) {
    put_text("First item.swift", "public func answer(_ n: Int) -> Int { n + 10 }\n");
    put_text("Second.swift", "\npublic func second() -> Int { 42 }\n");
    put_text("input list", "First item.swift\r\nSecond.swift\r\n");
    char text[1024];
    snprintf(text, sizeof text, "// compilation options\n%s -g -D ACTIVE -module-name Core -c\n"
             "-parse-as-library -Xfrontend -enable-testing -Xcc -I -Xcc . -F. -Xfrontend -filelist "
             "-Xfrontend \"input list\"\n", LEVEL("-Osize"));
    put_text("settings.rsp", text);
    put_text("build.rsp", "@settings.rsp -target arm64-unknown-ios26.2-simulator --sdk 27.3 "
             "-emit-module -emit-objc-header -framework Unseen -lunseen -Xfrontend -framework -Xfrontend SwiftUI -Xfrontend -lswiftCore -j 4\n");
    COMPILE(PHONE, "@build.rsp");
    expect_text("output.txt", "OK\tFirst item.swift\nOK\tSecond.swift\n");
    expect_text("Core.rapidmod", "RMOD");
    CHECK(access("Core-Swift.h", R_OK) == 0);
    check_object("First item.o", PLATFORM_IOSSIMULATOR, 0x1a0200, 0x1b0300, HINTS(2, 6), true);
    check_object("Second.o", PLATFORM_IOSSIMULATOR, 0x1a0200, 0x1b0300, HINTS(2, 6), true);
    CHECK(!rename("First item.o", "parallel.o") && !rename("Core.rapidmod", "parallel.rapidmod"));
    COMPILE(PHONE, "@build.rsp", "-j1");
    expect_same("parallel.o", "First item.o");
    expect_same("parallel.rapidmod", "Core.rapidmod");
    RUN(0, "dwarfdump", "--verify", "Second.o");
    RUN(0, "dwarfdump", "--debug-line", "Second.o");
    expect_text("output.txt", "Second.swift");

    COMPILE(PHONE, "-parse-as-library", "-target", "arm64-unknown-ios18.2.1", "-Onone",
            "--sdk", "27.3", "-c", "-o", "Device.o", "Second.swift");
    check_object("Device.o", PLATFORM_IOS, 0x120201, 0x1b0300, HINTS(0, 5), false);
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-emit-module", "-module-name", "Core", "-o", "Only.rapidmod", "-filelist", "input list");
    expect_text("Only.rapidmod", "RMOD");

    put_text("batch.tsv", "# two inputs\nFirst item.swift\tOne.o\nSecond.swift\tTwo.o\n");
    COMPILE(MACOS, "--target", "macos", "--module-name", "Core", "--batch", "batch.tsv", "-j4",
            "--minos", "14.0", "--sdk", "27.3", LEVEL("-O"), "-g");
    expect_text("output.txt", "OK\tFirst item.swift\nOK\tSecond.swift\n");
    check_object("One.o", PLATFORM_MACOS, 0xe0000, 0x1b0300, HINTS(0, 5), true);
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-module-name", "Core", "-parse-as-library",
            "-filelist", "input list", "-c", "-j", "1", "--sdk", "27.3", LEVEL("-O"), "-g");
    expect_same("One.o", "First item.o");
    expect_same("Two.o", "Second.o");

    RUN(0, "swiftc", "-swift-version", "6", "-warnings-as-errors", "-parse-as-library",
        "-emit-module", "-module-name", "Core", "First item.swift", "Second.swift");
    put_text("Client.swift", "import Core\nprecondition(answer(32) == 42)\nprecondition(second() == 42)\n");
    RUN(0, "swiftc", "-swift-version", "6", "-warnings-as-errors", "-I.", "Client.swift",
        "One.o", "Two.o", "-o", "client");
    RUN(0, "./client");

    if (older) check_made_up_sdk();

    put_text("Flags.swift", "#if C_ONLY\npublic func incorrect() -> Int { 2 }\n"
             "#else\npublic func correct() -> Int { 1 }\n#endif\n");
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-parse-as-library", "-Xcc", "-DC_ONLY", "-c", "Flags.swift");
    RUN(0, "nm", "Flags.o");
    expect_text("output.txt", "7correct");
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-parse-as-library", "-DC_ONLY", "-c", "Flags.swift");
    RUN(0, "nm", "Flags.o");
    expect_text("output.txt", "9incorrect");
}

static bool contains_bytes(const char *path, const char *needle) {
    FileImage image = read_image(path);
    size_t n = strlen(needle);
    bool found = false;
    for (size_t i = 0; i + n <= image.length; ++i) {
        if (!memcmp(image.data + i, needle, n)) { found = true; break; }
    }
    free(image.data);
    return found;
}

static void check_visibility(void) {
    put_text("Visibility.swift", "public func published() -> Int { 7 }\n"
             "func internalOnly() -> Int { 9 }\nprivate func secretInt() -> Int { 3 }\n"
             "struct LocalType { public func method() -> Int { 5 } }\n");
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-module-name", "Access", "-emit-module-path", "public.rapidmod",
            "-parse-as-library", "-c", "Visibility.swift", "-o", "public.o");
    COMPILE(MACOS, "-target", "arm64-unknown-macosx14", "-module-name", "Access", "-emit-module-path", "testing.rapidmod",
            "-parse-as-library", "-c", "Visibility.swift", "-o", "testing.o", "-enable-testing");
    CHECK(contains_bytes("public.rapidmod", "published"));
    CHECK(!contains_bytes("public.rapidmod", "internalOnly"));
    CHECK(!contains_bytes("public.rapidmod", "LocalType"));
    CHECK(!contains_bytes("public.rapidmod", "secretInt"));
    CHECK(contains_bytes("testing.rapidmod", "internalOnly"));
    CHECK(contains_bytes("testing.rapidmod", "LocalType"));
    CHECK(!contains_bytes("testing.rapidmod", "secretInt"));
    RUN(0, "nm", "-m", "public.o");
    expect_text("output.txt", "private external _$s6Access12internalOnly");
    expect_text("output.txt", "private external _$s6Access9LocalTypeV6method");
    RUN(0, "nm", "-m", "testing.o");
    expect_text("output.txt", ") external [no dead strip] _$s6Access12internalOnly");
    expect_text("output.txt", "non-external _$s6Access9secretInt");
}

static void check_failures(void) {
    WITH(1, MACOS, "-target", "not-arm64");
    expect_text("error.txt", "error: unsupported target 'not-arm64'");
    WITH(1, MACOS, "-j0", "Second.swift");
    WITH(1, MACOS, "--minos", "1.256");
    WITH(1, MACOS, "-Xfrontend");
    WITH(1, MACOS, "-sdk");
    WITH(1, MACOS, "-o");
    WITH(1, MACOS, "-Xcc", "-I");
    put_text("loop.rsp", "@./loop.rsp\n");
    WITH(1, MACOS, "@loop.rsp");
    expect_text("error.txt", "warning: recursive expansion of: ");
    put_text("problem.rsp", "--diagnostics-format json @missing.rsp");
    WITH(1, MACOS, "@problem.rsp");
    expect_text("error.txt", "\"severity\":\"error\"");
    put_text("overwrite.rsp", "-c Second.swift -o ./overwrite.rsp\n");
    WITH(1, MACOS, "@overwrite.rsp");
    expect_text("overwrite.rsp", "-c Second.swift");
    WITH(1, MACOS, "-filelist", "input list", "-o", "input list");
    expect_text("input list", "First item.swift");
    put_text("dash.list", "-help\n");
    WITH(1, MACOS, "-filelist", "dash.list");
    expect_text("error.txt", "-help");
    put_text("collision.tsv", "First item.swift\tout.o\nSecond.swift\t./out.o\n");
    WITH(1, MACOS, "--batch", "collision.tsv");
    expect_text("error.txt", "duplicate output path");
    CHECK(access("out.o", F_OK) != 0);
    CHECK(!link("Second.swift", "alias"));
    WITH(1, MACOS, "-c", "Second.swift", "-o", "alias");
    expect_text("Second.swift", "public func second");
    put_text("bad\"name.swift", "func broken( {");
    WITH(1, MACOS, "--json", "-c", "bad\"name.swift", "-o", "fail.o");
    expect_text("error.txt", "{\"file\":\"bad\\\"name.swift\",\"line\":1,\"column\":");
    expect_text("error.txt", "\"severity\":\"error\"");
    CHECK(access("fail.o", F_OK) != 0);
    WITH(1, MACOS, "-c", "bad\"name.swift");
    expect_text("error.txt", "bad\"name.swift:1:");
}

static void empty_folder(void) {
    DIR *root = opendir(".");
    CHECK(root);
    struct dirent *entry;
    while ((entry = readdir(root))) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
            CHECK(!unlink(entry->d_name));
    }
    CHECK(!closedir(root));
}

int main(int argc, char **argv) {
    CHECK((argc <= 2 || argc == 4) && realpath(argc >= 2 ? argv[1] : "compiler/rapidc_v6", compiler_path));
    for (int i = 0; argc == 4 && i < 2; ++i) CHECK((images[i] = realpath(argv[2 + i], NULL)) != NULL);
    char dir[] = "/tmp/driver-tests.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    check_writer();
    for (int paths = argc == 4 ? 2 : 1; paths > 0; --paths) {
        older = paths == 1;
        check_cli();
        check_visibility();
        check_failures();
        empty_folder();
    }
    CHECK(!chdir("/") && !rmdir(dir));
    puts("Verified driver flags, diagnostics, parallel builds, Swift callers and object writer");
    return 0;
}
