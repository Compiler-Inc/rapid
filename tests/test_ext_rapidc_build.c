#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../tools/rapidc_build.h"
#include "../tools/fs_gen.h"
#include "../linker/codesign.h"
#include "../tools/app_bundle.h"
#include "../tools/car_compile.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned checks, failures;
static bool check(bool ok, const char *expression, int line) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "line %d: %s\n", line, expression);
    }
    return ok;
}
#define CHECK(expr) check(!!(expr), #expr, __LINE__)

typedef struct Fixture {
    char root[64], manifest[128], output[128];
    RbOptions options;
    RbResult result;
} Fixture;

static const char package[] =
    "// swift-tools-version: 5.9\n"
    "import PackageDescription\n"
    "let package = Package(name: \"Sample\", platforms: [.iOS(.v15)], products: [\n"
    "    .library(name: \"Values\", targets: [\"Values\"]),\n"
    "    .executable(name: \"Runner\", targets: [\"Runner\"])\n"
    "], targets: [\n"
    "    .executableTarget(name: \"Runner\", dependencies: [\"Values\"],\n"
    "                      resources: [.copy(\"message.txt\")]),\n"
    "    .target(name: \"Values\")\n"
    "])\n";

static bool join(char *out, size_t capacity, const char *base, const char *name) {
    int n = snprintf(out, capacity, "%s/%s", base, name);
    return n > 0 && (size_t)n < capacity;
}

static bool put(const Fixture *f, const char *name, const char *text) {
    char path[256];
    if (!join(path, sizeof(path), f->root, name)) return false;
    FILE *stream = fopen(path, "wb");
    if (!stream) return false;
    bool ok = fputs(text, stream) >= 0;
    return !fclose(stream) && ok;
}

/* Only descend into the private fixture. Unlink symlinks as leaves. */
static bool cleanup(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return false;
    if (!S_ISDIR(st.st_mode)) return !unlink(path);
    DIR *dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        char child[4096];
        if (!join(child, sizeof(child), path, name) || !cleanup(child)) ok = false;
    }
    if (closedir(dir)) ok = false;
    return !rmdir(path) && ok;
}

static bool configure(Fixture *f) {
    if (!join(f->manifest, sizeof(f->manifest), f->root, "Package.swift") ||
        !join(f->output, sizeof(f->output), f->root, "out")) return false;
    f->options = (RbOptions){
        .manifest = f->manifest, .output_dir = f->output, .target = "Runner",
        .identifier = "org.example.runner", .configuration = "Debug",
        .compiler = "rapidc", .linker = "rapid-ld", .sdk = f->root, .sdk_version = "18.0",
        .jobs = 1
    };
    const char *dirs[] = {"Sources", "Sources/Values", "Sources/Runner"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        char path[128];
        if (!join(path, sizeof(path), f->root, dirs[i]) || mkdir(path, 0700)) return false;
    }
    return true;
}

static void reject(Fixture *f, const RbOptions *options, RbStatus expected, int line) {
    RbStatus status = rb_build(options, &f->result);
    if (status != expected)
        fprintf(stderr, "line %d expected %s, got %s (%s)\n", line,
                rb_status_string(expected), rb_status_string(status), f->result.message);
    CHECK(status == expected && f->result.status == status && f->result.message[0]);
    CHECK(!f->result.compiled && !f->result.restored);
}
#define REJECT(f, options, status) reject((f), (options), (status), __LINE__)

static void test_errors(Fixture *f) {
    RbOptions invalid = f->options;
    invalid.manifest = NULL;
    REJECT(f, &invalid, RB_INVALID);
    invalid = f->options;
    invalid.compiler_arg_count = 1;
    REJECT(f, &invalid, RB_INVALID);
    const RbOptions *o = &f->options;
    REJECT(f, o, RB_MANIFEST);
    if (!CHECK(put(f, "Package.swift", "let package = Package(name: \"Bad\", targets: ["))) return;
    REJECT(f, o, RB_MANIFEST);
    if (!CHECK(put(f, "Package.swift",
                   "let package = Package(name: \"Broken\", targets: ["
                   ".executableTarget(name: \"Runner\", dependencies: [.target(name: \"Absent\")])])")))
        return;
    REJECT(f, o, RB_MANIFEST);
    if (!CHECK(put(f, "Package.swift",
                   "let package = Package(name: \"Loop\", targets: ["
                   ".executableTarget(name: \"Runner\", dependencies: [\"A\"]),"
                   ".target(name: \"A\", dependencies: [\"B\"]),"
                   ".target(name: \"B\", dependencies: [\"A\"])])"))) return;
    REJECT(f, o, RB_MANIFEST);
    CHECK(strstr(f->result.message, "cycle") || strstr(f->result.message, "->"));
    if (!CHECK(put(f, "Package.swift",
                   "let package = Package(name: \"Incomplete\", targets: ["
                   ".executableTarget(name: \"Runner\", sources: [\"Missing.swift\"])])"))) return;
    REJECT(f, o, RB_IO);
    invalid = *o;
    invalid.jobs = 5;
    REJECT(f, &invalid, RB_INVALID);
    invalid = *o;
    invalid.sdk_version = "17.b";
    REJECT(f, &invalid, RB_INVALID);
    invalid = *o;
    invalid.triple = "ios";
    REJECT(f, &invalid, RB_UNSUPPORTED);
    if (!CHECK(put(f, "Package.swift",
                   "Package(name:\"Dynamic\", targets:[.executableTarget(name:\"Runner\","
                   "sources: loadSources())])"))) return;
    REJECT(f, o, RB_UNSUPPORTED);
    if (!CHECK(put(f, "Package.swift",
                   "Package(name:\"Outside\", targets:[.executableTarget(name:\"Runner\","
                   "path:\"../External\")])"))) return;
    REJECT(f, o, RB_MANIFEST);
    if (!CHECK(put(f, "Package.swift",
                   "Package(name:\"Inputs\", targets:[.executableTarget(name:\"Runner\","
                   "sources:[\"Link/main.swift\"])])"))) return;
    char path[256];
    if (!CHECK(join(path, sizeof(path), f->root, "Sources/Runner/Link") &&
               !symlink("../Values", path))) return;
    REJECT(f, o, RB_IO);
    CHECK(!unlink(path));
    if (!CHECK(put(f, "Package.swift",
                   "Package(name:\"Ambiguous\", targets:[.executableTarget(name:\"Runner\"),"
                   ".executableTarget(name:\"Second\")])"))) return;
    invalid = *o;
    invalid.target = NULL;
    REJECT(f, &invalid, RB_MANIFEST);
}

/* Report a failing command. Its own output explains the failure. */
__attribute__((format(printf, 1, 2)))
static bool shell(const char *format, ...) {
    char command[8192];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(command, sizeof(command), format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(command)) return false;
    fflush(NULL);
    if (!system(command)) return true;
    fprintf(stderr, "command failed: %s\n", command);
    return false;
}

/* RESOURCES */

/* Like put(), with any missing parent directories. */
static bool place(const Fixture *f, const char *name, const char *text) {
    char path[256];
    if (!join(path, sizeof(path), f->root, name)) return false;
    for (char *p = path + strlen(f->root) + 1; (p = strchr(p, '/')); *p++ = '/') {
        *p = 0;
        if (mkdir(path, 0700) && errno != EEXIST) return false;
    }
    return put(f, name, text);
}

#define WORDS "/* note */\n\"zeta\" = \"last\";\n\"alpha\" = \"first\";\nbare = \"\\U00e9\";\n"
#define PLIST(body) "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">" \
    "<dict>" body "</dict></plist>\n"
#define DATA PLIST("<key>zeta</key><integer>3</integer><key>alpha</key><array><true/>" \
    "<real>1.5</real><string>x</string></array>")
#define FORMS PLIST("<key>%ld items</key><dict><key>NSStringLocalizedFormatKey</key>" \
    "<string>%#@n@</string><key>n</key><dict><key>NSStringFormatSpecTypeKey</key>" \
    "<string>NSStringPluralRuleType</string><key>NSStringFormatValueTypeKey</key>" \
    "<string>ld</string><key>one</key><string>%ld item</string>" \
    "<key>other</key><string>%ld items</string></dict></dict>")
#define UNIT(text) "{\"stringUnit\":{\"state\":\"translated\",\"value\":\"" text "\"}}"
#define PLURAL(one, other) \
    "{\"variations\":{\"plural\":{\"one\":" UNIT(one) ",\"other\":" UNIT(other) "}}}"
#define CATALOG(strings) "{\"sourceLanguage\":\"en\",\"version\":\"1.0\",\"strings\":{" strings "}}\n"
#define COUNTS(hello) CATALOG( \
    "\"greeting\":{\"localizations\":{\"en\":" UNIT(hello) ",\"fr\":" UNIT("Salut") "}}," \
    "\"%lld files\":{\"localizations\":{\"en\":" PLURAL("%lld file", "%lld files") "," \
    "\"fr\":" PLURAL("%lld fichier", "%lld fichiers") "}}")
#define ENGLISH CATALOG("\"k\":{\"localizations\":{\"en\":" UNIT("v") "}}")

static const char asset_package[] =
    "// swift-tools-version: 5.9\nimport PackageDescription\n"
    "let package = Package(name: \"Pack\", defaultLocalization: \"en\", platforms: [.iOS(.v15)],\n"
    "    targets: [.executableTarget(name: \"Runner\", resources: [\n"
    "        .process(\"Res\"), .copy(\"Raw\"), .copy(\"Solo.xcstrings\")])])\n";

/* A synchronized folder, a folder reference and a copy phase. */
static const char asset_project[] =
    "{objects={\n"
    "P={isa=PBXProject;targets=(R);};\n"
    "R={isa=PBXNativeTarget;name=Runner;productType=\"org.example.product-type.application\";"
    "buildConfigurationList=L;buildPhases=(A,B);fileSystemSynchronizedGroups=(G);};\n"
    "G={isa=PBXFileSystemSynchronizedRootGroup;path=Src;};\n"
    "A={isa=PBXResourcesBuildPhase;files=(F,V);};\n"
    "F={isa=PBXFileReference;lastKnownFileType=folder;path=More/Folder;};\n"
    "V={isa=PBXVariantGroup;name=Shared.strings;children=(E,D);};\n"
    "E={isa=PBXFileReference;name=en;path=More/en.lproj/Shared.strings;};\n"
    "D={isa=PBXFileReference;name=Base;path=More/Base.lproj/Shared.strings;};\n"
    "B={isa=PBXCopyFilesBuildPhase;dstSubfolderSpec=7;files=(S,C);};\n"
    "S={isa=PBXFileReference;path=More/Kept.strings;};\n"
    "C={isa=PBXFileReference;path=More/Kept.xcstrings;};\n"
    "L={isa=XCConfigurationList;buildConfigurations=(X);};\n"
    "X={isa=XCBuildConfiguration;name=Debug;buildSettings={"
    "PRODUCT_BUNDLE_IDENTIFIER=org.example.runner;INFOPLIST_FILE=\"$(SRCROOT)/Info.plist\";};};\n"
    "};rootObject=P;}\n";

typedef struct Input {
    const char *name, *text;
} Input;

/* Each case adds up to two inputs to an otherwise valid target. */
static void test_asset_errors(Fixture *f) {
    static const struct {
        bool package;
        Input inputs[2];
        RbStatus status;
        const char *message[3];
    } cases[] = {
        {false, {{"a.strings", "\"a\" = \"b\";\n\"c\" = = \"d\";\n"}}, RB_COMPILE,
         {"/App/Src/a.strings:2:7: "}},
        {false, {{"sub/a.xcstrings", "{\n \"version\": \"1.0\",\n \"strings\": [ }\n"}}, RB_COMPILE,
         {"/App/Src/sub/a.xcstrings:3:"}},
        {false, {{"a.plist", "<plist version=\"1.0\"><dict>\n<key>a</key><strin>b</strin></dict></plist>"}},
         RB_COMPILE, {"/App/Src/a.plist:2:"}},
        {false, {{"a.plist", ""}}, RB_COMPILE, {"/App/Src/a.plist:1:1: "}},
        {false, {{"en.lproj/T.xcstrings", ENGLISH}}, RB_COMPILE,
         {"/en.lproj/T.xcstrings:1:1: ", "localization directory"}},
        {false, {{"a/T.xcstrings", ENGLISH}, {"b/T.xcstrings", ENGLISH}}, RB_PACKAGE,
         {"/a/T.xcstrings", "/b/T.xcstrings", "table T "}},
        {false, {{"T.xcstrings", ENGLISH}, {"en.lproj/T.strings", WORDS}}, RB_PACKAGE,
         {"/Src/T.xcstrings", "/en.lproj/T.strings", "table T "}},
        /* No common output path, but one table still has two definitions. */
        {false, {{"T.xcstrings", ENGLISH}, {"fr.lproj/T.stringsdict", FORMS}}, RB_PACKAGE,
         {"/Src/T.xcstrings", "/fr.lproj/T.stringsdict", "table T "}},
        {false, {{"a/T.strings", WORDS}, {"b/T.strings", WORDS}}, RB_PACKAGE,
         {"/a/T.strings", "/b/T.strings", "both produce T.strings"}},
        {false, {{"a/Same.json", "{}"}, {"b/same.json", "{}"}}, RB_PACKAGE,
         {"/a/Same.json", "/b/same.json", "both produce "}},
        {true, {{"Res/T.xcstrings", ENGLISH}, {"Res/en.lproj/T.strings", WORDS}}, RB_PACKAGE,
         {"/Res/T.xcstrings", "/en.lproj/T.strings", "both produce en.lproj/T.strings"}},
        {true, {{"Undeclared.xcstrings", "{\n]"}}, RB_COMPILE, {"/Undeclared.xcstrings:2:1: "}},
    };
    char path[256], manifest[128];
    RbOptions options = f->options;
    options.manifest = manifest;
    options.target = options.identifier = NULL;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const char *dir = cases[i].package ? "Pack/Sources/Runner" : "App/Src";
        CHECK(place(f, "Pack/Package.swift", asset_package) &&
              place(f, "Pack/Sources/Runner/Res/note.txt", "n") &&
              place(f, "Pack/Sources/Runner/Raw/note.txt", "n") &&
              place(f, "Pack/Sources/Runner/Solo.xcstrings", "never parsed") &&
              place(f, "Pack/Sources/Runner/main.swift", "let value = 1\n") &&
              place(f, "App/Runner.xcodeproj/project.pbxproj", asset_project) &&
              place(f, "App/Info.plist", PLIST("")) && place(f, "App/Src/main.swift", "let value = 1\n") &&
              place(f, "App/More/Folder/x.strings", "never parsed = =") &&
              place(f, "App/More/en.lproj/Shared.strings", WORDS) &&
              place(f, "App/More/Base.lproj/Shared.strings", WORDS) &&
              place(f, "App/More/Kept.strings", "= never parsed") &&
              place(f, "App/More/Kept.xcstrings", "never parsed"));
        for (size_t j = 0; j < 2 && cases[i].inputs[j].name; ++j)
            CHECK(join(path, sizeof(path), dir, cases[i].inputs[j].name) &&
                  place(f, path, cases[i].inputs[j].text));
        CHECK(join(manifest, sizeof(manifest), f->root,
                   cases[i].package ? "Pack" : "App/Runner.xcodeproj"));
        options.identifier = cases[i].package ? "org.example.runner" : NULL;
        reject(f, &options, cases[i].status, __LINE__);
        for (size_t j = 0; j < 3 && cases[i].message[j]; ++j)
            if (!CHECK(strstr(f->result.message, cases[i].message[j])))
                fprintf(stderr, "case %zu: no \"%s\" in: %s\n", i, cases[i].message[j], f->result.message);
        CHECK(join(path, sizeof(path), f->root, "Pack") && cleanup(path));
        CHECK(join(path, sizeof(path), f->root, "App") && cleanup(path));
    }
}

typedef struct Blob {
    uint8_t *bytes;
    size_t size;
} Blob;

typedef struct Products {
    Blob image, debug, ipa;
} Products;

static bool read_blob(const char *path, Blob *out) {
    FILE *stream = fopen(path, "rb");
    if (!stream) {
        perror(path);
        return false;
    }
    long length = fseek(stream, 0, SEEK_END) ? -1 : ftell(stream);
    bool ok = length > 0 && !fseek(stream, 0, SEEK_SET);
    if (ok) {
        out->size = (size_t)length;
        out->bytes = malloc(out->size);
        ok = out->bytes && fread(out->bytes, 1, out->size, stream) == out->size;
    }
    return !fclose(stream) && ok;
}

static bool same(Blob a, Blob b) {
    return a.size == b.size && a.bytes && b.bytes && !memcmp(a.bytes, b.bytes, a.size);
}

static uint32_t word(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Require matching UUIDs from the arm64 executable and debug companion. */
static const uint8_t *uuid(Blob file, uint32_t type) {
    if (file.size < 32 || word(file.bytes) != 0xfeedfacfu ||
        word(file.bytes + 4) != 0x0100000cu || word(file.bytes + 12) != type) return NULL;
    size_t offset = 32, left = word(file.bytes + 20);
    if (left > file.size - offset) return NULL;
    for (uint32_t i = 0; i < word(file.bytes + 16); ++i) {
        if (left < 8) return NULL;
        const uint8_t *cmd = file.bytes + offset;
        size_t size = word(cmd + 4);
        if (size < 8 || size > left) return NULL;
        if (word(cmd) == 0x1b && size == 24) return cmd + 8;
        offset += size;
        left -= size;
    }
    return NULL;
}

static bool packaged(const char *app, const char *name, const char *text) {
    char path[4096];
    Blob file = {0};
    bool ok = join(path, sizeof(path), app, name) && read_blob(path, &file);
    if (ok && text) ok = file.size == strlen(text) && !memcmp(file.bytes, text, file.size);
    free(file.bytes);
    return ok;
}

static bool build(Fixture *f, const char *stage, size_t compiled,
                  const char *resource, Products *out) {
    RbResult *r = &f->result;
    RbStatus status = rb_build(&f->options, r);
    if (status != RB_OK)
        fprintf(stderr, "%s failed: %s (%s)\n", stage, rb_status_string(status), r->message);
    if (!CHECK(status == RB_OK && r->status == RB_OK)) return false;
    printf("%s targets=%zu compiled=%zu restored=%zu resources=%zu total_ms=%.3f\n",
           stage, r->targets, r->compiled, r->restored, r->resources, r->total_ms);
    if (r->fallback[0]) printf("  with swiftc, %s\n", r->fallback);
    CHECK(r->targets == 2 && r->compiled == compiled && r->restored == 2 - compiled);
    CHECK(r->resources == 1);
    if (!CHECK(r->app[0] && r->dsym[0] && r->ipa[0])) return false;
    CHECK(packaged(r->app, "Info.plist", NULL));
    CHECK(packaged(r->app, "_CodeSignature/CodeResources", NULL));
    CHECK(packaged(r->app, "message.txt", resource));
    char path[4096];
    if (!CHECK(join(path, sizeof(path), r->app, "Runner") && read_blob(path, &out->image)) ||
        !CHECK(join(path, sizeof(path), r->dsym, "Contents/Resources/DWARF/Runner") &&
               read_blob(path, &out->debug)) ||
        !CHECK(read_blob(r->ipa, &out->ipa))) return false;
    const uint8_t *app_id = uuid(out->image, 2), *debug_id = uuid(out->debug, 10);
    CHECK(app_id && debug_id && !memcmp(app_id, debug_id, 16));
    CHECK(out->ipa.size >= 4 && word(out->ipa.bytes) == 0x04034b50u);
    return true;
}

static bool preserved(const Fixture *f, const char *file, Blob previous) {
    char path[4096];
    Blob current = {0};
    bool ok = join(path, sizeof(path), f->options.output_dir, file) && read_blob(path, &current) &&
              same(current, previous);
    free(current.bytes);
    return ok;
}

static void test_collision(Fixture *f) {
    char dir[128], cache[128], path[256];
    if (!CHECK(join(dir, sizeof(dir), f->root, "occupied") && !mkdir(dir, 0700)) ||
        !CHECK(join(cache, sizeof(cache), f->output, ".cache")) ||
        !CHECK(put(f, "occupied/Runner.ipa", "unrelated ipa\n")) ||
        !CHECK(put(f, "occupied/note.txt", "keep me\n"))) return;

    /* A collision on the final product must prevent all three promotions. */
    RbOptions options = f->options;
    options.output_dir = dir;
    options.cache_dir = cache;
    RbStatus status = rb_build(&options, &f->result);
    CHECK(status == RB_IO && f->result.status == status && f->result.message[0]);
    CHECK(f->result.restored == 2 && !f->result.compiled);
    CHECK(packaged(dir, "Runner.ipa", "unrelated ipa\n"));
    CHECK(packaged(dir, "note.txt", "keep me\n"));
    CHECK(join(path, sizeof(path), dir, "Runner.app") && access(path, F_OK) != 0);
    CHECK(join(path, sizeof(path), dir, "Runner.app.dSYM") && access(path, F_OK) != 0);
}

static void test_project(Fixture *f) {
    const char *project =
        "{objects={\n"
        "P={isa=PBXProject;targets=(R,V,U);};\n"
        "R={isa=PBXNativeTarget;name=Runner;productType=\"org.example.product-type.application\";"
        "buildConfigurationList=L;dependencies=(D);fileSystemSynchronizedGroups=(G);};\n"
        "V={isa=PBXNativeTarget;name=Values;productType=\"org.example.product-type.library.static\";"
        "buildPhases=(B);};\n"
        "U={isa=PBXNativeTarget;name=Unused;productType=\"org.example.product-type.library.static\";};\n"
        "G={isa=PBXFileSystemSynchronizedRootGroup;path=Sources/Runner;exceptions=(X);};\n"
        "X={isa=PBXFileSystemSynchronizedBuildFileExceptionSet;target=R;"
        "membershipExceptions=(Skipped.swift);};\n"
        "B={isa=PBXSourcesBuildPhase;files=(F,H);};\n"
        "F={isa=PBXFileReference;path=Sources/Values/Values.swift;};\n"
        "H={isa=PBXFileReference;path=Sources/Values/Helper.swift;};\n"
        "D={isa=PBXTargetDependency;target=V;};\n"
        "L={isa=XCConfigurationList;buildConfigurations=(C);};\n"
        "C={isa=XCBuildConfiguration;name=Debug;buildSettings={"
        "PRODUCT_BUNDLE_IDENTIFIER=org.example.runner;INFOPLIST_FILE=\"$(SRCROOT)/Info.plist\";};};\n"
        "};rootObject=P;}\n";
    const char *plist =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>"
        "<key>CFBundleIdentifier</key><string>org.example.runner</string>"
        "<key>CFBundleExecutable</key><string>Runner</string>"
        "<key>CFBundlePackageType</key><string>APPL</string>"
        "<key>CFBundleName</key><string>Sample</string></dict></plist>\n";
    char dir[128], output[128];
    if (!CHECK(join(dir, sizeof(dir), f->root, "Sample.xcodeproj")) || !CHECK(!mkdir(dir, 0700)) ||
        !CHECK(join(output, sizeof(output), f->root, "products")) ||
        !CHECK(put(f, "Sample.xcodeproj/project.pbxproj", project)) ||
        !CHECK(put(f, "Info.plist", plist)) ||
        !CHECK(put(f, "Sources/Runner/Skipped.swift", "this should never compile\n")) ||
        !CHECK(put(f, "Sources/Values/Helper.swift", "public func adjusted(_ n: Int) -> Int { n + 1 }\n")))
        return;
    RbOptions saved = f->options;
    f->options.manifest = dir;
    f->options.output_dir = output;
    f->options.target = NULL;
    f->options.identifier = NULL;
    Products cold = {0}, warm = {0};
    if (build(f, "project-cold", 2, "new\n", &cold) && build(f, "project-warm", 0, "new\n", &warm)) {
        CHECK(same(cold.image, warm.image));
        CHECK(same(cold.debug, warm.debug));
        CHECK(same(cold.ipa, warm.ipa));
        CHECK(shell("plutil -convert binary1 -o '%s/Info.ref' '%s/Info.plist' && "
                    "cmp '%s/Info.ref' '%s/Info.plist'", f->root, f->root, f->root, f->result.app));
    }
    free(cold.image.bytes);
    free(cold.debug.bytes);
    free(cold.ipa.bytes);
    free(warm.image.bytes);
    free(warm.debug.bytes);
    free(warm.ipa.bytes);
    f->options = saved;
}

/* A compiler that refuses its sources, with or without a failing exit. With an SDK the
 * build then has to succeed through swiftc, and again from the cache. */
static void test_refusal(Fixture *f, bool sdk) {
    static const char script[] =
        "#!/bin/sh\nprintf 'OK\\t/x/Helper.swift\\nFALLBACK\\t/x/a b.swift\\tno such thing: %%d\\n"
        "FALLBACK\\t/x/c.swift\\tother\\n'\nexit EXIT\n";
    RbOptions saved = f->options;
    char path[128], output[128], text[sizeof(script)];
    if (!CHECK(join(path, sizeof(path), f->root, "refuse")) ||
        !CHECK(join(output, sizeof(output), f->root, "refused")) ||
        !CHECK(put(f, "Package.swift", package)) ||
        !CHECK(put(f, "Sources/Runner/message.txt", "one\n")) ||
        !CHECK(put(f, "Sources/Runner/main.swift", "import Values\nlet result = ValueOps.sample(41)\n")) ||
        !CHECK(put(f, "Sources/Values/Values.swift",
                   "public struct ValueOps { public static func sample(_ value: Int) -> Int { value * 2 } }\n")))
        return;
    f->options.compiler = path;
    f->options.output_dir = output;
    f->options.swiftc = false;
    f->options.triple = NULL;
    for (int code = 0; code < 2; ++code) {
        memcpy(text, script, sizeof(script));
        memcpy(strstr(text, "EXIT"), code ? "1\n\n\n" : "0\n\n\n", 4);
        if (!CHECK(put(f, "refuse", text)) || !CHECK(!chmod(path, 0700))) break;
        f->options.native_only = true;
        RbStatus status = rb_build(&f->options, &f->result);
        CHECK(status == RB_COMPILE && !f->result.fallback[0] && !f->result.app[0]);
        CHECK(!strcmp(f->result.message, "Values: cannot compile 2 of 1 files, first a b.swift: no such thing: %d"));
        f->options.native_only = false;
        if (!sdk) continue;
        Products cold = {0}, warm = {0};
        if (build(f, "refused", code ? 0 : 2, "one\n", &cold) && build(f, "refused-warm", 0, "one\n", &warm)) {
            CHECK(strstr(f->result.fallback, "first a b.swift: no such thing"));
            CHECK(same(cold.image, warm.image) && same(cold.ipa, warm.ipa));
        }
        Products *all[] = {&cold, &warm};
        for (size_t i = 0; i < 2; ++i) {
            free(all[i]->image.bytes);
            free(all[i]->debug.bytes);
            free(all[i]->ipa.bytes);
        }
    }
    f->options = saved;
}

static void test_end_to_end(Fixture *f) {
    static const char main_path[] = "Sources/Runner/main.swift";
    static const char resource[] = "Sources/Runner/message.txt";
    Products snapshots[6] = {0};
    Products *cold = snapshots, *warm = cold + 1, *source = warm + 1, *data = source + 1;
    if (!CHECK(put(f, "Package.swift", package)) ||
        !CHECK(put(f, "Sources/Values/Values.swift", "public struct ValueOps { public static func sample(_ value: Int) -> Int { value * 2 } }\n")) ||
        !CHECK(put(f, main_path, "import Values\nlet result = ValueOps.sample(41)\n")) ||
        !CHECK(put(f, resource, "one\n"))) return;
    if (!build(f, "cold", 2, "one\n", cold) || !build(f, "warm", 0, "one\n", warm)) goto done;
    CHECK(same(cold->image, warm->image));
    CHECK(same(cold->debug, warm->debug));
    CHECK(same(cold->ipa, warm->ipa));

    /* Same-size edits must invalidate by content even within a single tick. */
    if (!CHECK(put(f, main_path, "import Values\nlet result = ValueOps.sample(42)\n")) ||
        !build(f, "source", 1, "one\n", source)) goto done;
    CHECK(!same(warm->image, source->image));
    CHECK(!same(warm->ipa, source->ipa));
    if (!CHECK(put(f, resource, "two\n")) || !build(f, "resource", 0, "two\n", data)) goto done;
    CHECK(same(source->debug, data->debug));
    CHECK(!same(source->ipa, data->ipa));
    if (f->options.swiftc) goto done;

    /* A failed consumer compile leaves the last complete build usable. */
    if (!CHECK(put(f, "out/note.txt", "keep me\n")) ||
        !CHECK(put(f, main_path, "import Values\nlet result = ValueOps.sample(\n"))) goto done;
    RbStatus failed = rb_build(&f->options, &f->result);
    CHECK(failed == RB_COMPILE && f->result.status == failed && f->result.message[0]);
    CHECK(!f->result.app[0] && !f->result.dsym[0] && !f->result.ipa[0]);
    CHECK(preserved(f, "Runner.app/Runner", data->image));
    CHECK(preserved(f, "Runner.app.dSYM/Contents/Resources/DWARF/Runner", data->debug));
    CHECK(preserved(f, "Runner.ipa", data->ipa));
    CHECK(packaged(f->output, "Runner.app/message.txt", "two\n"));

    /* Restore the exact consumer source and change only its provider. */
    Products *provider = &snapshots[4], *repacked = &snapshots[5];
    if (!CHECK(put(f, main_path, "import Values\nlet result = ValueOps.sample(42)\n")) ||
        !CHECK(put(f, "Sources/Values/Values.swift",
                   "public struct ValueOps { public static func sample(_ value: Int) -> Int { value * 3 } }\n")) ||
        !build(f, "provider", 2, "two\n", provider)) goto done;
    CHECK(!same(provider->image, data->image));
    if (!CHECK(put(f, resource, "new\n")) ||
        !build(f, "repack", 0, "new\n", repacked)) goto done;
    CHECK(same(provider->debug, repacked->debug));
    CHECK(!same(provider->ipa, repacked->ipa));
    CHECK(packaged(f->output, "note.txt", "keep me\n"));
    test_collision(f);
    test_project(f);
done:
    for (size_t i = 0; i < sizeof(snapshots) / sizeof(snapshots[0]); ++i) {
        free(snapshots[i].image.bytes);
        free(snapshots[i].debug.bytes);
        free(snapshots[i].ipa.bytes);
    }
}

/* Foundation, loaded at run time and driven through its runtime. */
typedef struct Runtime {
    void *(*class_named)(const char *), *(*selector)(const char *), *(*push)(void);
    void (*pop)(void *);
    void *send;
} Runtime;

static bool open_runtime(Runtime *rt) {
    void *lib = dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_NOW);
    if (!lib) return false;
    *(void **)&rt->class_named = dlsym(lib, "objc_getClass");
    *(void **)&rt->selector = dlsym(lib, "sel_registerName");
    *(void **)&rt->push = dlsym(lib, "objc_autoreleasePoolPush");
    *(void **)&rt->pop = dlsym(lib, "objc_autoreleasePoolPop");
    rt->send = dlsym(lib, "objc_msgSend");
    return rt->class_named && rt->selector && rt->push && rt->pop && rt->send;
}

static void *send1(const Runtime *rt, void *object, const char *name, const void *arg) {
    return ((void *(*)(void *, void *, const void *))rt->send)(object, rt->selector(name), arg);
}

static void *text(const Runtime *rt, const char *utf8) {
    return send1(rt, rt->class_named("NSString"), "stringWithUTF8String:", utf8);
}

static void *load_plist(const Runtime *rt, const char *path) {
    return send1(rt, rt->class_named("NSDictionary"), "dictionaryWithContentsOfFile:", text(rt, path));
}

/* Look up a key, and format it with a count when that is not negative. */
static bool localized(const Runtime *rt, const char *app, const char *table, const char *language,
                      const char *key, long long count, const char *expected) {
    void *pool = rt->push();
    void *bundle = send1(rt, rt->class_named("NSBundle"), "bundleWithPath:", text(rt, app));
    void *languages = send1(rt, rt->class_named("NSArray"), "arrayWithObject:", text(rt, language));
    void *value = ((void *(*)(void *, void *, void *, void *, void *, void *))rt->send)(bundle,
        rt->selector("localizedStringForKey:value:table:localizations:"), text(rt, key), NULL,
        text(rt, table), languages);
    if (value && count >= 0)
        value = ((void *(*)(void *, void *, void *, ...))rt->send)(rt->class_named("NSString"),
            rt->selector("localizedStringWithFormat:"), value, count);
    const char *got = value ? ((const char *(*)(void *, void *))rt->send)(value, rt->selector("UTF8String"))
                            : "(none)";
    bool ok = !strcmp(got, expected);
    if (!ok) fprintf(stderr, "%s/%s %s: \"%s\", expected \"%s\"\n", language, table, key, got, expected);
    rt->pop(pool);
    return ok;
}

typedef enum Form { SAME, BINARY, EXPANDED } Form;
typedef struct Expected {
    const char *source, *output;
    Form form;
} Expected;

/* Compare every resource with its source or the reference tools, then the
 * file set, signature and archive with the application directory. */
static void check_contents(const Fixture *f, const Runtime *rt, const char *dir,
                           const Expected *list, size_t count) {
    const RbResult *r = &f->result;
    char scratch[128], source[256], output[4096], reference[4096];
    size_t files = 0;
    if (!CHECK(join(scratch, sizeof(scratch), f->root, "reference")) ||
        !CHECK(shell("rm -rf '%s' && mkdir '%s'", scratch, scratch))) return;
    for (size_t i = 0; i < count; ++i) {
        const Expected *e = &list[i];
        snprintf(source, sizeof(source), "%s/%s/%s", f->root, dir, e->source);
        if (e->form != EXPANDED) {
            ++files;
            if (e->form == SAME) CHECK(shell("cmp '%s' '%s/%s'", source, r->app, e->output));
            else CHECK(shell("plutil -convert binary1 -o '%s/file' '%s' && cmp '%s/file' '%s/%s'",
                             scratch, source, scratch, r->app, e->output));
            continue;
        }
        /* The output is the table name. The tool decides which files exist. */
        if (!CHECK(shell("rm -rf '%s/tables' && mkdir '%s/tables' && xcrun xcstringstool compile "
                         "--serialization-format binary -o '%s/tables' '%s'",
                         scratch, scratch, scratch, source))) continue;
        static const char *const languages[] = {"en", "fr"}, *const kinds[] = {"strings", "stringsdict"};
        size_t found = 0;
        for (size_t j = 0; j < 4; ++j) {
            char name[128];
            snprintf(name, sizeof(name), "%s.lproj/%s.%s", languages[j / 2], e->output, kinds[j % 2]);
            snprintf(reference, sizeof(reference), "%s/tables/%s", scratch, name);
            if (!CHECK(join(output, sizeof(output), r->app, name))) continue;
            bool exists = !access(reference, F_OK);
            CHECK(exists == !access(output, F_OK));
            if (!exists) continue;
            ++found;
            void *pool = rt->push();
            void *want = load_plist(rt, reference), *have = load_plist(rt, output);
            CHECK(want && have && (bool)send1(rt, want, "isEqualToDictionary:", have));
            rt->pop(pool);
            CHECK(shell("head -c 8 '%s' | grep -q bplist00", output));
        }
        CHECK(found > 0);
        CHECK(shell("test $(find '%s/tables' -type f | wc -l) -eq %zu", scratch, found));
        files += found;
    }
    CHECK(r->resources == files);
    /* The plist, package type, executable and seal complete the bundle. */
    CHECK(shell("test $(find '%s' -type f | wc -l) -eq %zu", r->app, files + 4));
    CHECK(shell("head -c 8 '%s/Info.plist' | grep -q bplist00", r->app));
    CHECK(shell("plutil -lint -s '%s/Info.plist'", r->app));
    CHECK(shell("codesign --verify --strict '%s'", r->app));
    CHECK(shell("unzip -q '%s' -d '%s/ipa' && diff -r '%s/ipa/Payload/Runner.app' '%s'",
                r->ipa, scratch, scratch, r->app));
}

static bool asset_build(Fixture *f, const char *stage, size_t compiled, Blob *ipa) {
    RbResult *r = &f->result;
    RbStatus status = rb_build(&f->options, r);
    if (status != RB_OK)
        fprintf(stderr, "%s failed: %s (%s)\n", stage, rb_status_string(status), r->message);
    if (!CHECK(status == RB_OK)) return false;
    printf("%s compiled=%zu restored=%zu resources=%zu total_ms=%.3f\n",
           stage, r->compiled, r->restored, r->resources, r->total_ms);
    CHECK(r->compiled == compiled && r->restored == 1 - compiled);
    return CHECK(read_blob(r->ipa, ipa));
}

static bool place_all(const Fixture *f, const char *dir, const Input *inputs, size_t count) {
    char path[256];
    for (size_t i = 0; i < count; ++i)
        if (!join(path, sizeof(path), dir, inputs[i].name) || !place(f, path, inputs[i].text)) return false;
    return true;
}
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

/* A package compiles catalogs, declared or not, and copies everything else. */
static void test_asset_package(Fixture *f, const Runtime *rt) {
    static const Input inputs[] = {
        {"main.swift", "let value = 1\n"},
        {"Res/Words.strings", WORDS}, {"Res/sub/Data.plist", DATA}, {"Res/Forms.stringsdict", FORMS},
        {"Res/en.lproj/Names.strings", WORDS}, {"Res/Base.lproj/Names.strings", WORDS},
        {"Res/sub/Counts.xcstrings", COUNTS("Hello")}, {"Auto.xcstrings", ENGLISH},
        {"fr.lproj/Auto2.strings", WORDS}, {"Raw/Words.strings", WORDS}, {"Raw/Data.plist", DATA},
        {"Raw/Info.plist", DATA}, {"Raw/Counts.xcstrings", COUNTS("Raw")},
        {"Raw/en.lproj/Names.strings", WORDS}, {"Solo.xcstrings", COUNTS("Solo")},
    };
    static const Expected expected[] = {
        {"Res/Words.strings", "Words.strings", SAME}, {"Res/sub/Data.plist", "Data.plist", SAME},
        {"Res/Forms.stringsdict", "Forms.stringsdict", SAME},
        {"Res/en.lproj/Names.strings", "en.lproj/Names.strings", SAME},
        {"Res/Base.lproj/Names.strings", "Base.lproj/Names.strings", SAME},
        {"Res/sub/Counts.xcstrings", "Counts", EXPANDED}, {"Auto.xcstrings", "Auto", EXPANDED},
        {"fr.lproj/Auto2.strings", "fr.lproj/Auto2.strings", SAME},
        {"Raw/Words.strings", "Raw/Words.strings", SAME}, {"Raw/Data.plist", "Raw/Data.plist", SAME},
        {"Raw/Info.plist", "Raw/Info.plist", SAME},
        {"Raw/Counts.xcstrings", "Raw/Counts.xcstrings", SAME},
        {"Raw/en.lproj/Names.strings", "Raw/en.lproj/Names.strings", SAME},
        {"Solo.xcstrings", "Solo.xcstrings", SAME},
    };
    char manifest[128], output[128];
    Blob first = {0}, second = {0};
    if (!CHECK(join(manifest, sizeof(manifest), f->root, "Pack")) ||
        !CHECK(join(output, sizeof(output), f->root, "pack-out")) ||
        !CHECK(place(f, "Pack/Package.swift", asset_package)) ||
        !CHECK(place_all(f, "Pack/Sources/Runner", inputs, COUNT(inputs)))) return;
    f->options.manifest = manifest;
    f->options.output_dir = output;
    if (asset_build(f, "asset-package", 1, &first)) {
        check_contents(f, rt, "Pack/Sources/Runner", expected, COUNT(expected));
        CHECK(shell("test \"$(plutil -extract CFBundleIdentifier raw '%s/Info.plist')\" = org.example.runner",
                    f->result.app));
        CHECK(localized(rt, f->result.app, "Counts", "en", "greeting", -1, "Hello"));
        CHECK(localized(rt, f->result.app, "Counts", "fr", "%lld files", 3, "3 fichiers"));
        if (asset_build(f, "asset-package-warm", 0, &second)) CHECK(same(first, second));
    }
    free(first.bytes);
    free(second.bytes);
}

static void test_asset_project(Fixture *f, const Runtime *rt) {
    static const Input inputs[] = {
        {"Runner.xcodeproj/project.pbxproj", asset_project},
        {"Info.plist", PLIST("<key>CFBundleIdentifier</key><string>org.example.runner</string>"
                             "<key>CFBundleExecutable</key><string>Runner</string>"
                             "<key>CFBundlePackageType</key><string>APPL</string>"
                             "<key>CFBundleDevelopmentRegion</key><string>en</string>")},
        {"Src/main.swift", "let value = 1\n"},
        {"Src/Words.strings", WORDS}, {"Src/sub/Forms.stringsdict", FORMS}, {"Src/Loud.STRINGS", WORDS},
        {"Src/sub/Data.plist", DATA}, {"Src/Old.plist", "{ zeta = (1, 2); alpha = \"x y\"; }\n"},
        {"Src/Empty.strings", ""}, {"Src/note.json", "{ \"a\" : 1 }\n"},
        {"Src/en.lproj/Names.strings", WORDS}, {"Src/sub/fr.lproj/Names.strings", WORDS},
        {"Src/Base.lproj/Names.strings", WORDS}, {"Src/en.lproj/Local.plist", DATA},
        {"Src/en.lproj/inner/Flat.strings", WORDS},
        {"Src/sub/Counts.xcstrings", COUNTS("Hello")},
        {"Src/InfoPlist.xcstrings", CATALOG("\"CFBundleDisplayName\":{\"extractionState\":\"manual\","
            "\"localizations\":{\"en\":" UNIT("Sample") ",\"fr\":" UNIT("Exemple") "}}")},
        {"Src/AppShortcuts.xcstrings", CATALOG("\"Open ${applicationName}\":{\"localizations\":{"
            "\"en\":{\"stringSet\":{\"state\":\"translated\",\"values\":[\"Open ${applicationName}\","
            "\"Start ${applicationName}\"]}}}}")},
        {"Src/Bag.bundle/Info.plist", DATA}, {"Src/Bag.bundle/Root.plist", DATA},
        {"Src/Bag.bundle/en.lproj/Root.strings", WORDS},
        {"More/Folder/Words.strings", WORDS}, {"More/Folder/Data.plist", DATA},
        {"More/Folder/Counts.xcstrings", COUNTS("Folder")}, {"More/Folder/fr.lproj/X.strings", WORDS},
        {"More/en.lproj/Shared.strings", WORDS}, {"More/Base.lproj/Shared.strings", WORDS},
        {"More/Kept.strings", WORDS}, {"More/Kept.xcstrings", COUNTS("Kept")},
        {"empty-table", "{}\n"},
    };
    static const Expected expected[] = {
        {"Src/Words.strings", "Words.strings", BINARY}, {"Src/Loud.STRINGS", "Loud.STRINGS", BINARY},
        {"Src/sub/Forms.stringsdict", "Forms.stringsdict", BINARY},
        {"Src/sub/Data.plist", "Data.plist", BINARY}, {"Src/Old.plist", "Old.plist", BINARY},
        {"empty-table", "Empty.strings", BINARY}, {"Src/note.json", "note.json", SAME},
        {"Src/en.lproj/Names.strings", "en.lproj/Names.strings", BINARY},
        {"Src/sub/fr.lproj/Names.strings", "fr.lproj/Names.strings", BINARY},
        {"Src/Base.lproj/Names.strings", "Base.lproj/Names.strings", BINARY},
        {"Src/en.lproj/Local.plist", "en.lproj/Local.plist", BINARY},
        {"Src/en.lproj/inner/Flat.strings", "Flat.strings", BINARY},
        {"Src/sub/Counts.xcstrings", "Counts", EXPANDED},
        {"Src/InfoPlist.xcstrings", "InfoPlist", EXPANDED},
        {"Src/AppShortcuts.xcstrings", "AppShortcuts", EXPANDED},
        {"Src/Bag.bundle/Info.plist", "Bag.bundle/Info.plist", SAME},
        {"Src/Bag.bundle/Root.plist", "Bag.bundle/Root.plist", SAME},
        {"Src/Bag.bundle/en.lproj/Root.strings", "Bag.bundle/en.lproj/Root.strings", SAME},
        {"More/Folder/Words.strings", "Folder/Words.strings", SAME},
        {"More/Folder/Data.plist", "Folder/Data.plist", SAME},
        {"More/Folder/Counts.xcstrings", "Folder/Counts.xcstrings", SAME},
        {"More/Folder/fr.lproj/X.strings", "Folder/fr.lproj/X.strings", SAME},
        {"More/en.lproj/Shared.strings", "en.lproj/Shared.strings", BINARY},
        {"More/Base.lproj/Shared.strings", "Base.lproj/Shared.strings", BINARY},
        {"More/Kept.strings", "Kept.strings", SAME}, {"More/Kept.xcstrings", "Kept.xcstrings", SAME},
    };
    char manifest[128], output[128];
    Blob ipas[3] = {0};
    if (!CHECK(join(manifest, sizeof(manifest), f->root, "App/Runner.xcodeproj")) ||
        !CHECK(join(output, sizeof(output), f->root, "app-out")) ||
        !CHECK(place_all(f, "App", inputs, COUNT(inputs)))) return;
    f->options.manifest = manifest;
    f->options.output_dir = output;
    f->options.identifier = NULL;
    if (!asset_build(f, "asset-project", 1, &ipas[0]) ||
        !asset_build(f, "asset-project-warm", 0, &ipas[1])) goto done;
    CHECK(same(ipas[0], ipas[1]));

    /* An edited catalog of the same size reaches the next build, which still
     * restores every module. */
    if (!CHECK(place(f, "App/Src/sub/Counts.xcstrings", COUNTS("Howdy"))) ||
        !asset_build(f, "asset-project-edit", 0, &ipas[2])) goto done;
    CHECK(!same(ipas[1], ipas[2]));
    check_contents(f, rt, "App", expected, COUNT(expected));
    CHECK(shell("plutil -convert binary1 -o '%s/reference/file' '%s/App/Info.plist' && "
                "cmp '%s/reference/file' '%s/Info.plist'", f->root, f->root, f->root, f->result.app));
    const char *app = f->result.app;
    CHECK(localized(rt, app, "Counts", "en", "greeting", -1, "Howdy"));
    CHECK(localized(rt, app, "Counts", "fr", "greeting", -1, "Salut"));
    CHECK(localized(rt, app, "Counts", "en", "%lld files", 1, "1 file"));
    CHECK(localized(rt, app, "Counts", "en", "%lld files", 3, "3 files"));
    CHECK(localized(rt, app, "Counts", "fr", "%lld files", 1, "1 fichier"));
    CHECK(localized(rt, app, "Counts", "fr", "%lld files", 3, "3 fichiers"));
    CHECK(localized(rt, app, "InfoPlist", "fr", "CFBundleDisplayName", -1, "Exemple"));
    CHECK(localized(rt, app, "Names", "fr", "bare", -1, "\u00e9"));
    CHECK(localized(rt, app, "Words", "en", "alpha", -1, "first"));

    /* A bad plist is found last and leaves the finished products alone. */
    static const Input bad[] = {
        {":2:", "<plist version=\"1.0\"><dict>\n<key>a</key></dict></plist>\n"},
        {"the root must be a dictionary", "<plist version=\"1.0\"><array/></plist>\n"},
        {":1:1: ", ""},
    };
    for (size_t i = 0; i < COUNT(bad); ++i) {
        if (!CHECK(place(f, "App/Info.plist", bad[i].text))) break;
        CHECK(rb_build(&f->options, &f->result) == RB_COMPILE);
        if (!CHECK(strstr(f->result.message, "/App/Info.plist:") && strstr(f->result.message, bad[i].name)))
            fprintf(stderr, "case %zu: %s\n", i, f->result.message);
        CHECK(preserved(f, "Runner.ipa", ipas[2]));
    }
done:
    for (size_t i = 0; i < COUNT(ipas); ++i) free(ipas[i].bytes);
}

static void test_assets(Fixture *f) {
    Runtime rt;
    if (!CHECK(open_runtime(&rt))) return;
    RbOptions saved = f->options;
    f->options.target = NULL;
    test_asset_package(f, &rt);
    test_asset_project(f, &rt);
    f->options = saved;
}

static void test_traits(Fixture *f) {
    static const char manifest_text[] =
        "// swift-tools-version: 6.1\n"
        "import PackageDescription\n"
        "let package = Package(\n"
        "  name: \"TraitsSample\",\n"
        "  products: [.executable(name: \"Runner\", targets: [\"Runner\"])],\n"
        "  traits: [\n"
        "    .trait(name: \"Alpha\", enabledTraits: [\"Beta\"]),\n"
        "    .trait(name: \"Beta\", enabledTraits: [\"Alpha\"]),\n"
        "    .trait(name: \"OptIn\"),\n"
        "    .default(enabledTraits: [\"Alpha\"]),\n"
        "  ],\n"
        "  targets: [.executableTarget(name: \"Runner\")]\n"
        ")\n";
    RbOptions saved = f->options;
    char compiler_path[128], args_path[128], output[128], script[384];
    if (!CHECK(join(compiler_path, sizeof(compiler_path), f->root, "capture-args")) ||
        !CHECK(join(args_path, sizeof(args_path), f->root, "args.txt")) ||
        !CHECK(join(output, sizeof(output), f->root, "traits-out")) ||
        !CHECK(put(f, "Package.swift", manifest_text)) ||
        !CHECK(put(f, "Sources/Runner/main.swift", "let x = 1\n")))
        return;
    int len = snprintf(script, sizeof(script),
                       "#!/bin/sh\nprintf '%%s\\n' \"$@\" > '%s'\nexit 1\n", args_path);
    if (!CHECK(len > 0 && (size_t)len < sizeof(script)) ||
        !CHECK(put(f, "capture-args", script)) ||
        !CHECK(!chmod(compiler_path, 0700)))
        return;
    f->options.compiler = compiler_path;
    f->options.output_dir = output;
    f->options.swiftc = false;
    f->options.triple = NULL;
    f->options.native_only = true;
    f->options.target = "Runner";
    CHECK(rb_build(&f->options, &f->result) == RB_COMPILE);
    FILE *fp = fopen(args_path, "r");
    if (CHECK(fp != NULL)) {
        char line[256];
        bool prev_d = false, saw_swift_pkg = false, saw_alpha = false, saw_beta = false;
        bool saw_opt_in = false, saw_default = false;
        unsigned alpha_count = 0, beta_count = 0;
        while (fgets(line, sizeof(line), fp)) {
            line[strcspn(line, "\r\n")] = 0;
            if (prev_d) {
                if (!strcmp(line, "SWIFT_PACKAGE")) saw_swift_pkg = true;
                else if (!strcmp(line, "Alpha")) { saw_alpha = true; ++alpha_count; }
                else if (!strcmp(line, "Beta")) { saw_beta = true; ++beta_count; }
                else if (!strcmp(line, "OptIn")) saw_opt_in = true;
                else if (!strcmp(line, "default")) saw_default = true;
                prev_d = false;
            } else if (!strcmp(line, "-D")) {
                prev_d = true;
            }
        }
        fclose(fp);
        CHECK(saw_swift_pkg && saw_alpha && saw_beta);
        CHECK(alpha_count == 1 && beta_count == 1);
        CHECK(!saw_opt_in && !saw_default);
    }
    f->options = saved;
}

static void test_graph_link(Fixture *f) {
    char gdir[128], out[128], swa[128], swb[128], cdir[128], fwdir[128], extra[128];
    char mock_cc[128], mock_ld[128], ld_args[128], ld_fl[128], graph[128], ent[128];
    char cmd_log[256], map_out[256];
    if (!CHECK(join(gdir, sizeof(gdir), f->root, "glink")) || !CHECK(!mkdir(gdir, 0700)) ||
        !CHECK(join(out, sizeof(out), gdir, "out")) ||
        !CHECK(join(swa, sizeof(swa), gdir, "SwA")) || !CHECK(!mkdir(swa, 0700)) ||
        !CHECK(join(swb, sizeof(swb), gdir, "SwB")) || !CHECK(!mkdir(swb, 0700)) ||
        !CHECK(join(cdir, sizeof(cdir), gdir, "CLib")) || !CHECK(!mkdir(cdir, 0700)) ||
        !CHECK(join(fwdir, sizeof(fwdir), gdir, "Fws")) || !CHECK(!mkdir(fwdir, 0700)) ||
        !CHECK(join(extra, sizeof(extra), gdir, "extra.o")) ||
        !CHECK(join(mock_cc, sizeof(mock_cc), gdir, "mock-swiftc")) ||
        !CHECK(join(mock_ld, sizeof(mock_ld), gdir, "mock-ld")) ||
        !CHECK(join(ld_args, sizeof(ld_args), gdir, "ld.args")) ||
        !CHECK(join(ld_fl, sizeof(ld_fl), gdir, "ld.filelist")) ||
        !CHECK(join(graph, sizeof(graph), gdir, "app.rapidgraph")) ||
        !CHECK(join(ent, sizeof(ent), gdir, "ent.plist")))
        return;

    /* Populate tiny Swift, C, extra input, and entitlements fixtures. */
    if (!CHECK(put(f, "glink/SwA/a.swift", "public func fa() -> Int { 1 }\n")) ||
        !CHECK(put(f, "glink/SwB/b.swift", "import SwA\npublic func fb() -> Int { fa() + 1 }\n")) ||
        !CHECK(put(f, "glink/CLib/cl.h", "int cval(void);\n")) ||
        !CHECK(put(f, "glink/CLib/cl.c", "int cval(void) { return 42; }\n")) ||
        !CHECK(put(f, "glink/CLib/module.modulemap", "module CLib { header \"cl.h\" export * }\n")) ||
        !CHECK(put(f, "glink/extra.o", "x")) ||
        !CHECK(put(f, "glink/ent.plist", PLIST(""))))
        return;

    /* Mock Swift batch compiler: writes nonempty .o for each TSV row and nonempty .rmi. */
    static const char sw_script[] =
        "#!/bin/sh\n"
        "batch=\"\"; rmi=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj > \"$o\"; done\n"
        "echo rmi > \"$rmi\"\n"
        "exit 0\n";
    if (!CHECK(put(f, "glink/mock-swiftc", sw_script)) || !CHECK(!chmod(mock_cc, 0700))) return;

    /* Mock linker: records argv and -filelist contents, writes nonempty output. */
    char ld_script[1024];
    int sn = snprintf(ld_script, sizeof(ld_script),
        "#!/bin/sh\n"
        "out=\"\"\n"
        ": > '%s'\n"
        ": > '%s'\n"
        "while [ $# -gt 0 ]; do\n"
        "  printf '%%s\\n' \"$1\" >> '%s'\n"
        "  case \"$1\" in\n"
        "    -o) out=\"$2\"; printf '%%s\\n' \"$2\" >> '%s'; shift 2;;\n"
        "    -filelist) cat \"$2\" >> '%s'; printf '%%s\\n' \"$2\" >> '%s'; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "echo macho > \"$out\"\n"
        "exit 0\n",
        ld_args, ld_fl, ld_args, ld_args, ld_fl, ld_args);
    if (!CHECK(sn > 0 && (size_t)sn < sizeof(ld_script)) ||
        !CHECK(put(f, "glink/mock-ld", ld_script)) || !CHECK(!chmod(mock_ld, 0700)))
        return;

#define RUN_CLI(a) rb_cli((int)(sizeof(a) / sizeof((a)[0]) - 1), (a))

    /* 1. Validation errors: --link without --graph, graph without link targets. */
    {
        const char *no_graph[] = {"rapidc-build", "--link", NULL};
        CHECK(RUN_CLI(no_graph) == 2);
    }
    char g_nolink[128];
    if (!CHECK(join(g_nolink, sizeof(g_nolink), gdir, "nolink.rapidgraph"))) return;
    char tsv_buf[4096];
    int tn = snprintf(tsv_buf, sizeof(tsv_buf),
        "name\tNoLink\n"
        "sw_target\tSwA\town\t6\n"
        "sw_dir\tSwA\t%s\n", swa);
    if (!CHECK(tn > 0 && (size_t)tn < sizeof(tsv_buf)) ||
        !CHECK(put(f, "glink/nolink.rapidgraph", tsv_buf))) return;
    {
        const char *args[] = {
            "rapidc-build", "--graph", g_nolink, "--output", out,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link", NULL
        };
        CHECK(RUN_CLI(args) == 1);
    }

    /* 2. Validation error: unknown link_sw_dep. */
    char g_bad[128];
    if (!CHECK(join(g_bad, sizeof(g_bad), gdir, "bad.rapidgraph"))) return;
    tn = snprintf(tsv_buf, sizeof(tsv_buf),
        "name\tBad\n"
        "sw_target\tSwA\town\t6\n"
        "sw_dir\tSwA\t%s\n"
        "link\tApp\tbin/App\torg.example.app\n"
        "link_sw_dep\tApp\tMissing\n", swa);
    if (!CHECK(tn > 0 && (size_t)tn < sizeof(tsv_buf)) ||
        !CHECK(put(f, "glink/bad.rapidgraph", tsv_buf))) return;
    {
        const char *args[] = {
            "rapidc-build", "--graph", g_bad, "--output", out,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link", "--dry-run", NULL
        };
        CHECK(RUN_CLI(args) == 1);
    }

    /* 3. Validation error: invalid link_sign_page. */
    tn = snprintf(tsv_buf, sizeof(tsv_buf),
        "name\tBadPage\n"
        "link\tApp\tbin/App\n"
        "link_sign_page\tApp\t8192\n");
    if (!CHECK(put(f, "glink/bad.rapidgraph", tsv_buf))) return;
    {
        const char *args[] = {
            "rapidc-build", "--graph", g_bad, "--output", out,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
            "--linker", mock_ld, "--link", "--dry-run", NULL
        };
        CHECK(RUN_CLI(args) == 1);
    }

    /* 4. Full mock graph with transitive Swift + C + framework + extra inputs + weak_framework. */
    tn = snprintf(tsv_buf, sizeof(tsv_buf),
        "name\tFullMock\n"
        "framework\tMyFw\t%s\n"
        "c_target\tCLib\t%s\t%s/module.modulemap\n"
        "c_inc\tCLib\t%s\n"
        "sw_target\tSwA\tdep\t6\n"
        "sw_dir\tSwA\t%s\n"
        "sw_c_dep\tSwA\tCLib\n"
        "sw_fw_dep\tSwA\tMyFw\n"
        "sw_target\tSwB\town\t6\n"
        "sw_dir\tSwB\t%s\n"
        "sw_dep\tSwB\tSwA\n"
        "link\tApp\tbin/App\torg.example.app\n"
        "link_platform\tApp\tios-simulator\n"
        "link_sign\tApp\t0\n"
        "link_sign_page\tApp\t4096\n"
        "link_entitlements\tApp\t%s\n"
        "link_sw_dep\tApp\tSwB\n"
        "link_input\tApp\t%s\n"
        "link_lib_dir\tApp\t/usr/lib/swift\n"
        "link_lib\tApp\tSystem\n"
        "link_framework\tApp\tFoundation\n"
        "link_weak_framework\tApp\tMyFw\n"
        "link_rpath\tApp\t/usr/lib/swift\n"
        "link_rpath\tApp\t@executable_path/Frameworks\n"
        "link_map\tApp\tmaps/app.map\n"
        "link_threads\tApp\t2\n"
        "link_flag\tApp\t-export_dynamic\n"
        "link\tOnlyB\tbin/OnlyB\n"
        "link_sign\tOnlyB\t0\n"
        "link_trans\tOnlyB\t0\n"
        "link_sw_dep\tOnlyB\tSwB\n",
        fwdir, cdir, cdir, cdir, swa, swb, ent, extra);
    if (!CHECK(tn > 0 && (size_t)tn < sizeof(tsv_buf)) ||
        !CHECK(put(f, "glink/app.rapidgraph", tsv_buf))) return;

    /* 4a. Dry-run succeeds with --link. */
    {
        const char *args[] = {
            "rapidc-build", "--graph", graph, "--output", out,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link", "--dry-run", NULL
        };
        CHECK(RUN_CLI(args) == 0);
    }

    /* 4b. Compile-only without --link does NOT run mock_ld. */
    {
        const char *args[] = {
            "rapidc-build", "--graph", graph, "--output", out,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--triple", "arm64-apple-macos15.0",
            "--cc", "/usr/bin/clang", "--ar", "/usr/bin/ar", NULL
        };
        CHECK(RUN_CLI(args) == 0);
        CHECK(access(ld_args, F_OK) != 0);
    }

    /* 4c. Compile + --link runs mock_ld for both App and OnlyB with expected flags & filelists. */
    char out2[128];
    if (!CHECK(join(out2, sizeof(out2), gdir, "out2"))) return;
    {
        const char *args[] = {
            "rapidc-build", "--graph", graph, "--output", out2,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "15.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--triple", "arm64-apple-macos15.0",
            "--cc", "/usr/bin/clang", "--ar", "/usr/bin/ar", "--link", NULL
        };
        CHECK(RUN_CLI(args) == 0);
    }
    CHECK(packaged(out2, "bin/App", "macho\n"));
    CHECK(packaged(out2, "bin/OnlyB", "macho\n"));
    CHECK(join(cmd_log, sizeof(cmd_log), out2, "link/App/cmd.txt") && access(cmd_log, F_OK) == 0);
    CHECK(join(map_out, sizeof(map_out), out2, "maps/app.map"));
    Blob cmd_blob = {0}, fl_blob = {0}, onlyb_fl = {0};
    char app_fl_path[256], onlyb_fl_path[256];
    if (CHECK(read_blob(cmd_log, &cmd_blob)) &&
        CHECK(join(app_fl_path, sizeof(app_fl_path), out2, "link/App/inputs.filelist")) &&
        CHECK(read_blob(app_fl_path, &fl_blob)) &&
        CHECK(join(onlyb_fl_path, sizeof(onlyb_fl_path), out2, "link/OnlyB/inputs.filelist")) &&
        CHECK(read_blob(onlyb_fl_path, &onlyb_fl))) {
        char *cmd_s = calloc(1, cmd_blob.size + 1);
        char *fl_s = calloc(1, fl_blob.size + 1);
        char *ob_s = calloc(1, onlyb_fl.size + 1);
        if (CHECK(cmd_s && fl_s && ob_s)) {
            memcpy(cmd_s, cmd_blob.bytes, cmd_blob.size);
            memcpy(fl_s, fl_blob.bytes, fl_blob.size);
            memcpy(ob_s, onlyb_fl.bytes, onlyb_fl.size);
            CHECK(strstr(cmd_s, "\n--platform\nios-simulator\n"));
            CHECK(strstr(cmd_s, "\n--identifier\norg.example.app\n"));
            CHECK(strstr(cmd_s, "\n--codesign-page-size\n4096\n"));
            CHECK(strstr(cmd_s, "\n--entitlements\n"));
            CHECK(strstr(cmd_s, "\n-F\n"));
            CHECK(strstr(cmd_s, "\n-L\n/usr/lib/swift\n"));
            CHECK(strstr(cmd_s, "\n-lSystem\n"));
            CHECK(strstr(cmd_s, "\n-framework\nFoundation\n"));
            CHECK(strstr(cmd_s, "\n-weak_framework\nMyFw\n"));
            CHECK(strstr(cmd_s, "\n-rpath\n@executable_path/Frameworks\n"));
            CHECK(strstr(cmd_s, "\n-export_dynamic\n"));
            CHECK(strstr(cmd_s, "\n-map\n"));
            CHECK(strstr(cmd_s, map_out));
            CHECK(strstr(cmd_s, extra));
            /* Transitive App filelist includes SwA, SwB, and libCLib.a. */
            CHECK(strstr(fl_s, "/swift/dep/SwA/0.o\n"));
            CHECK(strstr(fl_s, "/swift/own/SwB/0.o\n"));
            CHECK(strstr(fl_s, "/c/lib/libCLib.a\n"));
            /* Non-transitive OnlyB filelist includes only SwB. */
            CHECK(strstr(ob_s, "/swift/own/SwB/0.o\n"));
            CHECK(!strstr(ob_s, "/swift/dep/SwA/0.o\n"));
            CHECK(!strstr(ob_s, "/c/lib/libCLib.a\n"));
        }
        free(cmd_s);
        free(fl_s);
        free(ob_s);
    }
    free(cmd_blob.bytes);
    free(fl_blob.bytes);
    free(onlyb_fl.bytes);

    /* 5. Real end-to-end C + rapid-ld link with in-memory ad-hoc signing verification. */
    if (access("linker/rapid-ld", X_OK) == 0 &&
        access("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk", F_OK) == 0) {
        char real_c[128], real_g[128], real_out[128], real_exe[256];
        if (CHECK(join(real_c, sizeof(real_c), gdir, "RealC")) && CHECK(!mkdir(real_c, 0700)) &&
            CHECK(join(real_g, sizeof(real_g), gdir, "real.rapidgraph")) &&
            CHECK(join(real_out, sizeof(real_out), gdir, "real-out")) &&
            CHECK(put(f, "glink/RealC/helper.c", "int add_vals(int a, int b) { return a + b; }\n")) &&
            CHECK(put(f, "glink/RealC/main.c",
                      "int add_vals(int a, int b);\n"
                      "int main(void) { return add_vals(19, 23) == 42 ? 0 : 1; }\n"))) {
            tn = snprintf(tsv_buf, sizeof(tsv_buf),
                "name\tRealCLink\n"
                "c_target\tRealC\t%s\n"
                "link\tRealBin\tbin/RealBin\torg.example.realbin\n"
                "link_platform\tRealBin\tmacos\n"
                "link_c_dep\tRealBin\tRealC\n"
                "link_lib\tRealBin\tSystem\n"
                "link_flag\tRealBin\t-ObjC\n"
                "link_flag\tRealBin\t-u\n"
                "link_flag\tRealBin\t_main\n",
                real_c);
            if (CHECK(tn > 0 && (size_t)tn < sizeof(tsv_buf)) &&
                CHECK(put(f, "glink/real.rapidgraph", tsv_buf))) {
                const char *args[] = {
                    "rapidc-build", "--graph", real_g, "--output", real_out,
                    "--sdk", "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk",
                    "--sdk-version", "15.0", "--minimum-os", "15.0",
                    "--triple", "arm64-apple-macos15.0",
                    "--cc", "/usr/bin/clang", "--ar", "/usr/bin/ar",
                    "--linker", "linker/rapid-ld", "--link", NULL
                };
                CHECK(RUN_CLI(args) == 0);
                if (CHECK(join(real_exe, sizeof(real_exe), real_out, "bin/RealBin"))) {
                    CHECK(shell("codesign --verify --strict '%s'", real_exe));
                    CHECK(shell("'%s'", real_exe));
                }
            }
        }
    }
#undef RUN_CLI
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static bool write_bytes(const char *path, const void *data, size_t size) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = !size || fwrite(data, 1, size, fp) == size;
    return !fclose(fp) && ok;
}

/* Build a minimal thin arm64 MH_EXECUTE Mach-O image for --validate-app tests. */
static bool make_mock_ios_app(const Fixture *f, const char *dir_rel, const char *exe_name,
                              const char *plist_text, bool include_mp, uint32_t platform,
                              bool include_uuid, bool zero_uuid,
                              const char *rpath, const char *dylib,
                              bool sign_it, const char *sign_id) {
    char app_dir[256], exe_path[320], pl_path[320], mp_path[320];
    if (!join(app_dir, sizeof(app_dir), f->root, dir_rel)) return false;
    if (access(app_dir, F_OK) == 0 && !cleanup(app_dir)) return false;
    if (mkdir(app_dir, 0700)) return false;

    if (plist_text) {
        if (!join(pl_path, sizeof(pl_path), app_dir, "Info.plist") ||
            !write_bytes(pl_path, plist_text, strlen(plist_text))) return false;
    }
    if (include_mp) {
        static const char mp_data[] = "mock-provisioning-profile-payload\n";
        if (!join(mp_path, sizeof(mp_path), app_dir, "embedded.mobileprovision") ||
            !write_bytes(mp_path, mp_data, sizeof(mp_data) - 1)) return false;
    }

    const size_t link_off = 16384, img_sz = link_off + 256, entry = 4096;
    const uint64_t vm = UINT64_C(0x100000000);
    uint8_t *img = calloc(1, img_sz);
    if (!img) return false;

    size_t pos = 32;
    uint32_t ncmds = 0;

    /* LC_SEGMENT_64 __TEXT + __text */
    put_le32(img + pos, 0x19);
    put_le32(img + pos + 4, 152);
    memcpy(img + pos + 8, "__TEXT", 6);
    put_le64(img + pos + 24, vm);
    put_le64(img + pos + 32, link_off);
    put_le64(img + pos + 48, link_off);
    put_le32(img + pos + 56, 5);
    put_le32(img + pos + 60, 5);
    put_le32(img + pos + 64, 1);
    memcpy(img + pos + 72, "__text", 6);
    memcpy(img + pos + 88, "__TEXT", 6);
    put_le64(img + pos + 104, vm + entry);
    put_le64(img + pos + 112, 4);
    put_le32(img + pos + 120, (uint32_t)entry);
    put_le32(img + pos + 124, 2);
    put_le32(img + pos + 136, UINT32_C(0x80000400));
    pos += 152;
    ncmds++;

    /* LC_SEGMENT_64 __LINKEDIT */
    put_le32(img + pos, 0x19);
    put_le32(img + pos + 4, 72);
    memcpy(img + pos + 8, "__LINKEDIT", 10);
    put_le64(img + pos + 24, vm + link_off);
    put_le64(img + pos + 32, link_off);
    put_le64(img + pos + 40, link_off);
    put_le64(img + pos + 48, img_sz - link_off);
    put_le32(img + pos + 56, 1);
    put_le32(img + pos + 60, 1);
    pos += 72;
    ncmds++;

    /* LC_MAIN */
    put_le32(img + pos, UINT32_C(0x80000028));
    put_le32(img + pos + 4, 24);
    put_le64(img + pos + 8, entry);
    pos += 24;
    ncmds++;

    /* LC_BUILD_VERSION */
    put_le32(img + pos, 0x32);
    put_le32(img + pos + 4, 24);
    put_le32(img + pos + 8, platform);
    put_le32(img + pos + 12, (17u << 16));
    put_le32(img + pos + 16, (18u << 16));
    pos += 24;
    ncmds++;

    /* LC_UUID */
    if (include_uuid) {
        put_le32(img + pos, 0x1b);
        put_le32(img + pos + 4, 24);
        if (!zero_uuid) {
            for (int k = 0; k < 16; ++k) img[pos + 8 + k] = (uint8_t)(0xa0 + k);
        }
        pos += 24;
        ncmds++;
    }

    /* Optional LC_RPATH */
    if (rpath) {
        size_t sl = strlen(rpath) + 1;
        uint32_t csz = (uint32_t)((12 + sl + 7) & ~(size_t)7);
        put_le32(img + pos, UINT32_C(0x8000001c));
        put_le32(img + pos + 4, csz);
        put_le32(img + pos + 8, 12);
        memcpy(img + pos + 12, rpath, sl);
        pos += csz;
        ncmds++;
    }

    /* Optional LC_LOAD_DYLIB */
    if (dylib) {
        size_t sl = strlen(dylib) + 1;
        uint32_t csz = (uint32_t)((24 + sl + 7) & ~(size_t)7);
        put_le32(img + pos, 0x0c);
        put_le32(img + pos + 4, csz);
        put_le32(img + pos + 8, 24);
        memcpy(img + pos + 24, dylib, sl);
        pos += csz;
        ncmds++;
    }

    /* Mach-O header */
    put_le32(img, UINT32_C(0xfeedfacf));
    put_le32(img + 4, 0x0100000c);
    put_le32(img + 12, 2);
    put_le32(img + 16, ncmds);
    put_le32(img + 20, (uint32_t)(pos - 32));
    put_le32(img + 24, 0x200085);
    put_le32(img + entry, UINT32_C(0xd65f03c0)); /* ret */

    bool ok = false;
    if (!join(exe_path, sizeof(exe_path), app_dir, exe_name)) { free(img); return false; }
    if (sign_it) {
        CsOptions cso = {
            .identifier = sign_id ? sign_id : "org.example.iosapp",
            .page_size = 16384,
            .info_plist = plist_text ? (CsBytes){(const uint8_t *)plist_text, strlen(plist_text)}
                                     : (CsBytes){0},
        };
        uint8_t *signed_img = NULL;
        size_t signed_sz = 0;
        if (cs_sign_macho((CsBytes){img, img_sz}, &cso, &signed_img, &signed_sz) == CS_OK) {
            ok = write_bytes(exe_path, signed_img, signed_sz);
            free(signed_img);
        }
    } else {
        ok = write_bytes(exe_path, img, img_sz);
    }
    free(img);
    if (ok) chmod(exe_path, 0755);
    return ok;
}

static void test_graph_resources_and_release(Fixture *f) {
    char rdir[128], rawdir[128], out[128], gpath[128], prov[128], arch[128], ipa[128], appdir[128];
    char swa[128], mock_cc[128], mock_ld[128], info_p[128];
    if (!CHECK(join(rdir, sizeof(rdir), f->root, "ci2res")) || !CHECK(!mkdir(rdir, 0700)) ||
        !CHECK(join(rawdir, sizeof(rawdir), rdir, "rawdir")) || !CHECK(!mkdir(rawdir, 0700)) ||
        !CHECK(join(swa, sizeof(swa), rdir, "AppSw")) || !CHECK(!mkdir(swa, 0700)) ||
        !CHECK(join(out, sizeof(out), rdir, "out")) ||
        !CHECK(join(gpath, sizeof(gpath), rdir, "res.rapidgraph")) ||
        !CHECK(join(prov, sizeof(prov), rdir, "dev.mobileprovision")) ||
        !CHECK(join(arch, sizeof(arch), rdir, "Demo.xcarchive")) ||
        !CHECK(join(ipa, sizeof(ipa), rdir, "Demo.ipa")) ||
        !CHECK(join(appdir, sizeof(appdir), rdir, "Demo.app")) ||
        !CHECK(join(mock_cc, sizeof(mock_cc), rdir, "mock-cc")) ||
        !CHECK(join(mock_ld, sizeof(mock_ld), rdir, "mock-ld")) ||
        !CHECK(join(info_p, sizeof(info_p), rdir, "Info.plist")))
        return;

    const char *app_plist =
        PLIST("<key>CFBundleExecutable</key><string>Demo</string>"
              "<key>CFBundleIdentifier</key><string>org.example.demo</string>"
              "<key>CFBundleShortVersionString</key><string>2.1.0</string>"
              "<key>CFBundleVersion</key><string>42</string>");
    if (!CHECK(put(f, "ci2res/Local.xcstrings", COUNTS("Hello"))) ||
        !CHECK(put(f, "ci2res/note.txt", "raw-note\n")) ||
        !CHECK(put(f, "ci2res/rawdir/a.json", "{\"ok\":true}\n")) ||
        !CHECK(place(f, "ci2res/rawdir/sub/b.txt", "nested\n")) ||
        !CHECK(put(f, "ci2res/dev.mobileprovision", "MOCK-PROFILE\n")) ||
        !CHECK(put(f, "ci2res/Info.plist", app_plist)) ||
        !CHECK(put(f, "ci2res/AppSw/main.swift", "let ok = 1\n")))
        return;

    static const char sw_script[] =
        "#!/bin/sh\n"
        "batch=\"\"; rmi=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj > \"$o\"; done\n"
        "echo rmi > \"$rmi\"\n"
        "exit 0\n";
    static const char ld_script[] =
        "#!/bin/sh\n"
        "out=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    -o) out=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "echo macho > \"$out\"\n"
        "exit 0\n";
    if (!CHECK(put(f, "ci2res/mock-cc", sw_script)) || !CHECK(!chmod(mock_cc, 0700)) ||
        !CHECK(put(f, "ci2res/mock-ld", ld_script)) || !CHECK(!chmod(mock_ld, 0700)))
        return;

#define RUN_CLI(a) rb_cli((int)(sizeof(a) / sizeof((a)[0]) - 1), (a))

    /* 1. Resource directives parsing + dry-run for all kinds. */
    char tsv[4096];
    int n = snprintf(tsv, sizeof(tsv),
        "name\tResDry\n"
        "res_xcassets\t%s/Assets.xcassets\n"
        "res_xcstrings\t%s/Local.xcstrings\n"
        "res_xcstrings_tool\t%s/Tool.xcstrings\n"
        "res_coreml\t%s/Model.mlpackage\n"
        "res_ib\t%s/Main.storyboard\n"
        "res_copy\t%s/note.txt\tData/note.txt\n"
        "resource\t%s/Extra.mlmodel\n"
        "resource\t%s/Sheet.xib\n"
        "resource\t%s/Auto.xcstrings\t.\ttool\n",
        rdir, rdir, rdir, rdir, rdir, rdir, rdir, rdir, rdir);
    if (!CHECK(n > 0 && (size_t)n < sizeof(tsv)) || !CHECK(put(f, "ci2res/res.rapidgraph", tsv)))
        return;
    {
        const char *args[] = {"rapidc-build", "--graph", gpath, "--output", out, "--dry-run", NULL};
        CHECK(RUN_CLI(args) == 0);
    }

    /* 2. Unknown resource kind fails cleanly. */
    if (!CHECK(put(f, "ci2res/res.rapidgraph", "name\tBadRes\nres\tunknown\tfoo.dat\n"))) return;
    {
        const char *args[] = {"rapidc-build", "--graph", gpath, "--output", out, "--dry-run", NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 3. Missing --provisioning-profile fails fast. */
    if (!CHECK(put(f, "ci2res/res.rapidgraph", "name\tGood\nres_copy\tnote.txt\n"))) return;
    {
        char missing_mp[256];
        CHECK(join(missing_mp, sizeof(missing_mp), rdir, "nope.mobileprovision"));
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out,
            "--provisioning-profile", missing_mp, NULL
        };
        CHECK(RUN_CLI(args) == 1);
    }

    /* 4. Live concurrent resource track (xcstrings pure-C23 + raw file/dir copy) +
     *    --graph --link + --provisioning-profile + --archive + --ipa. */
    n = snprintf(tsv, sizeof(tsv),
        "name\tReleaseMock\n"
        "sw_target\tAppSw\town\t6\n"
        "sw_dir\tAppSw\t%s\n"
        "res_xcstrings\t%s/Local.xcstrings\n"
        "res_copy\t%s/note.txt\n"
        "res_copy\t%s\tassets\n"
        "link\tDemo\tbin/Demo\torg.example.demo\n"
        "link_platform\tDemo\tios\n"
        "link_sign\tDemo\t0\n"
        "link_sw_dep\tDemo\tAppSw\n",
        swa, rdir, rdir, rawdir);
    if (!CHECK(n > 0 && (size_t)n < sizeof(tsv)) || !CHECK(put(f, "ci2res/res.rapidgraph", tsv)))
        return;
    {
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link",
            "--app-bundle", appdir, "--info-plist", info_p,
            "--provisioning-profile", prov,
            "--archive", arch, "--ipa", ipa, "--sign-identity", "-", NULL
        };
        CHECK(RUN_CLI(args) == 0);
    }

    /* Verify staged .app contents. */
    CHECK(packaged(appdir, "Demo", "macho\n"));
    CHECK(packaged(appdir, "PkgInfo", "APPL????"));
    CHECK(packaged(appdir, "embedded.mobileprovision", "MOCK-PROFILE\n"));
    CHECK(packaged(appdir, "note.txt", "raw-note\n"));
    CHECK(packaged(appdir, "assets/a.json", "{\"ok\":true}\n"));
    CHECK(packaged(appdir, "assets/sub/b.txt", "nested\n"));
    CHECK(shell("head -c 8 '%s/Info.plist' | grep -q bplist00", appdir));
    CHECK(shell("head -c 8 '%s/en.lproj/Local.strings' | grep -q bplist00", appdir));
    CHECK(shell("head -c 8 '%s/fr.lproj/Local.strings' | grep -q bplist00", appdir));
    CHECK(shell("head -c 8 '%s/en.lproj/Local.stringsdict' | grep -q bplist00", appdir));

    /* Verify .xcarchive layout & Info.plist. */
    char arch_app[256];
    CHECK(join(arch_app, sizeof(arch_app), arch, "Products/Applications/Demo.app"));
    CHECK(packaged(arch_app, "embedded.mobileprovision", "MOCK-PROFILE\n"));
    CHECK(packaged(arch_app, "note.txt", "raw-note\n"));
    CHECK(shell("grep -q 'Applications/Demo.app' '%s/Info.plist'", arch));
    CHECK(shell("grep -q 'org.example.demo' '%s/Info.plist'", arch));
    CHECK(shell("grep -q '2.1.0' '%s/Info.plist'", arch));
    CHECK(shell("grep -q '<integer>2</integer>' '%s/Info.plist'", arch));

    /* Verify .ipa produced by pure-C23 ab_ipa(). */
    Blob ipa_blob = {0};
    if (CHECK(read_blob(ipa, &ipa_blob))) {
        CHECK(ipa_blob.size > 30 && word(ipa_blob.bytes) == 0x04034b50u);
        free(ipa_blob.bytes);
    }
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Demo.app/embedded.mobileprovision'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Demo.app/en.lproj/Local.strings'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Demo.app/assets/sub/b.txt'", ipa));

    /* 5. Real --dsym + --archive with C + rapid-ld (when host linker & macOS SDK exist). */
    if (access("linker/rapid-ld", X_OK) == 0 &&
        access("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk", F_OK) == 0) {
        char rc_dir[128], rc_g[128], rc_out[128], rc_arch[128], rc_app[128], rc_ipa[128];
        if (CHECK(join(rc_dir, sizeof(rc_dir), rdir, "dsymc")) && CHECK(!mkdir(rc_dir, 0700)) &&
            CHECK(join(rc_g, sizeof(rc_g), rdir, "dsym.rapidgraph")) &&
            CHECK(join(rc_out, sizeof(rc_out), rdir, "dsym-out")) &&
            CHECK(join(rc_arch, sizeof(rc_arch), rdir, "DsymDemo.xcarchive")) &&
            CHECK(join(rc_app, sizeof(rc_app), rdir, "DsymDemo.app")) &&
            CHECK(join(rc_ipa, sizeof(rc_ipa), rdir, "DsymDemo.ipa")) &&
            CHECK(put(f, "ci2res/dsymc/main.c", "int main(void) { return 0; }\n"))) {
            n = snprintf(tsv, sizeof(tsv),
                "name\tDsymRel\n"
                "c_target\tDsymC\t%s\n"
                "c_flag\t-g\n"
                "link\tDsymDemo\tbin/DsymDemo\torg.example.dsymdemo\n"
                "link_platform\tDsymDemo\tmacos\n"
                "link_c_dep\tDsymDemo\tDsymC\n"
                "link_lib\tDsymDemo\tSystem\n"
                "link_flag\tDsymDemo\t-u\n"
                "link_flag\tDsymDemo\t_main\n",
                rc_dir);
            if (CHECK(n > 0 && (size_t)n < sizeof(tsv)) &&
                CHECK(put(f, "ci2res/dsym.rapidgraph", tsv))) {
                const char *args[] = {
                    "rapidc-build", "--graph", rc_g, "--output", rc_out,
                    "--sdk", "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk",
                    "--sdk-version", "15.0", "--minimum-os", "15.0",
                    "--triple", "arm64-apple-macos15.0",
                    "--cc", "/usr/bin/clang", "--ar", "/usr/bin/ar",
                    "--linker", "linker/rapid-ld", "--link",
                    "--app-bundle", rc_app, "--dsym",
                    "--archive", rc_arch, "--ipa", rc_ipa, NULL
                };
                CHECK(RUN_CLI(args) == 0);
                CHECK(shell("test -d '%s.dSYM/Contents/Resources/DWARF'", rc_app));
                CHECK(shell("test -d '%s/dSYMs/DsymDemo.app.dSYM/Contents/Resources/DWARF'", rc_arch));
                CHECK(shell("codesign --verify --strict '%s'", rc_app));
                const char *val_args[] = {"rapidc-build", "--validate-app", rc_app, NULL};
                CHECK(RUN_CLI(val_args) == 0);
            }
        }
    }
#undef RUN_CLI
}

static void test_validate_app(Fixture *f) {
#define RUN_CLI(a) rb_cli((int)(sizeof(a) / sizeof((a)[0]) - 1), (a))
    char app[256];
    const char *good_plist =
        PLIST("<key>CFBundleExecutable</key><string>MyApp</string>"
              "<key>CFBundleIdentifier</key><string>org.example.iosapp</string>"
              "<key>CFBundleShortVersionString</key><string>1.2.3</string>"
              "<key>CFBundleVersion</key><string>99</string>");
    const char *missing_key_plist =
        PLIST("<key>CFBundleExecutable</key><string>MyApp</string>"
              "<key>CFBundleIdentifier</key><string>org.example.iosapp</string>"
              "<key>CFBundleShortVersionString</key><string>1.2.3</string>");
    const char *mismatch_id_plist =
        PLIST("<key>CFBundleExecutable</key><string>MyApp</string>"
              "<key>CFBundleIdentifier</key><string>org.example.other</string>"
              "<key>CFBundleShortVersionString</key><string>1.2.3</string>"
              "<key>CFBundleVersion</key><string>99</string>");

    /* 1. Passing PLATFORM_IOS mock .app (XML Info.plist). */
    CHECK(join(app, sizeof(app), f->root, "ValGood.app"));
    CHECK(make_mock_ios_app(f, "ValGood.app", "MyApp", good_plist, true, 2,
                            true, false, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 0);
    }

    /* 2. Passing PLATFORM_IOS mock .app (binary bplist00 Info.plist). */
    CHECK(shell("plutil -convert binary1 '%s/Info.plist'", app));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 0);
    }

    /* 3. Missing LC_UUID fails. */
    CHECK(join(app, sizeof(app), f->root, "ValNoUuid.app"));
    CHECK(make_mock_ios_app(f, "ValNoUuid.app", "MyApp", good_plist, true, 2,
                            false, false, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 4. Zeroed LC_UUID fails. */
    CHECK(join(app, sizeof(app), f->root, "ValZeroUuid.app"));
    CHECK(make_mock_ios_app(f, "ValZeroUuid.app", "MyApp", good_plist, true, 2,
                            true, true, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 5. Simulator rpath in PLATFORM_IOS fails. */
    CHECK(join(app, sizeof(app), f->root, "ValSimRpath.app"));
    CHECK(make_mock_ios_app(f, "ValSimRpath.app", "MyApp", good_plist, true, 2,
                            true, false,
                            "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator.sdk/usr/lib/swift",
                            "/usr/lib/libSystem.B.dylib", true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 6. CoreSimulator dylib reference in PLATFORM_IOS fails. */
    CHECK(join(app, sizeof(app), f->root, "ValSimDylib.app"));
    CHECK(make_mock_ios_app(f, "ValSimDylib.app", "MyApp", good_plist, true, 2,
                            true, false, "/usr/lib/swift",
                            "/Library/Developer/CoreSimulator/Volumes/iOS/libFoo.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 7. Missing embedded.mobileprovision in PLATFORM_IOS fails. */
    CHECK(join(app, sizeof(app), f->root, "ValNoMP.app"));
    CHECK(make_mock_ios_app(f, "ValNoMP.app", "MyApp", good_plist, false, 2,
                            true, false, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 8. Simulator platform (PLATFORM_IOSSIMULATOR=7) does NOT require embedded.mobileprovision
     *    and allows simulator rpath. */
    CHECK(join(app, sizeof(app), f->root, "ValSimOk.app"));
    CHECK(make_mock_ios_app(f, "ValSimOk.app", "MyApp", good_plist, false, 7,
                            true, false, "/opt/iphonesimulator/usr/lib/swift",
                            "/usr/lib/libSystem.B.dylib", true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 0);
    }

    /* 9. Missing Info.plist key (CFBundleVersion) fails. */
    CHECK(join(app, sizeof(app), f->root, "ValBadPlist.app"));
    CHECK(make_mock_ios_app(f, "ValBadPlist.app", "MyApp", missing_key_plist, true, 2,
                            true, false, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 10. Missing LC_CODE_SIGNATURE fails. */
    CHECK(join(app, sizeof(app), f->root, "ValUnsigned.app"));
    CHECK(make_mock_ios_app(f, "ValUnsigned.app", "MyApp", good_plist, true, 2,
                            true, false, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            false, NULL));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }

    /* 11. CFBundleIdentifier mismatch against CodeDirectory identifier fails. */
    CHECK(join(app, sizeof(app), f->root, "ValIdMismatch.app"));
    CHECK(make_mock_ios_app(f, "ValIdMismatch.app", "MyApp", mismatch_id_plist, true, 2,
                            true, false, "/usr/lib/swift", "/usr/lib/libSystem.B.dylib",
                            true, "org.example.iosapp"));
    {
        const char *args[] = {"rapidc-build", "--validate-app", app, NULL};
        CHECK(RUN_CLI(args) == 1);
    }
#undef RUN_CLI
}

static void test_res_xcassets_grouping_and_copy_dest(Fixture *f) {
#define RUN_CLI(a) rb_cli((int)(sizeof(a) / sizeof((a)[0]) - 1), (a))
    char bin_dir[128], mock_xcrun[192], log_file[192], gpath[192], out[192];
    char rdir[128], cat1[192], cat2[192], cat3[192], cat4[192], f1[192], f2[192];
    if (!CHECK(join(bin_dir, sizeof(bin_dir), f->root, "xcbin")) || !CHECK(!mkdir(bin_dir, 0700)) ||
        !CHECK(join(mock_xcrun, sizeof(mock_xcrun), bin_dir, "xcrun")) ||
        !CHECK(join(log_file, sizeof(log_file), f->root, "xcrun.log")) ||
        !CHECK(join(rdir, sizeof(rdir), f->root, "xcres")) || !CHECK(!mkdir(rdir, 0700)) ||
        !CHECK(join(cat1, sizeof(cat1), rdir, "One.xcassets")) || !CHECK(!mkdir(cat1, 0700)) ||
        !CHECK(join(cat2, sizeof(cat2), rdir, "Two.xcassets")) || !CHECK(!mkdir(cat2, 0700)) ||
        !CHECK(join(cat3, sizeof(cat3), rdir, "Three.xcassets")) || !CHECK(!mkdir(cat3, 0700)) ||
        !CHECK(join(cat4, sizeof(cat4), rdir, "Four.xcassets")) || !CHECK(!mkdir(cat4, 0700)) ||
        !CHECK(join(f1, sizeof(f1), rdir, "root.txt")) ||
        !CHECK(join(f2, sizeof(f2), rdir, "nested.txt")) ||
        !CHECK(join(gpath, sizeof(gpath), rdir, "grp.rapidgraph")) ||
        !CHECK(join(out, sizeof(out), rdir, "out")))
        return;

    CHECK(put(f, "xcres/root.txt", "root-copy\n"));
    CHECK(put(f, "xcres/nested.txt", "nested-copy\n"));
    CHECK(put(f, "xcres/One.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "xcres/Two.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "xcres/Three.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "xcres/Four.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));

    char script[1024];
    int sn = snprintf(script, sizeof(script),
        "#!/bin/sh\n"
        "printf '%%s\\n' \"$*\" >> '%s'\n"
        "out=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  if [ \"$1\" = \"--compile\" ]; then out=\"$2\"; shift 2; else shift; fi\n"
        "done\n"
        "if [ -n \"$out\" ]; then mkdir -p \"$out\" && printf 'car' > \"$out/Assets.car\"; fi\n"
        "exit 0\n",
        log_file);
    if (!CHECK(sn > 0 && (size_t)sn < sizeof(script)) ||
        !CHECK(put(f, "xcbin/xcrun", script)) || !CHECK(!chmod(mock_xcrun, 0700)))
        return;

    char tsv[2048];
    int tn = snprintf(tsv, sizeof(tsv),
        "name\tGroupAssets\n"
        "res_xcassets\t%s\n"
        "res_xcassets\t%s\t.\n"
        "res_xcassets\t%s\tUI.bundle\n"
        "res_xcassets\t%s\t./UI.bundle/\n"
        "res_copy\t%s\t.\n"
        "res_copy\t%s\tsub/\n",
        cat1, cat2, cat3, cat4, f1, f2);
    if (!CHECK(tn > 0 && (size_t)tn < sizeof(tsv)) || !CHECK(put(f, "xcres/grp.rapidgraph", tsv)))
        return;

    const char *old_path = getenv("PATH");
    char *saved_path = old_path ? strdup(old_path) : NULL;
    char new_path[4096];
    snprintf(new_path, sizeof(new_path), "%s:%s", bin_dir, saved_path ? saved_path : "/usr/bin:/bin");
    if (!CHECK(!setenv("PATH", new_path, 1))) { free(saved_path); return; }
    const char *old_disable = getenv("RAPIDC_DISABLE_NATIVE_CAR");
    char *saved_disable = old_disable ? strdup(old_disable) : NULL;
    setenv("RAPIDC_DISABLE_NATIVE_CAR", "1", 1);

    const char *args[] = {
        "rapidc-build", "--graph", gpath, "--output", out,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0", NULL
    };
    CHECK(RUN_CLI(args) == 0);

    if (saved_disable) { setenv("RAPIDC_DISABLE_NATIVE_CAR", saved_disable, 1); free(saved_disable); }
    else unsetenv("RAPIDC_DISABLE_NATIVE_CAR");
    if (saved_path) { setenv("PATH", saved_path, 1); free(saved_path); }
    else unsetenv("PATH");

    /* Verify exactly 2 actool invocations: one merging One+Two at root, one merging Three+Four in UI.bundle. */
    CHECK(shell("test \"$(wc -l < '%s' | tr -d ' ')\" = \"2\"", log_file));
    CHECK(shell("grep -E 'One\\.xcassets.*Two\\.xcassets' '%s' >/dev/null", log_file));
    CHECK(shell("grep -E 'Three\\.xcassets.*Four\\.xcassets' '%s' >/dev/null", log_file));
    CHECK(shell("test -f '%s/resources/stage/Assets.car'", out));
    CHECK(shell("test -f '%s/resources/stage/UI.bundle/Assets.car'", out));

    /* Verify res_copy of files with "." and trailing "/" destinations. */
    char p_root[256], p_sub[256];
    CHECK(join(p_root, sizeof(p_root), out, "resources/stage"));
    CHECK(join(p_sub, sizeof(p_sub), out, "resources/stage/sub"));
    CHECK(packaged(p_root, "root.txt", "root-copy\n"));
    CHECK(packaged(p_sub, "nested.txt", "nested-copy\n"));
#undef RUN_CLI
}

/* Run rb_cli while capturing stdout into log_path. */
static int run_cli_capture(const char *log_path, int argc, const char *const argv[]) {
    fflush(stdout);
    int saved_fd = dup(STDOUT_FILENO);
    if (saved_fd < 0) return -1;
    FILE *fp = fopen(log_path, "wb");
    if (!fp) { close(saved_fd); return -1; }
    int rc = -1;
    if (dup2(fileno(fp), STDOUT_FILENO) >= 0) {
        rc = rb_cli(argc, argv);
        fflush(stdout);
        dup2(saved_fd, STDOUT_FILENO);
    }
    fclose(fp);
    close(saved_fd);
    return rc;
}

static bool write_mock_macho_file(const char *path, uint32_t filetype, uint32_t platform,
                                  const char *install_name, const char *sign_id,
                                  const char *ent_xml) {
    const size_t link_off = 16384, img_sz = link_off + 256, entry = 4096;
    const uint64_t vm = UINT64_C(0x100000000);
    uint8_t *img = calloc(1, img_sz);
    if (!img) return false;
    size_t pos = 32;
    uint32_t ncmds = 0;

    /* LC_SEGMENT_64 __TEXT + __text */
    put_le32(img + pos, 0x19);
    put_le32(img + pos + 4, 152);
    memcpy(img + pos + 8, "__TEXT", 6);
    put_le64(img + pos + 24, vm);
    put_le64(img + pos + 32, link_off);
    put_le64(img + pos + 48, link_off);
    put_le32(img + pos + 56, 5);
    put_le32(img + pos + 60, 5);
    put_le32(img + pos + 64, 1);
    memcpy(img + pos + 72, "__text", 6);
    memcpy(img + pos + 88, "__TEXT", 6);
    put_le64(img + pos + 104, vm + entry);
    put_le64(img + pos + 112, 4);
    put_le32(img + pos + 120, (uint32_t)entry);
    put_le32(img + pos + 124, 2);
    put_le32(img + pos + 136, UINT32_C(0x80000400));
    pos += 152; ncmds++;

    /* LC_SEGMENT_64 __LINKEDIT */
    put_le32(img + pos, 0x19);
    put_le32(img + pos + 4, 72);
    memcpy(img + pos + 8, "__LINKEDIT", 10);
    put_le64(img + pos + 24, vm + link_off);
    put_le64(img + pos + 32, link_off);
    put_le64(img + pos + 40, link_off);
    put_le64(img + pos + 48, img_sz - link_off);
    put_le32(img + pos + 56, 1);
    put_le32(img + pos + 60, 1);
    pos += 72; ncmds++;

    if (filetype == 2) {
        /* LC_MAIN */
        put_le32(img + pos, UINT32_C(0x80000028));
        put_le32(img + pos + 4, 24);
        put_le64(img + pos + 8, entry);
        pos += 24; ncmds++;
    } else if (filetype == 6 && install_name) {
        /* LC_ID_DYLIB */
        size_t sl = strlen(install_name) + 1;
        uint32_t csz = (uint32_t)((24 + sl + 7) & ~(size_t)7);
        put_le32(img + pos, 0x0d);
        put_le32(img + pos + 4, csz);
        put_le32(img + pos + 8, 24);
        memcpy(img + pos + 24, install_name, sl);
        pos += csz; ncmds++;
    }

    /* LC_BUILD_VERSION */
    put_le32(img + pos, 0x32);
    put_le32(img + pos + 4, 24);
    put_le32(img + pos + 8, platform);
    put_le32(img + pos + 12, (17u << 16));
    put_le32(img + pos + 16, (18u << 16));
    pos += 24; ncmds++;

    /* LC_UUID */
    put_le32(img + pos, 0x1b);
    put_le32(img + pos + 4, 24);
    for (int k = 0; k < 16; ++k) img[pos + 8 + k] = (uint8_t)(0xb0 + k);
    pos += 24; ncmds++;

    put_le32(img, UINT32_C(0xfeedfacf));
    put_le32(img + 4, 0x0100000c);
    put_le32(img + 12, filetype);
    put_le32(img + 16, ncmds);
    put_le32(img + 20, (uint32_t)(pos - 32));
    put_le32(img + 24, filetype == 2 ? 0x200085 : 0x100085);
    put_le32(img + entry, UINT32_C(0xd65f03c0)); /* ret */

    CsOptions cso = {
        .identifier = sign_id ? sign_id : "org.example.mock",
        .page_size = 16384,
        .entitlements_xml = ent_xml ? (CsBytes){(const uint8_t *)ent_xml, strlen(ent_xml)}
                                    : (CsBytes){0},
    };
    uint8_t *signed_img = NULL;
    size_t signed_sz = 0;
    bool ok = false;
    if (cs_sign_macho((CsBytes){img, img_sz}, &cso, &signed_img, &signed_sz) == CS_OK) {
        ok = write_bytes(path, signed_img, signed_sz);
        free(signed_img);
    }
    free(img);
    if (ok) chmod(path, 0755);
    return ok;
}

static bool file_contains(const char *path, const char *needle) {
    Blob b = {0};
    if (!read_blob(path, &b)) return false;
    char *s = calloc(1, b.size + 1);
    bool found = false;
    if (s) {
        memcpy(s, b.bytes, b.size);
        found = strstr(s, needle) != NULL;
        free(s);
    }
    free(b.bytes);
    return found;
}

static void test_graph_release_entitlements_and_multitarget(Fixture *f) {
#define RUN_CLI(a) rb_cli((int)(sizeof(a) / sizeof((a)[0]) - 1), (a))
#define RUN_CAP(log, a) run_cli_capture((log), (int)(sizeof(a) / sizeof((a)[0]) - 1), (a))
    char rdir[128], swa[128], swb[128], gpath[192], out[192], out2[192], plan_log[192];
    char mock_cc[192], mock_ld[192], cli_ent[192], tgt_ent[192], appdir[192], ipa[192];
    char pre_app[192], pre_ext[192], pre_fw[192], pre_dy[192], info_p[192], ext_info_p[192];
    if (!CHECK(join(rdir, sizeof(rdir), f->root, "g4rel")) || !CHECK(!mkdir(rdir, 0700)) ||
        !CHECK(join(swa, sizeof(swa), rdir, "HostSw")) || !CHECK(!mkdir(swa, 0700)) ||
        !CHECK(join(swb, sizeof(swb), rdir, "OptSw")) || !CHECK(!mkdir(swb, 0700)) ||
        !CHECK(join(gpath, sizeof(gpath), rdir, "rel.rapidgraph")) ||
        !CHECK(join(out, sizeof(out), rdir, "out")) ||
        !CHECK(join(out2, sizeof(out2), rdir, "out2")) ||
        !CHECK(join(plan_log, sizeof(plan_log), rdir, "plan.log")) ||
        !CHECK(join(mock_cc, sizeof(mock_cc), rdir, "mock-cc")) ||
        !CHECK(join(mock_ld, sizeof(mock_ld), rdir, "mock-ld")) ||
        !CHECK(join(cli_ent, sizeof(cli_ent), rdir, "cli.entitlements")) ||
        !CHECK(join(tgt_ent, sizeof(tgt_ent), rdir, "tgt.entitlements")) ||
        !CHECK(join(appdir, sizeof(appdir), rdir, "Host.app")) ||
        !CHECK(join(ipa, sizeof(ipa), rdir, "Host.ipa")) ||
        !CHECK(join(pre_app, sizeof(pre_app), rdir, "pre_app.macho")) ||
        !CHECK(join(pre_ext, sizeof(pre_ext), rdir, "pre_ext.macho")) ||
        !CHECK(join(pre_fw, sizeof(pre_fw), rdir, "pre_fw.macho")) ||
        !CHECK(join(pre_dy, sizeof(pre_dy), rdir, "pre_dy.macho")) ||
        !CHECK(join(info_p, sizeof(info_p), rdir, "Host-Info.plist")) ||
        !CHECK(join(ext_info_p, sizeof(ext_info_p), rdir, "Widget-Info.plist")))
        return;

    const char *host_plist =
        PLIST("<key>CFBundleExecutable</key><string>Host</string>"
              "<key>CFBundleIdentifier</key><string>org.example.host</string>"
              "<key>CFBundleShortVersionString</key><string>1.0.0</string>"
              "<key>CFBundleVersion</key><string>1</string>");
    const char *widget_plist =
        PLIST("<key>CFBundleExecutable</key><string>Widget</string>"
              "<key>CFBundleIdentifier</key><string>org.example.host.widget</string>"
              "<key>CFBundleShortVersionString</key><string>1.0.0</string>"
              "<key>CFBundleVersion</key><string>1</string>");

    const char *cli_ent_xml =
        PLIST("<key>application-identifier</key><string>TEAM.org.example.host</string>");
    const char *tgt_ent_xml =
        PLIST("<key>application-identifier</key><string>TEAM.org.example.override</string>");

    if (!CHECK(put(f, "g4rel/HostSw/main.swift", "let host = 1\n")) ||
        !CHECK(put(f, "g4rel/OptSw/opt.swift", "let opt = 2\n")) ||
        !CHECK(put(f, "g4rel/cli.entitlements", cli_ent_xml)) ||
        !CHECK(put(f, "g4rel/tgt.entitlements", tgt_ent_xml)) ||
        !CHECK(put(f, "g4rel/Host-Info.plist", host_plist)) ||
        !CHECK(put(f, "g4rel/Widget-Info.plist", widget_plist)) ||
        !CHECK(write_mock_macho_file(pre_app, 2, 7, NULL, "org.example.host", cli_ent_xml)) ||
        !CHECK(write_mock_macho_file(pre_ext, 2, 7, NULL, "org.example.host.widget", tgt_ent_xml)) ||
        !CHECK(write_mock_macho_file(pre_fw, 6, 7, "@rpath/Kit.framework/Kit", "org.example.kit", NULL)) ||
        !CHECK(write_mock_macho_file(pre_dy, 6, 7, "@rpath/libHelper.dylib", "org.example.helper", NULL)))
        return;

    static const char sw_script[] =
        "#!/bin/sh\n"
        "batch=\"\"; rmi=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj > \"$o\"; done\n"
        "echo rmi > \"$rmi\"\n"
        "exit 0\n";
    char ld_script[1024];
    int sn = snprintf(ld_script, sizeof(ld_script),
        "#!/bin/sh\n"
        "out=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    -o) out=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "case \"$out\" in\n"
        "  *Widget) cp '%s' \"$out\";;\n"
        "  *Kit) cp '%s' \"$out\";;\n"
        "  *libHelper.dylib) cp '%s' \"$out\";;\n"
        "  *) cp '%s' \"$out\";;\n"
        "esac\n"
        "exit 0\n",
        pre_ext, pre_fw, pre_dy, pre_app);
    if (!CHECK(sn > 0 && (size_t)sn < sizeof(ld_script)) ||
        !CHECK(put(f, "g4rel/mock-cc", sw_script)) || !CHECK(!chmod(mock_cc, 0700)) ||
        !CHECK(put(f, "g4rel/mock-ld", ld_script)) || !CHECK(!chmod(mock_ld, 0700)))
        return;

    /* 1. --graph --configuration Release dry-run plan emits config=Release, opt=-O,
     *    flags=-dead_strip, and CLI --entitlements fallback. */
    char tsv[4096];
    int tn = snprintf(tsv, sizeof(tsv),
        "name\tRelMulti\n"
        "sw_target\tHostSw\town\t6\n"
        "sw_dir\tHostSw\t%s\n"
        "sw_target\tOptSw\tdep\t6\n"
        "sw_dir\tOptSw\t%s\n"
        "sw_flag\tOptSw\t-Osize\n"
        "link\tHost\tbin/Host.app/Host\torg.example.host\n"
        "link_platform\tHost\tios-simulator\n"
        "link_sw_dep\tHost\tHostSw\n"
        "link\tWidget\tbin/Host.app/PlugIns/Widget.appex/Widget\torg.example.host.widget\n"
        "link_platform\tWidget\tios-simulator\n"
        "link_info_plist\tWidget\t%s\n"
        "link_entitlements\tWidget\t%s\n"
        "link_sw_dep\tWidget\tHostSw\n"
        "link\tKit\tbin/Kit.framework/Kit\torg.example.kit\n"
        "link_platform\tKit\tios-simulator\n"
        "link_dylib\tKit\t1\n"
        "link_sw_dep\tKit\tOptSw\n"
        "link\tHelper\tFrameworks/libHelper.dylib\torg.example.helper\n"
        "link_platform\tHelper\tios-simulator\n"
        "link_dylib\tHelper\t1\n"
        "link_sw_dep\tHelper\tOptSw\n",
        swa, swb, ext_info_p, tgt_ent);
    if (!CHECK(tn > 0 && (size_t)tn < sizeof(tsv)) || !CHECK(put(f, "g4rel/rel.rapidgraph", tsv)))
        return;
    {
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out,
            "--configuration", "Release", "--entitlements", cli_ent,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link", "--dry-run", NULL
        };
        CHECK(RUN_CAP(plan_log, args) == 0);
        CHECK(file_contains(plan_log, "config=Release"));
        CHECK(file_contains(plan_log, "opt=-O"));
        CHECK(file_contains(plan_log, "flags=-dead_strip"));
        CHECK(file_contains(plan_log, cli_ent));
        CHECK(file_contains(plan_log, tgt_ent));
    }

    /* 2. Full compile + link + inside-out ad-hoc signing + multi-target .app + .ipa packaging. */
    {
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out2,
            "--configuration", "Release", "--entitlements", cli_ent,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link",
            "--app-bundle", appdir, "--info-plist", info_p,
            "--ipa", ipa, NULL
        };
        CHECK(RUN_CAP(plan_log, args) == 0);
    }

    /* Verify -O emitted for HostSw and not duplicated for OptSw (-Osize). */
    char sw_cmd_host[256], sw_cmd_opt[256], ld_cmd_host[256], ld_cmd_widget[256];
    CHECK(join(sw_cmd_host, sizeof(sw_cmd_host), out2, "swift/own/HostSw/cmd.txt"));
    CHECK(join(sw_cmd_opt, sizeof(sw_cmd_opt), out2, "swift/dep/OptSw/cmd.txt"));
    CHECK(join(ld_cmd_host, sizeof(ld_cmd_host), out2, "link/Host/cmd.txt"));
    CHECK(join(ld_cmd_widget, sizeof(ld_cmd_widget), out2, "link/Widget/cmd.txt"));
    CHECK(file_contains(sw_cmd_host, "\n-O\n"));
    CHECK(file_contains(sw_cmd_opt, "\n-Osize\n"));
    CHECK(!file_contains(sw_cmd_opt, "\n-O\n"));

    /* Verify -dead_strip + CLI --entitlements forwarded when link_entitlements unset,
     * and link_entitlements overrides CLI --entitlements when set. */
    CHECK(file_contains(ld_cmd_host, "\n-dead_strip\n"));
    CHECK(file_contains(ld_cmd_host, "\n--entitlements\n"));
    CHECK(file_contains(ld_cmd_host, cli_ent));
    CHECK(!file_contains(ld_cmd_host, tgt_ent));
    CHECK(file_contains(ld_cmd_widget, "\n-dead_strip\n"));
    CHECK(file_contains(ld_cmd_widget, tgt_ent));
    CHECK(!file_contains(ld_cmd_widget, cli_ent));

    /* Verify inside-out signing logs printed nested targets before outer app. */
    CHECK(file_contains(plan_log, "SIGN nested=Frameworks/libHelper.dylib kind=dylib identity=adhoc method=pure-c23"));
    CHECK(file_contains(plan_log, "SIGN nested=Frameworks/Kit.framework kind=framework identity=adhoc method=pure-c23"));
    CHECK(file_contains(plan_log, "SIGN nested=PlugIns/Widget.appex kind=appex identity=adhoc method=pure-c23"));
    CHECK(file_contains(plan_log, "SIGN app="));

    /* Verify .ipa contains host, appex, framework, dylib, Info.plists, and CodeResources. */
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Host'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Info.plist'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/_CodeSignature/CodeResources'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/PlugIns/Widget.appex/Widget'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/PlugIns/Widget.appex/Info.plist'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/PlugIns/Widget.appex/_CodeSignature/CodeResources'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Frameworks/Kit.framework/Kit'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Frameworks/Kit.framework/Info.plist'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Frameworks/Kit.framework/_CodeSignature/CodeResources'", ipa));
    CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Frameworks/libHelper.dylib'", ipa));

    /* Verify real codesign accepts every nested target and the outer app bundle. */
    if (access("/usr/bin/codesign", X_OK) == 0) {
        CHECK(shell("/usr/bin/codesign --verify --strict '%s/Frameworks/libHelper.dylib'", appdir));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s/Frameworks/Kit.framework'", appdir));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s/PlugIns/Widget.appex'", appdir));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s'", appdir));
    }

    /* 3. Debug configuration does NOT emit opt=-O or flags=-dead_strip. */
    {
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out,
            "--configuration", "Debug",
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link", "--dry-run", NULL
        };
        CHECK(RUN_CAP(plan_log, args) == 0);
        CHECK(!file_contains(plan_log, "config=Release"));
        CHECK(!file_contains(plan_log, "opt=-O"));
        CHECK(!file_contains(plan_log, "flags=-dead_strip"));
    }
#undef RUN_CAP
#undef RUN_CLI
}

/* Regression: (1) non-simulator iOS triples (and shorthand "ios") default link_platform to "ios"
 * and C triple to arm64-apple-ios<minos> without requiring per-target link_platform lines;
 * (2) rg_package_release ignores nested .appex/.framework targets placed before the host .app target. */
static void test_device_ios_defaults_and_nested_order(Fixture *f) {
    char base[128], out[160], mock_sw[160], mock_cc[160], mock_ld[160], gpath[160], plan_log[160];
    char c_dir[160], c_src[192], sw_dir[160], sw_src[192], appdir[192], ipa[192];
    char stub_exe[192], stub_dylib[192], c_args_log[192];
    if (!CHECK(join(base, sizeof(base), f->root, "devios")) ||
        !CHECK(mkdir(base, 0700) == 0) ||
        !CHECK(join(out, sizeof(out), base, "out")) ||
        !CHECK(join(mock_sw, sizeof(mock_sw), base, "mock_sw.sh")) ||
        !CHECK(join(mock_cc, sizeof(mock_cc), base, "mock_cc.sh")) ||
        !CHECK(join(mock_ld, sizeof(mock_ld), base, "mock_ld.sh")) ||
        !CHECK(join(gpath, sizeof(gpath), base, "devios.rapidgraph")) ||
        !CHECK(join(plan_log, sizeof(plan_log), base, "plan.log")) ||
        !CHECK(join(c_dir, sizeof(c_dir), base, "CHelp")) ||
        !CHECK(mkdir(c_dir, 0700) == 0) ||
        !CHECK(join(c_src, sizeof(c_src), c_dir, "h.c")) ||
        !CHECK(join(sw_dir, sizeof(sw_dir), base, "Sw")) ||
        !CHECK(mkdir(sw_dir, 0700) == 0) ||
        !CHECK(join(sw_src, sizeof(sw_src), sw_dir, "a.swift")) ||
        !CHECK(join(appdir, sizeof(appdir), out, "Host.app")) ||
        !CHECK(join(ipa, sizeof(ipa), out, "Host.ipa")) ||
        !CHECK(join(stub_exe, sizeof(stub_exe), base, "stub_exe")) ||
        !CHECK(join(stub_dylib, sizeof(stub_dylib), base, "stub_dylib")) ||
        !CHECK(join(c_args_log, sizeof(c_args_log), base, "c_args.txt"))) return;

    CHECK(shell("printf 'int main(void){return 0;}\\n' | /usr/bin/clang -x c - -o '%s'", stub_exe));
    CHECK(shell("printf 'int k(void){return 1;}\\n' | /usr/bin/clang -x c -dynamiclib -install_name @rpath/Kit.framework/Kit - -o '%s'", stub_dylib));
    CHECK(put(f, "devios/CHelp/h.c", "int h(void){return 2;}\n"));
    CHECK(put(f, "devios/Sw/a.swift", "public func hi() {}\n"));

    const char *sw_body =
        "#!/bin/sh\n"
        "out=''; batch=''\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) out=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "[ -n \"$out\" ] && { mkdir -p \"$(dirname \"$out\")\"; printf 'RMI' > \"$out\"; }\n"
        "[ -n \"$batch\" ] && awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do mkdir -p \"$(dirname \"$o\")\"; printf 'OBJ' > \"$o\"; done\n"
        "exit 0\n";
    char cc_body[1024];
    snprintf(cc_body, sizeof(cc_body),
             "#!/bin/sh\n"
             "printf '%%s\\n' \"$@\" > '%s'\n"
             "out=''\n"
             "prev=''\n"
             "for a in \"$@\"; do\n"
             "  [ \"$prev\" = '-o' ] && out=\"$a\"\n"
             "  prev=\"$a\"\n"
             "done\n"
             "[ -n \"$out\" ] && { mkdir -p \"$(dirname \"$out\")\"; printf 'OBJ' > \"$out\"; }\n"
             "exit 0\n",
             c_args_log);
    char ld_body[1024];
    snprintf(ld_body, sizeof(ld_body),
             "#!/bin/sh\n"
             "out=''; is_dylib=0\n"
             "prev=''\n"
             "for a in \"$@\"; do\n"
             "  [ \"$prev\" = '-o' ] && out=\"$a\"\n"
             "  [ \"$a\" = '-dylib' ] && is_dylib=1\n"
             "  prev=\"$a\"\n"
             "done\n"
             "mkdir -p \"$(dirname \"$out\")\"\n"
             "if [ \"$is_dylib\" = 1 ]; then cp '%s' \"$out\"; else cp '%s' \"$out\"; fi\n"
             "exit 0\n",
             stub_dylib, stub_exe);
    if (!CHECK(put(f, "devios/mock_sw.sh", sw_body)) || !CHECK(!chmod(mock_sw, 0700)) ||
        !CHECK(put(f, "devios/mock_cc.sh", cc_body)) || !CHECK(!chmod(mock_cc, 0700)) ||
        !CHECK(put(f, "devios/mock_ld.sh", ld_body)) || !CHECK(!chmod(mock_ld, 0700))) return;

    char gtext[2048];
    snprintf(gtext, sizeof(gtext),
             "name\tDevIosOrder\n"
             "minos\t17.0\n"
             "sdk\t%s\n"
             "sdk_version\t27.3\n"
             "target_triple\tarm64-apple-ios17.0\n"
             "compiler\t%s\n"
             "cc\t%s\n"
             "linker\t%s\n"
             "c_target\tCHelp\t%s\n"
             "sw_target\tSw\town\t5\tDevIosOrder\n"
             "sw_dir\tSw\t%s\n"
             "link\tWidget\tbin/Host.app/PlugIns/Widget.appex/Widget\torg.example.dev.widget\n"
             "link_sign\tWidget\t1\n"
             "link\tKit\tbin/Host.app/Frameworks/Kit.framework/Kit\torg.example.dev.kit\n"
             "link_dylib\tKit\t1\n"
             "link_sign\tKit\t1\n"
             "link\tHost\tbin/Host.app/Host\torg.example.dev\n"
             "link_sign\tHost\t1\n",
             f->root, mock_sw, mock_cc, mock_ld, c_dir, sw_dir);
    CHECK(put(f, "devios/devios.rapidgraph", gtext));

#define RUN_DEV(logp, args_arr) run_cli_capture((logp), (int)(sizeof(args_arr) / sizeof((args_arr)[0]) - 1), (args_arr))
    /* 1. Dry-run with arm64-apple-ios17.0 defaults every link target to plat=ios. */
    {
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out,
            "--configuration", "Release", "--link", "--dry-run", NULL
        };
        CHECK(RUN_DEV(plan_log, args) == 0);
        CHECK(file_contains(plan_log, "lnk Widget"));
        CHECK(file_contains(plan_log, "plat=ios "));
        CHECK(!file_contains(plan_log, "plat=ios-simulator"));
    }

    /* 2. Full build with shorthand --triple ios: C uses arm64-apple-ios17.0, link uses plat=ios,
     *    rg_package_release selects Host.app/Host despite Widget.appex/Kit.framework appearing first,
     *    Info.plist has iPhoneOS + org.example.dev, and codesign passes. */
    {
        const char *args[] = {
            "rapidc-build", "--graph", gpath, "--output", out,
            "--triple", "ios", "--configuration", "Release", "--link",
            "--app-bundle", appdir, "--ipa", ipa, NULL
        };
        CHECK(RUN_DEV(plan_log, args) == 0);
        CHECK(file_contains(c_args_log, "arm64-apple-ios17.0\n"));
        CHECK(!file_contains(c_args_log, "-simulator"));
        CHECK(file_contains(plan_log, "SIGN nested=Frameworks/Kit.framework kind=framework"));
        CHECK(file_contains(plan_log, "SIGN nested=PlugIns/Widget.appex kind=appex"));
        CHECK(file_contains(plan_log, "IPA path="));
        CHECK(shell("plutil -p '%s/Info.plist' | grep -q 'iPhoneOS'", appdir));
        CHECK(shell("plutil -p '%s/Info.plist' | grep -q 'org.example.dev'", appdir));
        CHECK(shell("unzip -l '%s' | grep -q 'Payload/Host.app/Host'", ipa));
        if (access("/usr/bin/codesign", X_OK) == 0) {
            CHECK(shell("/usr/bin/codesign --verify --deep --strict '%s'", appdir));
        }
    }
#undef RUN_DEV
}

static void test_cms_signing(Fixture *f) {
    if (access("/usr/bin/codesign", X_OK) != 0) return;
    if (shell("command -v openssl >/dev/null 2>&1") != true) return;
    char dir[256], cnf[300], rsa_key[300], rsa_cert[300], rsa_p12[300];
    char rsa_cert_der[300], rsa_k8[300], rsa_k1[300];
    char ec_key[300], ec_cert[300], ec_p12[300], ec_cert_der[300], ec_k8[300], ec_k1[300];
    CHECK(join(dir, sizeof(dir), f->root, "cmstest"));
    CHECK(mkdir(dir, 0755) == 0);
    CHECK(join(cnf, sizeof(cnf), dir, "ext.cnf"));
    CHECK(join(rsa_key, sizeof(rsa_key), dir, "rsa_key.pem"));
    CHECK(join(rsa_cert, sizeof(rsa_cert), dir, "rsa_cert.pem"));
    CHECK(join(rsa_p12, sizeof(rsa_p12), dir, "rsa.p12"));
    CHECK(join(rsa_cert_der, sizeof(rsa_cert_der), dir, "rsa_cert.der"));
    CHECK(join(rsa_k8, sizeof(rsa_k8), dir, "rsa_k8.der"));
    CHECK(join(rsa_k1, sizeof(rsa_k1), dir, "rsa_k1.der"));
    CHECK(join(ec_key, sizeof(ec_key), dir, "ec_key.pem"));
    CHECK(join(ec_cert, sizeof(ec_cert), dir, "ec_cert.pem"));
    CHECK(join(ec_p12, sizeof(ec_p12), dir, "ec.p12"));
    CHECK(join(ec_cert_der, sizeof(ec_cert_der), dir, "ec_cert.der"));
    CHECK(join(ec_k8, sizeof(ec_k8), dir, "ec_k8.der"));
    CHECK(join(ec_k1, sizeof(ec_k1), dir, "ec_k1.der"));

    /* Disposable ephemeral self-signed certs strictly inside f->root; no keychain touched. */
    static const char cnf_text[] =
        "[req]\n"
        "distinguished_name = dn\n"
        "x509_extensions = v3\n"
        "prompt = no\n"
        "[dn]\n"
        "CN = Test Ephemeral Signer\n"
        "OU = TESTTEAM01\n"
        "[v3]\n"
        "basicConstraints = critical,CA:FALSE\n"
        "keyUsage = critical,digitalSignature\n"
        "extendedKeyUsage = codeSigning\n";
    CHECK(write_bytes(cnf, cnf_text, sizeof(cnf_text) - 1));
    CHECK(shell("openssl req -x509 -newkey rsa:2048 -nodes -keyout '%s' -out '%s' -days 1 -config '%s' 2>/dev/null",
                rsa_key, rsa_cert, cnf));
    CHECK(shell("openssl pkcs12 -export -out '%s' -inkey '%s' -in '%s' -passout pass:testpw 2>/dev/null",
                rsa_p12, rsa_key, rsa_cert));
    CHECK(shell("openssl x509 -in '%s' -outform DER -out '%s'", rsa_cert, rsa_cert_der));
    CHECK(shell("openssl pkcs8 -topk8 -nocrypt -in '%s' -outform DER -out '%s'", rsa_key, rsa_k8));
    CHECK(shell("openssl rsa -in '%s' -outform DER -out '%s' 2>/dev/null", rsa_key, rsa_k1));

    CHECK(shell("openssl ecparam -name prime256v1 -genkey -noout -out '%s' 2>/dev/null", ec_key));
    CHECK(shell("openssl req -x509 -new -key '%s' -out '%s' -days 1 -config '%s' 2>/dev/null",
                ec_key, ec_cert, cnf));
    CHECK(shell("openssl pkcs12 -export -out '%s' -inkey '%s' -in '%s' -passout pass:testpw 2>/dev/null",
                ec_p12, ec_key, ec_cert));
    CHECK(shell("openssl x509 -in '%s' -outform DER -out '%s'", ec_cert, ec_cert_der));
    CHECK(shell("openssl pkcs8 -topk8 -nocrypt -in '%s' -outform DER -out '%s'", ec_key, ec_k8));
    CHECK(shell("openssl ec -in '%s' -outform DER -out '%s' 2>/dev/null", ec_key, ec_k1));

    /* Compile a minimal unsigned arm64 Mach-O fixture. */
    char c_src[300], lib_src[300], bin_in[300], dylib_in[300];
    CHECK(join(c_src, sizeof(c_src), dir, "main.c"));
    CHECK(join(lib_src, sizeof(lib_src), dir, "lib.c"));
    CHECK(join(bin_in, sizeof(bin_in), dir, "unsigned_app"));
    CHECK(join(dylib_in, sizeof(dylib_in), dir, "unsigned_lib.dylib"));
    static const char main_c[] = "int main(void) { return 0; }\n";
    static const char lib_c[] = "int cms_helper(void) { return 7; }\n";
    CHECK(write_bytes(c_src, main_c, sizeof(main_c) - 1));
    CHECK(write_bytes(lib_src, lib_c, sizeof(lib_c) - 1));
    CHECK(shell("clang -arch arm64 '%s' -o '%s'", c_src, bin_in));
    CHECK(shell("clang -arch arm64 -dynamiclib '%s' -o '%s'", lib_src, dylib_in));

    Blob img = {0}, lib_img = {0};
    Blob rp12 = {0}, ep12 = {0}, rc = {0}, rk8 = {0}, rk1 = {0}, ec = {0}, ek8 = {0}, ek1 = {0};
    CHECK(read_blob(bin_in, &img));
    CHECK(read_blob(dylib_in, &lib_img));
    CHECK(read_blob(rsa_p12, &rp12));
    CHECK(read_blob(ec_p12, &ep12));
    CHECK(read_blob(rsa_cert_der, &rc));
    CHECK(read_blob(rsa_k8, &rk8));
    CHECK(read_blob(rsa_k1, &rk1));
    CHECK(read_blob(ec_cert_der, &ec));
    CHECK(read_blob(ec_k8, &ek8));
    CHECK(read_blob(ec_k1, &ek1));

    static const char ent_xml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict><key>org.example.cms</key><true/></dict></plist>\n";

    struct {
        const char *name;
        CsSigner signer;
        uint32_t version, page;
    } cases[] = {
        {"rsa_p12_20400", {.p12 = {rp12.bytes, rp12.size}, .p12_password = "testpw"}, 0x20400, 16384},
        {"rsa_p12_20500", {.p12 = {rp12.bytes, rp12.size}, .p12_password = "testpw"}, 0x20500, 4096},
        {"ec_p12", {.p12 = {ep12.bytes, ep12.size}, .p12_password = "testpw"}, 0x20400, 16384},
        {"rsa_pkcs8", {.cert_der = {rc.bytes, rc.size}, .key_der = {rk8.bytes, rk8.size}}, 0x20400, 16384},
        {"rsa_pkcs1", {.cert_der = {rc.bytes, rc.size}, .key_der = {rk1.bytes, rk1.size}}, 0x20400, 16384},
        {"ec_pkcs8", {.cert_der = {ec.bytes, ec.size}, .key_der = {ek8.bytes, ek8.size}}, 0x20400, 16384},
        {"ec_sec1", {.cert_der = {ec.bytes, ec.size}, .key_der = {ek1.bytes, ek1.size}}, 0x20400, 16384},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CsOptions cso = {
            .identifier = "org.example.cmstest",
            .page_size = cases[i].page,
            .version = cases[i].version,
            .entitlements_xml = {(const uint8_t *)ent_xml, sizeof(ent_xml) - 1},
            .signer = &cases[i].signer,
        };
        uint8_t *out = NULL;
        size_t out_n = 0;
        CHECK(cs_sign_macho((CsBytes){img.bytes, img.size}, &cso, &out, &out_n) == CS_OK);
        CsInfo info = {0};
        CHECK(out && cs_verify_macho((CsBytes){out, out_n}, (CsBytes){0}, &info) == CS_OK);
        CHECK(info.flags == 0 && info.cms.size > 0 && info.entitlements_der.size > 0);
        char sp[320];
        CHECK(join(sp, sizeof(sp), dir, cases[i].name));
        CHECK(out && write_bytes(sp, out, out_n));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s' >/dev/null 2>&1", sp));
        if (i == 0 && out) {
            /* Tamper one byte of the CMS blob and confirm codesign rejects it. */
            size_t cms_off = (size_t)(info.cms.data - out) + info.cms.size - 16;
            out[cms_off] ^= 0xff;
            char tp[320];
            CHECK(join(tp, sizeof(tp), dir, "tampered_cms"));
            CHECK(write_bytes(tp, out, out_n));
            CHECK(!shell("/usr/bin/codesign --verify --strict '%s' >/dev/null 2>&1", tp));
            /* Tamper one code byte and confirm pure-C23 verifier rejects it. */
            out[cms_off] ^= 0xff;
            out[4096] ^= 0x01;
            CHECK(cs_verify_macho((CsBytes){out, out_n}, (CsBytes){0}, NULL) == CS_PAGE_MISMATCH);
        }
        free(out);
    }

    /* Negative credential checks. */
    {
        uint8_t *out = NULL;
        size_t out_n = 0;
        CsSigner wrong_pw = {.p12 = {rp12.bytes, rp12.size}, .p12_password = "wrong"};
        CsOptions cso = {.identifier = "org.example.neg", .signer = &wrong_pw};
        CHECK(cs_sign_macho((CsBytes){img.bytes, img.size}, &cso, &out, &out_n) == CS_BAD_SIGNATURE);
        CsSigner mismatch = {.cert_der = {rc.bytes, rc.size}, .key_der = {ek8.bytes, ek8.size}};
        cso.signer = &mismatch;
        CHECK(cs_sign_macho((CsBytes){img.bytes, img.size}, &cso, &out, &out_n) == CS_BAD_SIGNATURE);
        CsSigner both = {.p12 = {rp12.bytes, rp12.size}, .cert_der = {rc.bytes, rc.size}, .key_der = {rk8.bytes, rk8.size}};
        cso.signer = &both;
        CHECK(cs_sign_macho((CsBytes){img.bytes, img.size}, &cso, &out, &out_n) == CS_INVALID_ARGUMENT);
    }

    /* Multi-target .app bundle signed inside-out with CMS via ab_build(). */
    {
        static const uint8_t res_data[] = "hello cms bundle";
        CsSigner rsa_signer = {.p12 = {rp12.bytes, rp12.size}, .p12_password = "testpw"};
        AbTarget targets[] = {
            {.kind = AB_APP, .path = "", .executable = "CmsApp",
             .identifier = "org.example.cmsapp", .binary = {img.bytes, img.size},
             .entitlements_xml = {(const uint8_t *)ent_xml, sizeof(ent_xml) - 1}},
            {.kind = AB_FRAMEWORK, .path = "Frameworks/Kit.framework", .executable = "Kit",
             .identifier = "org.example.cmskit", .binary = {lib_img.bytes, lib_img.size}},
            {.kind = AB_DYLIB, .path = "Frameworks/libSub.dylib",
             .identifier = "org.example.cmssub", .binary = {lib_img.bytes, lib_img.size}},
        };
        AbFile res = {.path = "data.txt", .data = {res_data, sizeof(res_data) - 1}, .mode = 0644};
        AbOptions abo = {
            .name = "CmsApp.app", .targets = targets, .target_count = 3,
            .resources = &res, .resource_count = 1,
            .minimum_os = "17.0", .signer = &rsa_signer,
        };
        AbBundle bundle = {0};
        CHECK(ab_build(&abo, &bundle) == AB_OK);
        CHECK(ab_write(&bundle, dir) == AB_OK);
        ab_free(&bundle);
        char app_path[320];
        CHECK(join(app_path, sizeof(app_path), dir, "CmsApp.app"));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s/Frameworks/libSub.dylib' >/dev/null 2>&1", app_path));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s/Frameworks/Kit.framework' >/dev/null 2>&1", app_path));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s' >/dev/null 2>&1", app_path));
    }

    /* End-to-end rapidc-build CLI tests (--sign-p12, --sign-cert/--sign-key, --sign-identity path.p12). */
    {
        char mock_cc[300], mock_ld[300], sw_dir[300], sw_file[320], gpath[300], out_dir[300];
        char app_p12[300], app_der[300], app_id[300], log_p[300], ent_p[300], info_p[300];
        CHECK(join(mock_cc, sizeof(mock_cc), dir, "mock_cc.sh"));
        CHECK(join(mock_ld, sizeof(mock_ld), dir, "mock_ld.sh"));
        CHECK(join(sw_dir, sizeof(sw_dir), dir, "sw"));
        CHECK(mkdir(sw_dir, 0755) == 0);
        CHECK(join(sw_file, sizeof(sw_file), sw_dir, "main.swift"));
        CHECK(join(gpath, sizeof(gpath), dir, "cms.tsv"));
        CHECK(join(out_dir, sizeof(out_dir), dir, "out"));
        CHECK(join(app_p12, sizeof(app_p12), dir, "CliP12.app"));
        CHECK(join(app_der, sizeof(app_der), dir, "CliDer.app"));
        CHECK(join(app_id, sizeof(app_id), dir, "CliId.app"));
        CHECK(join(log_p, sizeof(log_p), dir, "cli.log"));
        CHECK(join(ent_p, sizeof(ent_p), dir, "ent.plist"));
        CHECK(join(info_p, sizeof(info_p), dir, "Info.plist"));
        static const char sw_src[] = "public func cmsDemo() {}\n";
        CHECK(write_bytes(sw_file, sw_src, sizeof(sw_src) - 1));
        static const char cc_body[] =
            "#!/bin/sh\n"
            "batch=\"\"; rmi=\"\"\n"
            "while [ $# -gt 0 ]; do\n"
            "  case \"$1\" in\n"
            "    --batch) batch=\"$2\"; shift 2;;\n"
            "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
            "    *) shift;;\n"
            "  esac\n"
            "done\n"
            "awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj > \"$o\"; done\n"
            "echo rmi > \"$rmi\"\n"
            "exit 0\n";
        CHECK(write_bytes(mock_cc, cc_body, sizeof(cc_body) - 1) && chmod(mock_cc, 0755) == 0);
        CHECK(write_bytes(ent_p, ent_xml, sizeof(ent_xml) - 1));
        static const char info_xml[] =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>"
            "<key>CFBundleExecutable</key><string>CmsCli</string>"
            "<key>CFBundleIdentifier</key><string>org.example.cmscli</string>"
            "<key>CFBundleShortVersionString</key><string>1.0</string>"
            "<key>CFBundleVersion</key><string>1</string>"
            "<key>CFBundlePackageType</key><string>APPL</string>"
            "</dict></plist>\n";
        CHECK(write_bytes(info_p, info_xml, sizeof(info_xml) - 1));
        char ld_body[1024];
        int ld_n = snprintf(ld_body, sizeof(ld_body),
                            "#!/bin/sh\nset -e\nout=\"\"\nwhile [ $# -gt 0 ]; do\n"
                            "  if [ \"$1\" = \"-o\" ]; then out=\"$2\"; shift 2; else shift; fi\ndone\n"
                            "mkdir -p \"$(dirname \"$out\")\"\n"
                            "case \"$out\" in\n"
                            "  *.dylib) cp '%s' \"$out\";;\n"
                            "  *) cp '%s' \"$out\";;\n"
                            "esac\n"
                            "chmod 755 \"$out\"\n", dylib_in, bin_in);
        CHECK(ld_n > 0 && write_bytes(mock_ld, ld_body, (size_t)ld_n) && chmod(mock_ld, 0755) == 0);
        char gbody[1024];
        int g_n = snprintf(gbody, sizeof(gbody),
                           "name\tCmsCliGraph\n"
                           "sw_target\tCmsSw\town\t6\n"
                           "sw_dir\tCmsSw\t%s\n"
                           "link\tCmsCli\tbin/CmsCli.app/CmsCli\torg.example.cmscli\n"
                           "link_platform\tCmsCli\tios-simulator\n"
                           "link_sw_dep\tCmsCli\tCmsSw\n"
                           "link\tCmsSub\tbin/CmsCli.app/Frameworks/libCmsSub.dylib\torg.example.cmssub\n"
                           "link_platform\tCmsSub\tios-simulator\n"
                           "link_dylib\tCmsSub\t1\n"
                           "link_sw_dep\tCmsSub\tCmsSw\n", sw_dir);
        CHECK(g_n > 0 && write_bytes(gpath, gbody, (size_t)g_n));

#define RUN_CMS_CLI(log_file, ...) do { \
    int saved_out_ = dup(STDOUT_FILENO), saved_err_ = dup(STDERR_FILENO); \
    int lfd_ = open((log_file), O_WRONLY | O_CREAT | O_TRUNC, 0644); \
    if (lfd_ >= 0) { dup2(lfd_, STDOUT_FILENO); dup2(lfd_, STDERR_FILENO); close(lfd_); } \
    const char *argv_[] = __VA_ARGS__; \
    int argc_ = 0; while (argv_[argc_]) argc_++; \
    int rc_ = rb_cli(argc_, argv_); \
    fflush(stdout); fflush(stderr); \
    dup2(saved_out_, STDOUT_FILENO); dup2(saved_err_, STDERR_FILENO); \
    close(saved_out_); close(saved_err_); \
    CHECK(rc_ == 0); \
    if (rc_ != 0) { \
        Blob lb_ = {0}; \
        if (read_blob((log_file), &lb_)) { fwrite(lb_.bytes, 1, lb_.size, stderr); free(lb_.bytes); } \
    } \
} while (0)

        RUN_CMS_CLI(log_p, {
            "rapidc-build", "--graph", gpath, "--output", out_dir,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link",
            "--app-bundle", app_p12, "--info-plist", info_p, "--entitlements", ent_p,
            "--sign-p12", rsa_p12, "--sign-p12-password", "testpw", NULL
        });
        CHECK(file_contains(log_p, "SIGN nested=Frameworks/libCmsSub.dylib kind=dylib identity=cms method=pure-c23"));
        CHECK(file_contains(log_p, "identity=cms method=pure-c23"));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s/Frameworks/libCmsSub.dylib' >/dev/null 2>&1", app_p12));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s' >/dev/null 2>&1", app_p12));

        RUN_CMS_CLI(log_p, {
            "rapidc-build", "--graph", gpath, "--output", out_dir,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link",
            "--app-bundle", app_der, "--info-plist", info_p, "--entitlements", ent_p,
            "--sign-cert", ec_cert_der, "--sign-key", ec_k8, NULL
        });
        CHECK(file_contains(log_p, "identity=cms method=pure-c23"));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s' >/dev/null 2>&1", app_der));

        CHECK(setenv("RAPIDC_SIGN_P12_PASSWORD", "testpw", 1) == 0);
        RUN_CMS_CLI(log_p, {
            "rapidc-build", "--graph", gpath, "--output", out_dir,
            "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
            "--compiler", mock_cc, "--linker", mock_ld, "--link",
            "--app-bundle", app_id, "--info-plist", info_p,
            "--sign-identity", ec_p12, NULL
        });
        unsetenv("RAPIDC_SIGN_P12_PASSWORD");
        CHECK(file_contains(log_p, "method=pure-c23"));
        CHECK(shell("/usr/bin/codesign --verify --strict '%s' >/dev/null 2>&1", app_id));

        RUN_CMS_CLI(log_p, {"rapidc-build", "--validate-app", app_p12, NULL});
        CHECK(file_contains(log_p, "PASS cms_signature:"));
        CHECK(file_contains(log_p, "PASS bundle_id_match:"));
#undef RUN_CMS_CLI
    }

    free(img.bytes); free(lib_img.bytes);
    free(rp12.bytes); free(ep12.bytes); free(rc.bytes); free(rk8.bytes); free(rk1.bytes);
    free(ec.bytes); free(ek8.bytes); free(ek1.bytes);
}

static void test_incremental_fast_hit_skeleton_and_dylib(Fixture *f) {
    char inc_dir[192], src_lib[192], src_app[192], res_dir[192], out_dir[192], cache_dir[192];
    char app_dir[192], gpath[192], mock_cc[192], mock_ld[192], info_p[192], log_p[192];
    char exe_tmpl[192], dylib_tmpl[192];
    if (!CHECK(join(inc_dir, sizeof(inc_dir), f->root, "inc")) ||
        !CHECK(!mkdir(inc_dir, 0700)) ||
        !CHECK(join(src_lib, sizeof(src_lib), inc_dir, "Lib")) ||
        !CHECK(join(src_app, sizeof(src_app), inc_dir, "App")) ||
        !CHECK(join(res_dir, sizeof(res_dir), inc_dir, "Res")) ||
        !CHECK(join(out_dir, sizeof(out_dir), inc_dir, "out")) ||
        !CHECK(join(cache_dir, sizeof(cache_dir), inc_dir, "cache")) ||
        !CHECK(join(app_dir, sizeof(app_dir), out_dir, "IncDemo.app")) ||
        !CHECK(join(gpath, sizeof(gpath), inc_dir, "graph.tsv")) ||
        !CHECK(join(mock_cc, sizeof(mock_cc), inc_dir, "mock-cc")) ||
        !CHECK(join(mock_ld, sizeof(mock_ld), inc_dir, "mock-ld")) ||
        !CHECK(join(info_p, sizeof(info_p), inc_dir, "Info.plist")) ||
        !CHECK(join(log_p, sizeof(log_p), inc_dir, "run.log")) ||
        !CHECK(join(exe_tmpl, sizeof(exe_tmpl), inc_dir, "tmpl_exe")) ||
        !CHECK(join(dylib_tmpl, sizeof(dylib_tmpl), inc_dir, "tmpl_dylib")) ||
        !CHECK(!mkdir(src_lib, 0700)) || !CHECK(!mkdir(src_app, 0700)) ||
        !CHECK(!mkdir(res_dir, 0700)) || !CHECK(!mkdir(out_dir, 0700)) ||
        !CHECK(!mkdir(cache_dir, 0700)))
        return;

    /* 1. Direct fs_gen / clone / swap unit tests (including same-size 1-byte edit). */
    char fp1[256], clone_p[256], swap_a[256], swap_b[256];
    CHECK(join(fp1, sizeof(fp1), src_app, "main.swift"));
    CHECK(put(f, "inc/App/main.swift", "let x = 1\n"));
    uint8_t d1[32], d2[32], d3[32];
    CHECK(fs_gen_source(src_app, d1));
    CHECK(fs_gen_source(src_app, d2));
    CHECK(memcmp(d1, d2, 32) == 0);
    /* Same-size 1-byte edit must invalidate the generation stamp. */
    CHECK(put(f, "inc/App/main.swift", "let x = 2\n"));
    CHECK(fs_gen_source(src_app, d3));
    CHECK(memcmp(d1, d3, 32) != 0);
    CHECK(fs_gen_path(fp1, d1));
    CHECK(put(f, "inc/App/main.swift", "let x = 3\n"));
    CHECK(fs_gen_path(fp1, d2));
    CHECK(memcmp(d1, d2, 32) != 0);
    CHECK(join(clone_p, sizeof(clone_p), inc_dir, "cloned_app"));
    CHECK(fs_clone_tree(src_app, clone_p));
    CHECK(file_contains(clone_p[0] ? fp1 : "", "let x = 3\n"));
    CHECK(join(swap_a, sizeof(swap_a), inc_dir, "swap_a"));
    CHECK(join(swap_b, sizeof(swap_b), inc_dir, "swap_b"));
    CHECK(!mkdir(swap_a, 0700) && !mkdir(swap_b, 0700));
    CHECK(put(f, "inc/swap_a/tag", "AAA"));
    CHECK(put(f, "inc/swap_b/tag", "BBB"));
    CHECK(fs_swap_or_rename(swap_a, swap_b, true));
    char tag_b[256];
    CHECK(join(tag_b, sizeof(tag_b), swap_b, "tag"));
    CHECK(file_contains(tag_b, "AAA"));

    /* 2. Full --graph --link --dynamic-deps flow: cold -> fast-hit -> edit -> tamper. */
    CHECK(put(f, "inc/Lib/Lib.swift", "public func val() -> Int { return 1 }\n"));
    CHECK(put(f, "inc/Res/hello.txt", "resource-payload-v1\n"));
    CHECK(put(f, "inc/Info.plist",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<plist version=\"1.0\"><dict>"
              "<key>CFBundleExecutable</key><string>IncDemo</string>"
              "<key>CFBundleIdentifier</key><string>org.example.incdemo</string>"
              "<key>CFBundleShortVersionString</key><string>1.0</string>"
              "<key>CFBundleVersion</key><string>1</string>"
              "</dict></plist>\n"));

    /* Minimal valid arm64 Mach-O executable and dylib templates (using clang -x c). */
    char c_exe[256], c_dylib[256];
    CHECK(join(c_exe, sizeof(c_exe), inc_dir, "dummy.c"));
    CHECK(join(c_dylib, sizeof(c_dylib), inc_dir, "dummy_lib.c"));
    CHECK(put(f, "inc/dummy.c", "int main(void) { return 0; }\n"));
    CHECK(put(f, "inc/dummy_lib.c", "int inc_lib_fn(void) { return 42; }\n"));
    if (!CHECK(shell("clang -arch arm64 -mmacosx-version-min=15.0 '%s' -o '%s'", c_exe, exe_tmpl)) ||
        !CHECK(shell("clang -arch arm64 -dynamiclib -install_name @rpath/RapidDeps.dylib -mmacosx-version-min=15.0 '%s' -o '%s'", c_dylib, dylib_tmpl)))
        return;

    const char *cc_script =
        "#!/bin/sh\n"
        "batch=\"\"; rmi=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj > \"$o\"; done\n"
        "echo rmi > \"$rmi\"\n"
        "exit 0\n";
    char ld_script[1024];
    snprintf(ld_script, sizeof(ld_script),
             "#!/bin/sh\n"
             "out=''; is_dylib=0\n"
             "while [ $# -gt 0 ]; do\n"
             "  case \"$1\" in\n"
             "    -o) out=\"$2\"; shift 2;;\n"
             "    -dylib) is_dylib=1; shift;;\n"
             "    *) shift;;\n"
             "  esac\n"
             "done\n"
             "if [ \"$is_dylib\" = 1 ]; then cp '%s' \"$out\"; else cp '%s' \"$out\"; fi\n"
             "exit 0\n",
             dylib_tmpl, exe_tmpl);
    CHECK(put(f, "inc/mock-cc", cc_script) && !chmod(mock_cc, 0700));
    CHECK(put(f, "inc/mock-ld", ld_script) && !chmod(mock_ld, 0700));

    char gbuf[2048], res_src_file[256];
    CHECK(join(res_src_file, sizeof(res_src_file), res_dir, "hello.txt"));
    snprintf(gbuf, sizeof(gbuf),
             "name\tIncDemo\n"
             "minos\t17.0\n"
             "sdk_version\t18.0\n"
             "target_triple\tarm64-apple-ios17.0-simulator\n"
             "sw_target\tLib\tdep\t5\t\t0\n"
             "sw_dir\tLib\t%s\n"
             "sw_target\tApp\town\t5\t\t0\n"
             "sw_dir\tApp\t%s\n"
             "sw_dep\tApp\tLib\n"
             "res_copy\t%s\thello.txt\n"
             "link\tIncDemo\t%s/IncDemo.app/IncDemo\torg.example.incdemo\n"
             "link_platform\tIncDemo\tios-simulator\n"
             "link_sw_dep\tIncDemo\tApp\n"
             "link_app_bundle\tIncDemo\t%s\n"
             "link_sign\tIncDemo\t1\n",
             src_lib, src_app, res_src_file, out_dir, app_dir);
    CHECK(put(f, "inc/graph.tsv", gbuf));

#define RUN_INC_CLI(logf, ...) do { \
    const char *argv_[] = __VA_ARGS__; \
    int argc_ = (int)(sizeof(argv_) / sizeof(argv_[0])) - 1; \
    fflush(NULL); \
    int save_ = dup(STDOUT_FILENO); \
    int fd_ = open((logf), O_WRONLY | O_CREAT | O_TRUNC, 0600); \
    CHECK(save_ >= 0 && fd_ >= 0 && dup2(fd_, STDOUT_FILENO) >= 0); \
    int rc_ = rb_cli(argc_, argv_); \
    fflush(stdout); \
    dup2(save_, STDOUT_FILENO); close(save_); close(fd_); \
    CHECK(rc_ == 0); \
} while (0)

    /* Cold build: embeds RapidDeps.dylib, creates fast-hit & skeleton caches. */
    RUN_INC_CLI(log_p, {
        "rapidc-build", "--graph", gpath, "--output", out_dir, "--cache", cache_dir,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
        "--compiler", mock_cc, "--linker", mock_ld, "--link",
        "--app-bundle", app_dir, "--info-plist", info_p, "--dynamic-deps", NULL
    });
    CHECK(file_contains(log_p, "product_hit=0"));
    char rd_path[256], res_in_app[256];
    CHECK(join(rd_path, sizeof(rd_path), app_dir, "Frameworks/RapidDeps.dylib"));
    CHECK(join(res_in_app, sizeof(res_in_app), app_dir, "hello.txt"));
    struct stat st;
    CHECK(stat(rd_path, &st) == 0 && st.st_size > 0);
    CHECK(file_contains(res_in_app, "resource-payload-v1"));

    /* Unchanged rebuild: must hit whole-product APFS fast-hit. */
    RUN_INC_CLI(log_p, {
        "rapidc-build", "--graph", gpath, "--output", out_dir, "--cache", cache_dir,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
        "--compiler", mock_cc, "--linker", mock_ld, "--link",
        "--app-bundle", app_dir, "--info-plist", info_p, "--dynamic-deps", NULL
    });
    CHECK(file_contains(log_p, "GRAPH_FAST_HIT"));
    CHECK(file_contains(log_p, "product_hit=1"));

    /* Same-size 1-byte App edit: fast-hit misses, skeleton_hit=1 & dylib_hit=1. */
    CHECK(put(f, "inc/App/main.swift", "let x = 9\n"));
    RUN_INC_CLI(log_p, {
        "rapidc-build", "--graph", gpath, "--output", out_dir, "--cache", cache_dir,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
        "--compiler", mock_cc, "--linker", mock_ld, "--link",
        "--app-bundle", app_dir, "--info-plist", info_p, "--dynamic-deps", NULL
    });
    CHECK(file_contains(log_p, "product_hit=0"));
    CHECK(file_contains(log_p, "skeleton_hit=1"));
    CHECK(file_contains(log_p, "dylib_hit=1"));
    CHECK(file_contains(log_p, "sw_cached=1"));
    CHECK(file_contains(res_in_app, "resource-payload-v1"));

    /* Tamper inside published .app: fast-hit must miss and repair resource. */
    CHECK(put(f, "inc/out/IncDemo.app/hello.txt", "TAMPERED"));
    RUN_INC_CLI(log_p, {
        "rapidc-build", "--graph", gpath, "--output", out_dir, "--cache", cache_dir,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "17.0",
        "--compiler", mock_cc, "--linker", mock_ld, "--link",
        "--app-bundle", app_dir, "--info-plist", info_p, "--dynamic-deps", NULL
    });
    CHECK(file_contains(log_p, "product_hit=0"));
    CHECK(file_contains(res_in_app, "resource-payload-v1"));
#undef RUN_INC_CLI
}

static void test_macro_graph_and_cache(Fixture *f) {
    char pkg[256], out[256], cache[256], log[256], cc[256], ld[256];
    char manifest[256], host_sdk[256], pdir[256], pdylib[256];
    if (!CHECK(join(pkg, sizeof(pkg), f->root, "macropkg")) ||
        !CHECK(join(out, sizeof(out), f->root, "macroout")) ||
        !CHECK(join(cache, sizeof(cache), f->root, "macrocache")) ||
        !CHECK(join(log, sizeof(log), f->root, "macro_calls.log")) ||
        !CHECK(join(cc, sizeof(cc), f->root, "mock_macro_cc")) ||
        !CHECK(join(ld, sizeof(ld), f->root, "mock_macro_ld")) ||
        !CHECK(join(manifest, sizeof(manifest), pkg, "Package.swift")) ||
        !CHECK(join(host_sdk, sizeof(host_sdk), f->root, "host_sdk")) ||
        !CHECK(join(pdir, sizeof(pdir), f->root, "plugins")) ||
        !CHECK(join(pdylib, sizeof(pdylib), pdir, "libExtra.dylib"))) return;
    CHECK(shell("mkdir -p '%s/Sources/MyMacros' '%s/Sources/MyLib' '%s/Sources/App' '%s' '%s'",
                pkg, pkg, pkg, host_sdk, pdir));
    CHECK(put(f, "plugins/libExtra.dylib", "stub\n"));
    CHECK(put(f, "macropkg/Package.swift",
              "// swift-tools-version: 5.9\n"
              "import PackageDescription\n"
              "let package = Package(\n"
              "    name: \"MacroPkg\",\n"
              "    platforms: [.iOS(.v17), .macOS(.v14)],\n"
              "    products: [.executable(name: \"App\", targets: [\"App\"])],\n"
              "    targets: [\n"
              "        .macro(name: \"MyMacros\"),\n"
              "        .target(name: \"MyLib\", dependencies: [\"MyMacros\"]),\n"
              "        .executableTarget(name: \"App\", dependencies: [\"MyLib\"])\n"
              "    ]\n"
              ")\n"));
    CHECK(put(f, "macropkg/Sources/MyMacros/main.swift", "// macro v1\n"));
    CHECK(put(f, "macropkg/Sources/MyLib/Lib.swift", "public let libVal = 1\n"));
    CHECK(put(f, "macropkg/Sources/App/main.swift", "let appVal = 2\n"));

    char cc_body[2048], ld_body[2048];
    snprintf(cc_body, sizeof(cc_body),
             "#!/bin/sh\n"
             "printf 'CC %%s\\n' \"$*\" >> '%s'\n"
             "out=''\nmod=''\n"
             "while [ $# -gt 0 ]; do\n"
             "  case \"$1\" in\n"
             "    -o) out=\"$2\"; shift 2 ;;\n"
             "    --emit-module-image) mod=\"$2\"; shift 2 ;;\n"
             "    *) shift ;;\n"
             "  esac\n"
             "done\n"
             "[ -n \"$out\" ] && printf 'OBJ' > \"$out\"\n"
             "[ -n \"$mod\" ] && printf 'RMI' > \"$mod\"\n"
             "exit 0\n",
             log);
    char stub_exe[256];
    if (!CHECK(join(stub_exe, sizeof(stub_exe), f->root, "mock_macro_stub"))) return;
    CHECK(shell("printf 'int main(void){return 0;}\\n' | /usr/bin/clang -x c - -o '%s'", stub_exe));
    snprintf(ld_body, sizeof(ld_body),
             "#!/bin/sh\n"
             "printf 'LD %%s\\n' \"$*\" >> '%s'\n"
             "out=''\n"
             "while [ $# -gt 0 ]; do\n"
             "  case \"$1\" in\n"
             "    -o) out=\"$2\"; shift 2 ;;\n"
             "    *) shift ;;\n"
             "  esac\n"
             "done\n"
             "[ -n \"$out\" ] && cp '%s' \"$out\" && chmod 755 \"$out\"\n"
             "exit 0\n",
             log, stub_exe);
    CHECK(put(f, "mock_macro_cc", cc_body) && !chmod(cc, 0700));
    CHECK(put(f, "mock_macro_ld", ld_body) && !chmod(ld, 0700));

    const char *plugin_paths[] = {pdir, pdylib};
    RbOptions opts = {
        .manifest = manifest, .output_dir = out, .cache_dir = cache,
        .target = "App", .identifier = "org.example.macroapp",
        .configuration = "Debug", .compiler = cc, .linker = ld,
        .sdk = f->root, .sdk_version = "18.0",
        .host_sdk = host_sdk, .host_sdk_version = "15.0",
        .triple = "macos", .minimum_os = "15.0",
        .plugin_paths = plugin_paths, .plugin_path_count = 2,
        .native_only = true, .jobs = 1,
    };

    /* 1. Cold build: macro built for host macOS, downstream targets receive plugin flags. */
    unlink(log);
    RbResult res = {0};
    RbStatus st = rb_build(&opts, &res);
    if (st != RB_OK) fprintf(stderr, "macro cold failed: %s\n", res.message);
    CHECK(st == RB_OK);
    CHECK(res.targets == 2 && res.compiled == 2 && res.restored == 0);
    CHECK(res.macros_compiled == 1 && res.macros_restored == 0);
    CHECK(file_contains(log, "-module-name MyMacros -target macos"));
    CHECK(file_contains(log, "--platform macos"));
    CHECK(file_contains(log, "-load-plugin-executable"));
    CHECK(file_contains(log, "/macros/MyMacros#MyMacros"));
    CHECK(file_contains(log, "-plugin-path "));
    CHECK(file_contains(log, "-load-plugin-library "));
    CHECK(file_contains(log, "libExtra.dylib"));
    /* Ensure MyMacros object is NOT linked into the runtime App binary. */
    {
        char app_ld[4096] = {0};
        FILE *fp = fopen(log, "r");
        if (fp) {
            char line[4096];
            while (fgets(line, sizeof(line), fp)) {
                if (!strncmp(line, "LD ", 3) && (strstr(line, "/App ") || strstr(line, "/image "))) {
                    snprintf(app_ld, sizeof(app_ld), "%s", line);
                }
            }
            fclose(fp);
        }
        CHECK(app_ld[0] != '\0');
        CHECK(!strstr(app_ld, "MyMacros.o"));
    }

    /* 2. Warm build: macro and both runtime targets hit cache. */
    unlink(log);
    memset(&res, 0, sizeof(res));
    CHECK(rb_build(&opts, &res) == RB_OK);
    CHECK(res.targets == 2 && res.compiled == 0 && res.restored == 2);
    CHECK(res.macros_compiled == 0 && res.macros_restored == 1);

    /* 3. Edit client executable only: macro stays cached, MyLib stays cached, App recompiles. */
    CHECK(put(f, "macropkg/Sources/App/main.swift", "let appVal = 3\n"));
    memset(&res, 0, sizeof(res));
    CHECK(rb_build(&opts, &res) == RB_OK);
    CHECK(res.compiled == 1 && res.restored == 1);
    CHECK(res.macros_compiled == 0 && res.macros_restored == 1);

    /* 4. Edit macro source: macro rebuilds AND downstream MyLib + App rebuild. */
    CHECK(put(f, "macropkg/Sources/MyMacros/main.swift", "// macro v2\n"));
    memset(&res, 0, sizeof(res));
    CHECK(rb_build(&opts, &res) == RB_OK);
    CHECK(res.compiled == 2 && res.restored == 0);
    CHECK(res.macros_compiled == 1 && res.macros_restored == 0);
}

static void test_graph_pipelined_rmi(Fixture *f) {
    char pkg_dir[128], out[128], mod_a_src[128], mod_b_src[128];
    char mock_compiler[128], mock_linker[128], graph[128];
    char trace[256], rmi_dir[256], stale_rmi[256], stale_ready[256];
    if (!CHECK(join(pkg_dir, sizeof(pkg_dir), f->root, "gpipe")) || !CHECK(!mkdir(pkg_dir, 0700)) ||
        !CHECK(join(out, sizeof(out), pkg_dir, "out")) ||
        !CHECK(join(mod_a_src, sizeof(mod_a_src), pkg_dir, "ModA")) || !CHECK(!mkdir(mod_a_src, 0700)) ||
        !CHECK(join(mod_b_src, sizeof(mod_b_src), pkg_dir, "ModB")) || !CHECK(!mkdir(mod_b_src, 0700)) ||
        !CHECK(join(mock_compiler, sizeof(mock_compiler), pkg_dir, "mock-swiftc")) ||
        !CHECK(join(mock_linker, sizeof(mock_linker), pkg_dir, "mock-ld")) ||
        !CHECK(join(graph, sizeof(graph), pkg_dir, "pipe.rapidgraph")) ||
        !CHECK(join(trace, sizeof(trace), pkg_dir, "trace.log")) ||
        !CHECK(join(rmi_dir, sizeof(rmi_dir), out, "rmi")) ||
        !CHECK(join(stale_rmi, sizeof(stale_rmi), rmi_dir, "ModA.rmi")) ||
        !CHECK(join(stale_ready, sizeof(stale_ready), rmi_dir, "ModA.rmi.ready")))
        return;

    if (!CHECK(put(f, "gpipe/ModA/a.swift", "public func a() -> Int { 1 }\n")) ||
        !CHECK(put(f, "gpipe/ModB/b.swift", "import ModA\npublic func b() -> Int { a() }\n")))
        return;

    /* Pre-seed stale .rmi and .rmi.ready to verify launch unlinks them before spawn. */
    if (!CHECK(!mkdir(out, 0700)) || !CHECK(!mkdir(rmi_dir, 0700)) ||
        !CHECK(put(f, "gpipe/out/rmi/ModA.rmi", "stale")) ||
        !CHECK(put(f, "gpipe/out/rmi/ModA.rmi.ready", "stale")))
        return;

    /* Mock compiler: ModA sleeps 0.05s (stale marker must NOT let ModB start here),
     * writes fresh .rmi + .rmi.ready, sleeps 0.30s, then writes .o.
     * ModB verifies ModA.rmi is fresh ("rmi-a") and logs B_START; link waits for A_END. */
    char sw_script[2048];
    int sn = snprintf(sw_script, sizeof(sw_script),
        "#!/bin/sh\n"
        "batch=\"\"; rmi=\"\"; mod=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
        "    --module-name) mod=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "if [ \"$mod\" = \"ModA\" ]; then\n"
        "  echo A_START >> '%s'\n"
        "  sleep 0.05\n"
        "  echo rmi-a > \"$rmi.tmp\"\n"
        "  mv -f \"$rmi.tmp\" \"$rmi\"\n"
        "  echo ok > \"$rmi.ready.tmp\"\n"
        "  mv -f \"$rmi.ready.tmp\" \"$rmi.ready\"\n"
        "  sleep 0.30\n"
        "  awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj-a > \"$o\"; done\n"
        "  echo A_END >> '%s'\n"
        "else\n"
        "  echo \"B_START:$(cat '%s' 2>/dev/null)\" >> '%s'\n"
        "  echo rmi-b > \"$rmi\"\n"
        "  awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj-b > \"$o\"; done\n"
        "  echo B_END >> '%s'\n"
        "fi\n"
        "exit 0\n",
        trace, trace, stale_rmi, trace, trace);
    if (!CHECK(sn > 0 && (size_t)sn < sizeof(sw_script)) ||
        !CHECK(put(f, "gpipe/mock-swiftc", sw_script)) || !CHECK(!chmod(mock_compiler, 0700)))
        return;

    char ld_script[1024];
    sn = snprintf(ld_script, sizeof(ld_script),
        "#!/bin/sh\n"
        "out=\"\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    -o) out=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "echo LINK_START >> '%s'\n"
        "echo macho > \"$out\"\n"
        "exit 0\n",
        trace);
    if (!CHECK(sn > 0 && (size_t)sn < sizeof(ld_script)) ||
        !CHECK(put(f, "gpipe/mock-ld", ld_script)) || !CHECK(!chmod(mock_linker, 0700)))
        return;

    char tsv_buf[2048];
    int tn = snprintf(tsv_buf, sizeof(tsv_buf),
        "name\tPipeMock\n"
        "sw_target\tModA\town\t6\n"
        "sw_dir\tModA\t%s\n"
        "sw_target\tModB\town\t6\n"
        "sw_dir\tModB\t%s\n"
        "sw_dep\tModB\tModA\n"
        "link\tApp\tbin/App\torg.example.pipe\n"
        "link_platform\tApp\tios-simulator\n"
        "link_sign\tApp\t0\n"
        "link_sw_dep\tApp\tModB\n",
        mod_a_src, mod_b_src);
    if (!CHECK(tn > 0 && (size_t)tn < sizeof(tsv_buf)) ||
        !CHECK(put(f, "gpipe/pipe.rapidgraph", tsv_buf)))
        return;

    /* Use budget=1 to verify pipelined overlap runs even when ModA holds the entire budget. */
    const char *args[] = {
        "rapidc-build", "--graph", graph, "--output", out,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
        "--compiler", mock_compiler, "--linker", mock_linker, "--link",
        "--max-procs", "2", "--budget", "1", "--verbose", NULL
    };
    if (!CHECK(rb_cli((int)(sizeof(args) / sizeof(args[0]) - 1), args) == 0)) return;

    Blob log = {0};
    if (!CHECK(read_blob(trace, &log))) return;
    char *text = malloc(log.size + 1);
    if (!CHECK(text != NULL)) { free(log.bytes); return; }
    memcpy(text, log.bytes, log.size);
    text[log.size] = '\0';
    free(log.bytes);
    const char *mod_b_start = strstr(text, "B_START:rmi-a");
    const char *mod_a_end = strstr(text, "A_END");
    const char *link_start = strstr(text, "LINK_START");
    CHECK(mod_b_start != NULL && mod_a_end != NULL && link_start != NULL);
    /* ModB must see fresh rmi-a (stale marker was unlinked) and start BEFORE ModA exits. */
    CHECK(mod_b_start != NULL && mod_a_end != NULL && mod_b_start < mod_a_end);
    /* Final link must wait until ModA finishes writing its .o files. */
    CHECK(link_start != NULL && mod_a_end != NULL && link_start > mod_a_end);
    free(text);
}

static void test_graph_heavy_worker_floor(Fixture *f) {
    char package_dir[128], output_dir[128], mock_compiler[128], graph_path[128], trace_path[256];
    if (!CHECK(join(package_dir, sizeof(package_dir), f->root, "gheavy")) || !CHECK(!mkdir(package_dir, 0700)) ||
        !CHECK(join(output_dir, sizeof(output_dir), package_dir, "out")) ||
        !CHECK(join(mock_compiler, sizeof(mock_compiler), package_dir, "mock-swiftc")) ||
        !CHECK(join(graph_path, sizeof(graph_path), package_dir, "heavy.rapidgraph")) ||
        !CHECK(join(trace_path, sizeof(trace_path), package_dir, "jobs.log")))
        return;

    char compiler_script[1024];
    int script_len = snprintf(compiler_script, sizeof(compiler_script),
        "#!/bin/sh\n"
        "batch=\"\"; rmi=\"\"; mod=\"\"; jobs=\"1\"\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --batch) batch=\"$2\"; shift 2;;\n"
        "    --emit-module-image) rmi=\"$2\"; shift 2;;\n"
        "    --module-name) mod=\"$2\"; shift 2;;\n"
        "    -j) jobs=\"$2\"; shift 2;;\n"
        "    *) shift;;\n"
        "  esac\n"
        "done\n"
        "echo \"$mod:$jobs\" >> '%s'\n"
        "echo rmi > \"$rmi\"\n"
        "awk -F'\\t' '{print $2}' \"$batch\" | while read -r o; do echo obj > \"$o\"; done\n"
        "exit 0\n",
        trace_path);
    if (!CHECK(script_len > 0 && (size_t)script_len < sizeof(compiler_script)) ||
        !CHECK(put(f, "gheavy/mock-swiftc", compiler_script)) || !CHECK(!chmod(mock_compiler, 0700)))
        return;

    char graph_tsv[8192];
    size_t tsv_len = 0;
    tsv_len += (size_t)snprintf(graph_tsv + tsv_len, sizeof(graph_tsv) - tsv_len, "name\tHeavyMock\n");

    const struct { const char *name; int files; } modules[] = {
        {"ChainBase", 40}, {"ChainMid", 60}, {"ChainTop", 60}, {"HeavyA", 100},
        {"Leaf0", 1}, {"Leaf1", 1}, {"Leaf2", 1}, {"Leaf3", 1}, {"Leaf4", 1},
        {"Leaf5", 1}, {"Leaf6", 1}, {"Leaf7", 1}, {"Leaf8", 1}, {"Leaf9", 1},
    };
    for (size_t mod_idx = 0; mod_idx < sizeof(modules) / sizeof(modules[0]); ++mod_idx) {
        char dir[192];
        if (!CHECK(join(dir, sizeof(dir), package_dir, modules[mod_idx].name)) || !CHECK(!mkdir(dir, 0700)))
            return;
        for (int i = 0; i < modules[mod_idx].files; ++i) {
            char rel_path[192];
            snprintf(rel_path, sizeof(rel_path), "gheavy/%s/f%d.swift", modules[mod_idx].name, i);
            if (!CHECK(put(f, rel_path, "public func f() -> Int { 1 }\n"))) return;
        }
        tsv_len += (size_t)snprintf(graph_tsv + tsv_len, sizeof(graph_tsv) - tsv_len,
                                    "sw_target\t%s\town\t6\nsw_dir\t%s\t%s\n",
                                    modules[mod_idx].name, modules[mod_idx].name, dir);
    }
    tsv_len += (size_t)snprintf(graph_tsv + tsv_len, sizeof(graph_tsv) - tsv_len,
                                "sw_dep\tChainMid\tChainBase\nsw_dep\tChainTop\tChainMid\n");
    if (!CHECK(tsv_len < sizeof(graph_tsv)) || !CHECK(put(f, "gheavy/heavy.rapidgraph", graph_tsv))) return;

    const char *args[] = {
        "rapidc-build", "--graph", graph_path, "--output", output_dir,
        "--sdk", f->root, "--sdk-version", "18.0", "--minimum-os", "16.0",
        "--compiler", mock_compiler, "--max-procs", "16", "--budget", "16", NULL
    };
    if (!CHECK(rb_cli((int)(sizeof(args) / sizeof(args[0]) - 1), args) == 0)) return;

    Blob log = {0};
    if (!CHECK(read_blob(trace_path, &log))) return;
    char *text = malloc(log.size + 1);
    if (!CHECK(text != NULL)) { free(log.bytes); return; }
    memcpy(text, log.bytes, log.size);
    text[log.size] = '\0';
    free(log.bytes);

    int heavy_target_workers = 0, chain_base_workers = 0;
    const char *heavy_entry = strstr(text, "HeavyA:");
    const char *base_entry = strstr(text, "ChainBase:");
    if (heavy_entry) heavy_target_workers = atoi(heavy_entry + strlen("HeavyA:"));
    if (base_entry) chain_base_workers = atoi(base_entry + strlen("ChainBase:"));
    /* HeavyA (100 files, non-longest path) must keep >= 4 workers; ChainBase (40 files) >= 2. */
    CHECK(heavy_target_workers >= 4);
    CHECK(chain_base_workers >= 2);
    free(text);
}

static void test_car_compile(Fixture *f) {
    char cat[192], out_car[192], reason[256], err[256];
    if (!CHECK(join(cat, sizeof(cat), f->root, "Native.xcassets")) ||
        !CHECK(join(out_car, sizeof(out_car), f->root, "Native.car")))
        return;

    /* Root + empty AppIcon placeholder + namespaced folder + colorsets + SVG + dataset */
    CHECK(shell("mkdir -p '%s/AppIcon.appiconset' '%s/Brand/Accent.colorset' "
                "'%s/Icon.imageset' '%s/Payload.dataset' '%s/Bulk'",
                cat, cat, cat, cat, cat));
    CHECK(put(f, "Native.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "Native.xcassets/AppIcon.appiconset/Contents.json",
              "{\"images\":[{\"idiom\":\"universal\",\"platform\":\"ios\",\"size\":\"1024x1024\"}],"
              "\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "Native.xcassets/Brand/Contents.json",
              "{\"info\":{\"author\":\"xcode\",\"version\":1},\"properties\":{\"provides-namespace\":true}}\n"));
    CHECK(put(f, "Native.xcassets/Brand/Accent.colorset/Contents.json",
              "{\"colors\":["
              "{\"idiom\":\"universal\",\"color\":{\"color-space\":\"display-p3\","
              "\"components\":{\"red\":\"0.965\",\"green\":\"0.445\",\"blue\":\"0.239\",\"alpha\":\"1.000\"}}},"
              "{\"idiom\":\"universal\",\"appearances\":[{\"appearance\":\"luminosity\",\"value\":\"dark\"}],"
              "\"color\":{\"color-space\":\"srgb\","
              "\"components\":{\"red\":\"0x10\",\"green\":\"0x20\",\"blue\":\"0x30\",\"alpha\":\"1.0\"}}},"
              "{\"idiom\":\"universal\",\"appearances\":[{\"appearance\":\"contrast\",\"value\":\"high\"}],"
              "\"color\":{\"color-space\":\"gray-gamma-22\","
              "\"components\":{\"white\":\"0.8\",\"alpha\":\"1.0\"}}}"
              "],\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "Native.xcassets/Icon.imageset/Contents.json",
              "{\"images\":[{\"filename\":\"icon.svg\",\"idiom\":\"universal\"}],"
              "\"info\":{\"author\":\"xcode\",\"version\":1},"
              "\"properties\":{\"preserves-vector-representation\":true,\"template-rendering-intent\":\"template\"}}\n"));
    CHECK(put(f, "Native.xcassets/Icon.imageset/icon.svg",
              "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" width=\"24\" height=\"24\">"
              "<circle cx=\"12\" cy=\"12\" r=\"10\" fill=\"#000\"/></svg>\n"));
    CHECK(put(f, "Native.xcassets/Payload.dataset/Contents.json",
              "{\"data\":[{\"filename\":\"data.bin\",\"idiom\":\"universal\"}],"
              "\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    CHECK(put(f, "Native.xcassets/Payload.dataset/data.bin", "CAR-DATA-CHECK"));

    /* Create >260 colorsets to exercise multi-level BOM B-tree internal nodes. */
    for (int i = 0; i < 270; ++i) {
        char drel[160], rel[160];
        snprintf(drel, sizeof(drel), "%s/Bulk/C%03d.colorset", cat, i);
        mkdir(drel, 0700);
        snprintf(rel, sizeof(rel), "Native.xcassets/Bulk/C%03d.colorset/Contents.json", i);
        CHECK(put(f, rel,
                  "{\"colors\":[{\"idiom\":\"universal\",\"color\":{\"color-space\":\"srgb\","
                  "\"components\":{\"red\":\"0.25\",\"green\":\"0.5\",\"blue\":\"0.75\",\"alpha\":\"1.0\"}}}],"
                  "\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
    }

    const char *dirs[] = {cat};
    CHECK(car_can_compile(dirs, 1, reason, sizeof(reason)));
    CarCompileOptions opts = {.platform = "iphonesimulator", .minimum_os = "17.0", .compress_bitmaps = true};
    CarCompileStats st = {0};
    CHECK(car_compile_catalogs(dirs, 1, out_car, &opts, &st, err, sizeof(err)));
    CHECK(st.catalogs == 1);
    CHECK(st.colorsets == 271);
    CHECK(st.imagesets == 1);
    CHECK(st.vectors == 1);
    CHECK(st.datasets == 1);
    CHECK(st.skipped_empty == 1);
    CHECK(st.renditions == 278); /* 270 bulk + 3 Brand/Accent + 1 SVG + 3 SVG rasters + 1 data */
    CHECK(st.fallback_count == 0);
    CHECK(shell("test -s '%s'", out_car));
#ifdef __APPLE__
    CHECK(shell("xcrun assetutil --info '%s' >/dev/null 2>&1", out_car));
#endif

    /* Native .icon Liquid Glass bundle must compile cleanly. */
    char icon_cat[192], icon_car[192];
    if (CHECK(join(icon_cat, sizeof(icon_cat), f->root, "App.icon")) &&
        CHECK(join(icon_car, sizeof(icon_car), f->root, "Icon.car"))) {
        CHECK(shell("mkdir -p '%s/Assets'", icon_cat));
        CHECK(put(f, "App.icon/icon.json",
                  "{\"fill\":{\"solid\":\"srgb:0.95,0.95,0.94,1.0\"},"
                  "\"groups\":[{\"name\":\"Layer\",\"layers\":[{\"image-name\":\"mark.svg\","
                  "\"opacity\":1,\"fill-specializations\":["
                  "{\"value\":{\"solid\":\"srgb:0.1,0.1,0.1,1.0\"}},"
                  "{\"appearance\":\"dark\",\"value\":{\"solid\":\"srgb:1.0,1.0,1.0,1.0\"}},"
                  "{\"appearance\":\"tinted\",\"value\":{\"solid\":\"srgb:1.0,1.0,1.0,1.0\"}}]}]}]}\n"));
        CHECK(put(f, "App.icon/Assets/mark.svg",
                  "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" width=\"24\" height=\"24\">"
                  "<circle cx=\"12\" cy=\"12\" r=\"9\" fill=\"#000\"/></svg>\n"));
        const char *icon_dirs[] = {icon_cat};
        reason[0] = '\0';
        CHECK(car_can_compile(icon_dirs, 1, reason, sizeof(reason)));
        CarCompileStats ist = {0};
        CHECK(car_compile_catalogs(icon_dirs, 1, icon_car, &opts, &ist, err, sizeof(err)));
        CHECK(ist.fallback_count == 0);
        CHECK(shell("test -s '%s'", icon_car));
#ifdef __APPLE__
        CHECK(shell("xcrun assetutil --info '%s' >/dev/null 2>&1", icon_car));
#endif
    }

    /* Native custom .symbolset bundle must compile cleanly. */
    char sym_cat[192], sym_car[192];
    if (CHECK(join(sym_cat, sizeof(sym_cat), f->root, "Symbol.xcassets")) &&
        CHECK(join(sym_car, sizeof(sym_car), f->root, "Symbol.car"))) {
        CHECK(shell("mkdir -p '%s/Custom.symbolset'", sym_cat));
        CHECK(put(f, "Symbol.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Symbol.xcassets/Custom.symbolset/Contents.json",
                  "{\"symbols\":[{\"filename\":\"sym.svg\",\"idiom\":\"universal\"}],"
                  "\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Symbol.xcassets/Custom.symbolset/sym.svg",
                  "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"100\">"
                  "<circle cx=\"50\" cy=\"50\" r=\"30\"/></svg>\n"));
        const char *sym_dirs[] = {sym_cat};
        reason[0] = '\0';
        CHECK(car_can_compile(sym_dirs, 1, reason, sizeof(reason)));
        CarCompileStats sst = {0};
        CHECK(car_compile_catalogs(sym_dirs, 1, sym_car, &opts, &sst, err, sizeof(err)));
        CHECK(sst.vectors == 1);
        CHECK(sst.fallback_count == 0);
#ifdef __APPLE__
        CHECK(shell("xcrun assetutil --info '%s' >/dev/null 2>&1", sym_car));
#endif
    }

    /* Native traits (locale, RTL, size class, hw class, system color ref). */
    char tr_cat[192], tr_car[192];
    if (CHECK(join(tr_cat, sizeof(tr_cat), f->root, "Traits.xcassets")) &&
        CHECK(join(tr_car, sizeof(tr_car), f->root, "Traits.car"))) {
        CHECK(shell("mkdir -p '%s/Sys.colorset' '%s/EmptySlot.colorset' '%s/Qual.imageset'",
                    tr_cat, tr_cat, tr_cat));
        CHECK(put(f, "Traits.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Traits.xcassets/Sys.colorset/Contents.json",
                  "{\"colors\":[{\"idiom\":\"universal\",\"color\":{\"reference\":\"systemBlueColor\"}}],"
                  "\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Traits.xcassets/EmptySlot.colorset/Contents.json",
                  "{\"colors\":[{\"idiom\":\"universal\"},"
                  "{\"idiom\":\"universal\",\"appearances\":[{\"appearance\":\"luminosity\",\"value\":\"dark\"}],"
                  "\"color\":{\"color-space\":\"srgb\",\"components\":{\"red\":\"0.1\",\"green\":\"0.2\",\"blue\":\"0.3\",\"alpha\":\"1.0\"}}}],"
                  "\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Traits.xcassets/Qual.imageset/Contents.json",
                  "{\"images\":["
                  "{\"filename\":\"q.svg\",\"idiom\":\"universal\",\"locale\":\"fr\","
                  "\"language-direction\":\"right-to-left\",\"width-class\":\"compact\","
                  "\"height-class\":\"regular\",\"memory\":\"4GB\",\"graphics-feature-set\":\"metal5v1\","
                  "\"alignment-insets\":{\"top\":1,\"left\":2,\"bottom\":1,\"right\":2}}"
                  "],\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Traits.xcassets/Qual.imageset/q.svg",
                  "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"12\" height=\"12\">"
                  "<rect width=\"12\" height=\"12\" fill=\"#224466\"/></svg>\n"));
        const char *tr_dirs[] = {tr_cat};
        CHECK(car_can_compile(tr_dirs, 1, reason, sizeof(reason)));
        CarCompileStats tst = {0};
        CHECK(car_compile_catalogs(tr_dirs, 1, tr_car, &opts, &tst, err, sizeof(err)));
        CHECK(tst.colorsets == 2);
        CHECK(tst.imagesets == 1);
        CHECK(tst.fallback_count == 0);
#ifdef __APPLE__
        CHECK(shell("xcrun assetutil --info '%s' >/dev/null 2>&1", tr_car));
#endif
    }

    /* Unsupported bundle type fails loudly with explicit diagnostic (no silent actool). */
    char fb_cat[192];
    if (CHECK(join(fb_cat, sizeof(fb_cat), f->root, "Unsupported.xcassets"))) {
        CHECK(shell("mkdir -p '%s/Pack.stickersiconset'", fb_cat));
        CHECK(put(f, "Unsupported.xcassets/Contents.json", "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        CHECK(put(f, "Unsupported.xcassets/Pack.stickersiconset/Contents.json",
                  "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n"));
        const char *fb_dirs[] = {fb_cat};
        reason[0] = '\0';
        CHECK(!car_can_compile(fb_dirs, 1, reason, sizeof(reason)));
        CHECK(strstr(reason, "stickersiconset") != NULL);
        CarCompileStats fb_st = {0};
        CHECK(!car_compile_catalogs(fb_dirs, 1, out_car, &opts, &fb_st, err, sizeof(err)));
        CHECK(fb_st.fallback_count >= 1);
    }
}

int main(int argc, char **argv) {
    bool e2e = (argc == 7 || argc == 8) && !strcmp(argv[1], "--e2e") &&
               (argc == 7 || !strcmp(argv[7], "--swiftc"));
    if (!e2e && argc != 1) {
        fprintf(stderr, "usage: %s [--e2e compiler linker sdk triple sdkversion [--swiftc]]\n", argv[0]);
        return 2;
    }
    Fixture f = {.root = "driver-fixture.XXXXXX"};
    if (!CHECK(mkdtemp(f.root))) return 1;
    if (CHECK(configure(&f))) {
        if (e2e) {
            f.options.compiler = argv[2];
            f.options.linker = argv[3];
            f.options.sdk = argv[4];
            f.options.triple = argv[5];
            f.options.sdk_version = argv[6];
            f.options.swiftc = argc == 8;
            if (!f.options.swiftc) test_refusal(&f, true);
            test_end_to_end(&f);
            test_assets(&f);
        } else {
            test_errors(&f);
            test_refusal(&f, false);
            test_asset_errors(&f);
            test_traits(&f);
            test_graph_link(&f);
            test_graph_resources_and_release(&f);
            test_res_xcassets_grouping_and_copy_dest(&f);
            test_graph_release_entitlements_and_multitarget(&f);
            test_device_ios_defaults_and_nested_order(&f);
            test_validate_app(&f);
            test_cms_signing(&f);
            test_incremental_fast_hit_skeleton_and_dylib(&f);
            test_macro_graph_and_cache(&f);
            test_graph_pipelined_rmi(&f);
            test_graph_heavy_worker_floor(&f);
            test_car_compile(&f);
        }
    }
    CHECK(cleanup(f.root));
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
