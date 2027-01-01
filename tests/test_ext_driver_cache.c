/* Standalone C11 integration test. Pass the driver path and optionally one test group. */
#define _DARWIN_C_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static char driver[PATH_MAX];
static char target[256] = "macos";

static void fail(int line, const char *what) {
    fprintf(stderr, "driver cache test failed at line %d: %s\n", line, what);
    FILE *f = fopen("stderr.txt", "r");
    if (f) {
        char s[512];
        while (fgets(s, sizeof(s), f)) fputs(s, stderr);
        fclose(f);
    }
    exit(1);
}
#define CHECK(c) do { if (!(c)) fail(__LINE__, #c); } while (0)

static void run(int line, int expected, char *const argv[]) {
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    int flags = O_WRONLY | O_CREAT | O_TRUNC;
    CHECK(!posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "stdout.txt", flags, 0600));
    CHECK(!posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "stderr.txt", flags, 0600));
    pid_t child, got;
    CHECK(!posix_spawnp(&child, argv[0], &actions, NULL, argv, environ));
    CHECK(!posix_spawn_file_actions_destroy(&actions));
    int status = 0;
    do got = waitpid(child, &status, 0); while (got < 0 && errno == EINTR);
    if (got != child || !WIFEXITED(status) || WEXITSTATUS(status) != expected) {
        for (size_t i = 0; argv[i]; i++) fprintf(stderr, "%s ", argv[i]);
        fprintf(stderr, "(status %d, expected exit %d)\n", status, expected);
        fail(line, "unexpected command result");
    }
}
#define RUN(exit_code, ...) run(__LINE__, exit_code, (char *const[]){"timeout", "5", __VA_ARGS__, NULL})
#define DRIVER driver, "-target", target, "-swift-version", "6", "-parse-as-library"
#define BUILD(h, m, w, ...) do { \
    RUN(0, DRIVER, "--build-cache-stats", __VA_ARGS__); \
    check_stats(__LINE__, h, m, w); \
} while (0)
#define CACHE(dir) "--build-cache-dir", dir
#define READ_ONLY "--no-build-cache-write"

static void check_stats(int line, int hits, int misses, int writes) {
    char want[128], s[512];
    snprintf(want, sizeof(want), "build-cache: hits=%d misses=%d writes=%d\n", hits, misses, writes);
    FILE *f = fopen("stderr.txt", "r");
    CHECK(f);
    unsigned found = 0;
    while (fgets(s, sizeof(s), f)) {
        if (strncmp(s, "build-cache:", 12)) continue;
        if (strcmp(s, want)) {
            fprintf(stderr, "expected %s", want);
            fail(line, "unexpected cache counters");
        }
        ++found;
    }
    CHECK(!ferror(f) && !fclose(f));
    if (found != 1) fail(line, "expected one cache summary");
}

typedef struct {
    char *data;
    size_t len;
} Bytes;

static Bytes read_bytes(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) fail(__LINE__, path);
    CHECK(!fseek(f, 0, SEEK_END));
    long size = ftell(f);
    CHECK(size >= 0 && !fseek(f, 0, SEEK_SET));
    Bytes b = {malloc((size_t)size + 1), (size_t)size};
    CHECK(b.data && fread(b.data, 1, b.len, f) == b.len && !fclose(f));
    b.data[b.len] = 0;
    return b;
}

static bool same(const char *path, Bytes before) {
    Bytes now = read_bytes(path);
    bool equal = now.len == before.len && !memcmp(now.data, before.data, now.len);
    free(now.data);
    return equal;
}

static void write_bytes(const char *path, const char *s, size_t n) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(s, 1, n, f) == n && !fclose(f));
}

static void put(const char *path, const char *s) {
    write_bytes(path, s, strlen(s));
}

static void check_object(const char *path) {
    FILE *f = fopen(path, "rb");
    struct mach_header_64 h;
    CHECK(f && fread(&h, sizeof(h), 1, f) == 1 && !fclose(f));
    CHECK(h.magic == MH_MAGIC_64 && h.filetype == MH_OBJECT && h.cputype == CPU_TYPE_ARM64);
    CHECK(h.ncmds && h.sizeofcmds);
}

/* A same-size edit with the old modification time catches timestamp-only hits. */
static void corrupt_byte(const char *path) {
    struct stat st;
    CHECK(!stat(path, &st) && st.st_size > 0);
    FILE *f = fopen(path, "r+b");
    CHECK(f && !fseek(f, -1, SEEK_END));
    int c = fgetc(f);
    CHECK(c != EOF && !fseek(f, -1, SEEK_END) && fputc(c ^ 1, f) != EOF && !fclose(f));
    struct timespec times[] = {st.st_atimespec, st.st_mtimespec};
    CHECK(!utimensat(AT_FDCWD, path, times, 0));
}

typedef struct Entry {
    struct Entry *next;
    char *path;
    struct stat st;
    Bytes bytes;
} Entry;

static void snapshot(Entry **head, const char *path) {
    Entry *e = calloc(1, sizeof(*e));
    CHECK(e && (e->path = strdup(path)) && !lstat(path, &e->st));
    e->next = *head;
    *head = e;
    if (S_ISREG(e->st.st_mode)) {
        e->bytes = read_bytes(path);
        return;
    }
    CHECK(S_ISDIR(e->st.st_mode));
    DIR *dir = opendir(path);
    CHECK(dir);
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char child[PATH_MAX];
        int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        CHECK(n > 0 && (size_t)n < sizeof(child));
        snapshot(head, child);
    }
    CHECK(!closedir(dir));
}

static void check_untouched(Entry *head) {
    while (head) {
        Entry *e = head;
        head = e->next;
        struct stat st;
        CHECK(!lstat(e->path, &st) && st.st_ino == e->st.st_ino);
        CHECK(st.st_mtimespec.tv_sec == e->st.st_mtimespec.tv_sec &&
              st.st_mtimespec.tv_nsec == e->st.st_mtimespec.tv_nsec);
        CHECK(st.st_ctimespec.tv_sec == e->st.st_ctimespec.tv_sec &&
              st.st_ctimespec.tv_nsec == e->st.st_ctimespec.tv_nsec);
        if (e->bytes.data) CHECK(same(e->path, e->bytes));
        free(e->bytes.data);
        free(e->path);
        free(e);
    }
}

static void damage_cache(const char *path, bool truncate_record, const Bytes *containing) {
    Entry *head = NULL;
    snapshot(&head, path);
    size_t count = 0;
    while (head) {
        Entry *e = head;
        head = e->next;
        const char *ext = strrchr(e->path, '.');
        if (e->bytes.data && ext && !strcmp(ext, ".bc") &&
            (!containing || memmem(e->bytes.data, e->bytes.len, containing->data, containing->len))) {
            if (truncate_record) put(e->path, "BCACHE01");
            else corrupt_byte(e->path);
            ++count;
        }
        free(e->bytes.data);
        free(e->path);
        free(e);
    }
    CHECK(containing ? count == 1 : count >= 2);
}

#define MODULE(name) "-module-name", name, "-emit-object", "-emit-module"
#define ONE MODULE("Single"), "Single.swift"
static const char *const outputs[] = {"Single.o", "Single.rapidmod"};
enum { OUTPUTS = sizeof(outputs) / sizeof(outputs[0]) };

static void remove_outputs(void) {
    for (size_t i = 0; i < OUTPUTS; ++i) CHECK(!unlink(outputs[i]));
}

static void check_outputs(const Bytes expected[OUTPUTS]) {
    for (size_t i = 0; i < OUTPUTS; ++i) CHECK(same(outputs[i], expected[i]));
    check_object(outputs[0]);
}

static void restore(void) {
    put("Single.swift", "public func single(_ x: Int) -> Int { x + 7 }\n");
    RUN(0, DRIVER, ONE);
    Bytes expected[OUTPUTS];
    for (size_t i = 0; i < OUTPUTS; ++i) expected[i] = read_bytes(outputs[i]);
    CHECK(expected[1].len > 5 && !memcmp(expected[1].data, "RMOD2", 5));
    Bytes reported = read_bytes("stdout.txt");
    CHECK(!strcmp(reported.data, "OK\tSingle.swift\n"));
    remove_outputs();

    BUILD(0, 2, 2, CACHE("restore"), ONE);
    CHECK(same("stdout.txt", reported));
    check_outputs(expected);
    BUILD(2, 0, 0, CACHE("restore"), ONE);
    CHECK(same("stdout.txt", reported));
    free(reported.data);
    remove_outputs();
    BUILD(2, 0, 0, CACHE("restore"), ONE);
    check_outputs(expected);
    for (size_t i = 0; i < OUTPUTS; ++i) corrupt_byte(outputs[i]);
    BUILD(2, 0, 0, CACHE("restore"), ONE);
    check_outputs(expected);
    put(outputs[0], "");
    put(outputs[1], "RMOD2");
    BUILD(2, 0, 0, CACHE("restore"), ONE);
    check_outputs(expected);

    Entry *before = NULL;
    snapshot(&before, "restore");
    remove_outputs();
    BUILD(2, 0, 0, CACHE("restore"), READ_ONLY, ONE);
    check_outputs(expected);
    BUILD(0, 2, 0, CACHE("restore"), READ_ONLY, "-DOTHER", ONE);
    check_untouched(before);
    BUILD(0, 2, 0, CACHE("absent"), READ_ONLY, ONE);
    CHECK(access("absent", F_OK) && errno == ENOENT);
    check_outputs(expected);

    /* A bad object must not invalidate an intact metadata record, or vice versa. */
    for (size_t i = 0; i < 2; ++i) {
        damage_cache("restore", i != 0, &expected[i]);
        remove_outputs();
        BUILD(1, 1, 1, CACHE("restore"), ONE);
        check_outputs(expected);
    }
    for (int pass = 0; pass < 2; ++pass) {
        damage_cache("restore", pass != 0, NULL);
        remove_outputs();
        before = NULL;
        snapshot(&before, "restore");
        BUILD(0, 2, 0, CACHE("restore"), READ_ONLY, ONE);
        check_untouched(before);
        check_outputs(expected);
        remove_outputs();
        BUILD(0, 2, 2, CACHE("restore"), ONE);
        check_outputs(expected);
        remove_outputs();
        BUILD(2, 0, 0, CACHE("restore"), ONE);
        check_outputs(expected);
    }
    struct stat st;
    CHECK(!stat("Single.swift", &st));
    put("Single.swift", "public func single(_ x: Int) -> Int { x + 9 }\n");
    struct timespec times[] = {st.st_atimespec, st.st_mtimespec};
    CHECK(!utimensat(AT_FDCWD, "Single.swift", times, 0));
    BUILD(0, 2, 2, CACHE("restore"), ONE);
    CHECK(!same("Single.o", expected[0]));
    put("Single.swift", "public func single(_ x: Int) -> Int { x + 7 }\n");
    BUILD(2, 0, 0, CACHE("restore"), ONE);
    check_outputs(expected);
    put("Single.swift", "public func single(\n");
    RUN(1, DRIVER, CACHE("restore"), ONE);
    check_outputs(expected);
    for (size_t i = 0; i < OUTPUTS; ++i) free(expected[i].data);
}

#define META CACHE("meta"), "-module-name", "Schema", "Schema.swift"
/* Our own format is refused for a library that may evolve, so the interface is written by itself. */
#define TEXT "-emit-module-interface", "-enable-library-evolution"
static void metadata(void) {
    put("Schema.swift", "public func version(_ n: Int) -> Int { n + 1 }\n");
    BUILD(0, 1, 1, META, "-emit-module");
    CHECK(access("Schema.o", F_OK));
    Bytes binary = read_bytes("Schema.rapidmod");
    CHECK(binary.len > 5 && !memcmp(binary.data, "RMOD2", 5));
    CHECK(!unlink("Schema.rapidmod"));
    BUILD(1, 0, 0, META, "-emit-module", READ_ONLY);
    CHECK(same("Schema.rapidmod", binary));
    BUILD(0, 1, 1, META, "--emit-rapidmod", "Schema.rapidmod");
    Bytes legacy = read_bytes("Schema.rapidmod");
    CHECK(legacy.len > 5 && !memcmp(legacy.data, "RMOD1", 5));
    free(legacy.data);
    BUILD(1, 0, 0, META, "-emit-module");
    CHECK(same("Schema.rapidmod", binary));
    BUILD(0, 1, 1, META, TEXT);
    Bytes surface = read_bytes("Schema.swiftinterface");
    CHECK(strstr(surface.data, "func version("));
    CHECK(!unlink("Schema.swiftinterface"));
    BUILD(1, 0, 0, META, TEXT, READ_ONLY);
    CHECK(same("Schema.swiftinterface", surface) && same("Schema.rapidmod", binary));
    free(binary.data);
    free(surface.data);
}

#define SOURCES "Provider.swift", "Caller.swift", "Other.swift", "Side.swift"
#define MULTI CACHE("multi"), "-j4", "-module-name", "Multi", "-emit-object", SOURCES
#define HELPER(n) "private func helper(_ x: Int) -> Int { x + " n " }\n"
#define TRANSFORM "public func transform(_ x: Int) -> Int { helper(x) * 2 }\n"
#define NEW_TRANSFORM "public func transform(_ x: Int) -> Bool { helper(x) > 2 }\n"

static void edits(void) {
    put("Provider.swift", HELPER("3") TRANSFORM);
    put("Caller.swift", "public func adjusted(_ x: Int) -> Int { _ = transform(x); return x + 1 }\n");
    put("Other.swift", "public func other(_ x: Int) -> Int { x - 3 }\n");
    put("Side.swift", "public func side(_ x: Int) -> Int { other(x) + 9 }\n");
    BUILD(0, 4, 4, MULTI);
    Bytes objects[4];
    const char *const names[] = {"Provider.o", "Caller.o", "Other.o", "Side.o"};
    for (size_t i = 0; i < 4; ++i) {
        check_object(names[i]);
        objects[i] = read_bytes(names[i]);
    }
    BUILD(4, 0, 0, MULTI);
    put("Provider.swift", "// A comment before the declaration\n" HELPER("3")
        "public   func transform(_ x: Int) -> Int { helper(x)   * 2 }  // trailing\n");
    BUILD(4, 0, 0, MULTI);
    for (size_t i = 0; i < 4; ++i) CHECK(same(names[i], objects[i]));

    put("Provider.swift", HELPER("4") TRANSFORM);
    CHECK(!unlink(names[1]) && !unlink(names[3]));
    BUILD(3, 1, 1, MULTI);
    CHECK(!same(names[0], objects[0]));
    for (size_t i = 1; i < 4; ++i) CHECK(same(names[i], objects[i]));
    BUILD(4, 0, 0, MULTI);

    /* The caller source is unchanged. Changing the result type changes the referenced symbol. */
    put("Provider.swift", HELPER("4") NEW_TRANSFORM);
    for (size_t i = 0; i < 4; ++i) CHECK(!unlink(names[i]));
    BUILD(2, 2, 2, MULTI);
    for (size_t i = 0; i < 4; ++i) {
        check_object(names[i]);
        CHECK(same(names[i], objects[i]) == (i >= 2));
        free(objects[i].data);
        objects[i] = read_bytes(names[i]);
    }
    RUN(0, DRIVER, "-j4", "-module-name", "Multi", "-emit-object", SOURCES);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(same(names[i], objects[i]));
        free(objects[i].data);
    }
    BUILD(4, 0, 0, MULTI);
}

#define LAYOUT "-module-name", "Layout", "-emit-object", "Fields.swift", "Reader.swift"
#define PACKET "struct Packet { private var head: Width; var tail: Int }\n"

/* The reader uses an offset that depends on a type it never names. Its
 * object must match a clean build, including on the next snapshot hit. */
static void layout(void) {
    put("Reader.swift", "func readTail(_ value: Packet) -> Int { value.tail }\n");
    put("Fields.swift", "private struct Width { var first: Int }\n" PACKET);
    BUILD(0, 2, 2, CACHE("layout"), LAYOUT);
    Bytes before = read_bytes("Reader.o");
    CHECK(!unlink("Reader.o"));
    put("Fields.swift", "private struct Width { var first: Int; var second: Int }\n" PACKET);
    BUILD(0, 2, 2, CACHE("layout"), LAYOUT);
    CHECK(!same("Reader.o", before));
    free(before.data);
    Bytes rebuilt = read_bytes("Reader.o");
    RUN(0, DRIVER, LAYOUT);
    CHECK(same("Reader.o", rebuilt));
    CHECK(!unlink("Reader.o"));
    BUILD(2, 0, 0, CACHE("layout"), READ_ONLY, LAYOUT);
    CHECK(same("Reader.o", rebuilt));
    free(rebuilt.data);
}

#define FLAGS CACHE("flags"), "-module-name", "Feature", "-emit-object", "Flag.swift"
static void flags(void) {
    put("Flag.swift", "#if ENABLED\npublic func value() -> Int { 9 }\n"
        "#else\npublic func value() -> Int { 3 }\n#endif\n");
    BUILD(0, 1, 1, FLAGS, "-Onone");
    Bytes base = read_bytes("Flag.o");
    BUILD(0, 1, 1, FLAGS, "-DENABLED");
    CHECK(!same("Flag.o", base));
    BUILD(1, 0, 0, FLAGS, "-DENABLED");
    BUILD(0, 1, 1, FLAGS, "-O");
    BUILD(0, 1, 1, FLAGS, "-Osize");
    BUILD(0, 1, 1, FLAGS, "-g");
    CHECK(!same("Flag.o", base));
    put("Flag.swift", "\n#if ENABLED\npublic func value() -> Int { 9 }\n"
        "#else\npublic func value() -> Int { 3 }\n#endif\n");
    BUILD(0, 1, 1, FLAGS, "-g");
    BUILD(0, 1, 1, FLAGS, "-Xfrontend", "-lSampleSupport", "-Xfrontend", "-framework", "-Xfrontend", "SampleUI");
    CHECK(!same("Flag.o", base));
    BUILD(0, 1, 1, FLAGS, "-enable-testing");
    BUILD(1, 0, 0, FLAGS, "-Onone");
    CHECK(same("Flag.o", base));
    free(base.data);

    put("inputs.tsv", "Flag.swift\tbatch.o\n");
    BUILD(0, 1, 1, CACHE("batch"), "--batch", "inputs.tsv");
    CHECK(!unlink("batch.o"));
    BUILD(1, 0, 0, CACHE("batch"), "--batch", "inputs.tsv");
    check_object("batch.o");
    put("inputs.tsv", "Flag.swift\tFlag.swift\n");
    RUN(1, DRIVER, CACHE("batch"), "--batch", "inputs.tsv");
    CHECK(!access("Flag.swift", R_OK));
}

#define BUILD_DEP RUN(0, DRIVER, "-module-name", "Values", "-emit-module-path", \
                       "Imports/Values.rapidmod", "Values.swift")
#define USE_DEP CACHE("imports"), "-module-name", "UseValues", "-emit-object", "UseValues.swift"
#define EXPLICIT "--import-rapidmod", "Imports/Values.rapidmod"
#define SEARCH "-I", "Earlier", "-I", "Imports"
#define INDIRECT CACHE("imports"), "-module-name", "Indirect", "-emit-object", "Indirect.swift", SEARCH
#define VALUE_SOURCE "public func loadValue(_ n: Int) -> Int { n * 3 }\n"

static void imports(void) {
    CHECK(!mkdir("Imports", 0700) && !mkdir("Earlier", 0700));
    put("Values.swift", VALUE_SOURCE);
    put("UseValues.swift", "import Values\npublic func loaded(_ n: Int) -> Int { loadValue(n) + 1 }\n");
    BUILD_DEP;
    BUILD(0, 1, 1, USE_DEP, EXPLICIT);
    BUILD(1, 0, 0, USE_DEP, EXPLICIT);
    BUILD(0, 1, 1, USE_DEP, SEARCH);
    BUILD(1, 0, 0, USE_DEP, SEARCH);

    RUN(0, DRIVER, "-I", "Imports", "-module-name", "UseValues",
        "-emit-module-path", "Imports/UseValues.rapidmod", "UseValues.swift");
    put("Indirect.swift", "import UseValues\npublic func indirect(_ x: Int) -> Int { loaded(x) + 1 }\n");
    BUILD(0, 1, 1, INDIRECT);
    BUILD(1, 0, 0, INDIRECT);
    put("Values.swift", VALUE_SOURCE "public func secondValue() -> Int { 2 }\n");
    BUILD_DEP;
    BUILD(0, 1, 1, USE_DEP, EXPLICIT);
    BUILD(0, 1, 1, USE_DEP, SEARCH);
    BUILD(0, 1, 1, INDIRECT);
    check_object("Indirect.o");
    check_object("UseValues.o");
    CHECK(!unlink("UseValues.o"));
    put("Earlier/Values.rapidmod", "RMOD2");
    RUN(1, DRIVER, USE_DEP, SEARCH);
    RUN(1, DRIVER, INDIRECT);
    CHECK(access("UseValues.o", F_OK));
    CHECK(!unlink("Earlier/Values.rapidmod"));
    BUILD(1, 0, 0, USE_DEP, SEARCH);
    CHECK(!unlink("UseValues.o"));
    put("Imports/Values.rapidmod", "RMOD2");
    RUN(1, DRIVER, USE_DEP, EXPLICIT);
    RUN(1, DRIVER, USE_DEP, SEARCH);
    CHECK(access("UseValues.o", F_OK));
}

static void host_target(void) {
    RUN(0, "xcrun", "swiftc", "-print-target-info");
    FILE *f = fopen("stdout.txt", "r");
    CHECK(f);
    char s[1024];
    while (fgets(s, sizeof(s), f)) {
        const char *key = strstr(s, "\"triple\"");
        if (key) CHECK(sscanf(key, "\"triple\" : \"%255[^\"]\"", target) == 1);
    }
    CHECK(!fclose(f) && !strncmp(target, "arm64-", 6));
}

#define LIB(name) CACHE("lib"), "-j4", "-module-name", name, "-emit-module-path", "Binary/" name ".rapidmod", "-emit-object"
/* Objects of a library that may evolve are refused, so its interface is written by itself. */
#define SURFACE(name) DRIVER, "-module-name", name, "-enable-library-evolution", \
    "-emit-module-interface-path", "Surface/" name ".swiftinterface"
#define MATH LIB("Numbers"), "Double.swift", "Shift.swift"
#define PARTIAL CACHE("partial"), "-j4", "-module-name", "Numbers", \
    "-emit-object", "Double.swift", "Shift.swift"
#define DERIVED LIB("Derived"), "-I", "Binary", "Derived.swift"

static void swift(void) {
    host_target();
    CHECK(!mkdir("Binary", 0700) && !mkdir("Surface", 0700));
    put("Double.swift", "public func doubled(_ n: Int) -> Int { n * 2 }\n");
    put("Shift.swift", "public func shifted(_ n: Int) -> Int { doubled(n) + 7 }\n");
    put("Derived.swift", "import Numbers\npublic func via(_ n: Int) -> Int { shifted(n) - 1 }\n");
    BUILD(0, 3, 3, MATH);
    BUILD(0, 2, 2, DERIVED);
    RUN(0, SURFACE("Numbers"), "Double.swift", "Shift.swift");
    RUN(0, SURFACE("Derived"), "-I", "Binary", "Derived.swift");
    const char *const files[] = {
        "Double.o", "Shift.o", "Derived.o", "Binary/Numbers.rapidmod", "Binary/Derived.rapidmod"
    };
    const size_t count = sizeof(files) / sizeof(files[0]);
    Bytes before[sizeof(files) / sizeof(files[0])];
    for (size_t i = 0; i < count; ++i) {
        before[i] = read_bytes(files[i]);
        CHECK(!unlink(files[i]));
    }
    BUILD(3, 0, 0, MATH, READ_ONLY);
    BUILD(2, 0, 0, DERIVED, READ_ONLY);
    for (size_t i = 0; i < count; ++i) {
        CHECK(same(files[i], before[i]));
        free(before[i].data);
    }
    /* Link a restored consumer against one fresh and one reused provider object. */
    put("Double.swift", "public func doubled(_ n: Int) -> Int { n * 3 }\n");
    BUILD(0, 2, 2, PARTIAL);
    put("Double.swift", "public func doubled(_ n: Int) -> Int { n * 2 }\n");
    CHECK(!unlink("Double.o") && !unlink("Shift.o"));
    BUILD(1, 1, 1, PARTIAL);
    CHECK(!unlink("Double.swift") && !unlink("Shift.swift") && !unlink("Derived.swift"));
    CHECK(!unlink("Binary/Numbers.rapidmod") && !unlink("Binary/Derived.rapidmod"));
    put("Client.swift", "import Numbers\nimport Derived\n"
        "precondition(doubled(21) == 42)\nprecondition(shifted(20) == 47)\n"
        "precondition(via(20) == 46)\nprecondition(via(-6) == -6)\nprint(\"verified\")\n");
    char *modes[] = {"-Onone", "-O"};
    for (size_t i = 0; i < 2; ++i) {
        RUN(0, "xcrun", "swiftc", "-target", target, "-swift-version", "6",
            "-warnings-as-errors", modes[i], "-I", "Surface", "Client.swift",
            "Double.o", "Shift.o", "Derived.o", "-o", "client");
        RUN(0, "./client");
        Bytes result = read_bytes("stdout.txt");
        CHECK(!strcmp(result.data, "verified\n"));
        free(result.data);
        CHECK(!unlink("client"));
    }
}

/* Both files ask for the same lazily emitted conversion routine. They
 * must link together, also after a cache hit replaces either object. */
static void optimized(void) {
    if (!strcmp(target, "macos")) host_target();
    put("Left.swift", "public func left(_ x: String) -> Int? { Int(x) }\n");
    put("Right.swift", "public func right(_ x: String) -> Int? { Int(x) }\n");
    put("Verify.swift", "import Converted\nprecondition(left(\"23\") == 23)\n"
        "precondition(right(\"-41\") == -41)\nprecondition(left(\"x\") == nil)\n");
    char *options[] = {"-O", "-Osize"};
    RUN(0, DRIVER, "-module-name", "Converted", "-enable-library-evolution", "-emit-module-interface", "Left.swift", "Right.swift");
    for (size_t i = 0; i < 2; ++i) {
        BUILD(0, 2, 2, CACHE("optimized"), options[i], "-module-name", "Converted",
              "-emit-object", "-j2", "Left.swift", "Right.swift");
        RUN(0, "nm", "-m", "Left.o", "Right.o");
        Bytes names = read_bytes("stdout.txt");
        const char *symbol = "weak private external _rapidc_se_number_parse_int";
        const char *pos = strstr(names.data, symbol);
        CHECK(pos && strstr(pos + strlen(symbol), symbol));
        free(names.data);
        CHECK(!unlink("Left.o") && !unlink("Right.o"));
        BUILD(2, 0, 0, CACHE("optimized"), options[i], "-module-name", "Converted",
              "-emit-object", "-j1", "Left.swift", "Right.swift");
        RUN(0, "xcrun", "swiftc", "-target", target, "-swift-version", "6",
            options[i], "-I", ".", "Verify.swift", "Left.o", "Right.o", "-o", "verify");
        RUN(0, "./verify");
    }
}

/* Span multiple groups of lookups and exercise the parallel restore path. */
static void many(void) {
    enum { count = 69 };
    FILE *spec = fopen("many.tsv", "w");
    CHECK(spec);
    char src[48], obj[48], body[128];
    Bytes before[count];
    for (int i = 0; i < count; ++i) {
        snprintf(src, sizeof(src), "Unit%d.swift", i);
        snprintf(body, sizeof(body), "public func unit%d(_ x: Int) -> Int { x + %d }\n", i, i + 1);
        put(src, body);
        CHECK(fprintf(spec, "%s\tUnit%d.o\n", src, i) > 0);
    }
    CHECK(!fclose(spec));
    BUILD(0, count, count, CACHE("many"), "-j4", "--batch", "many.tsv");
    for (int i = 0; i < count; ++i) {
        snprintf(obj, sizeof(obj), "Unit%d.o", i);
        before[i] = read_bytes(obj);
        CHECK(!unlink(obj));
    }
    BUILD(count, 0, 0, CACHE("many"), "-j4", "--batch", "many.tsv");
    for (int i = 0; i < count; ++i) {
        snprintf(obj, sizeof(obj), "Unit%d.o", i);
        CHECK(same(obj, before[i]));
        free(before[i].data);
    }
    put("Unit65.swift", "public func unit65(_ x: Int) -> Int { x - 66 }\n");
    BUILD(count - 1, 1, 1, CACHE("many"), "-j4", "--batch", "many.tsv");
}

static int remove_entry(const char *path, const struct stat *st, int kind, struct FTW *info) {
    (void)st;
    (void)kind;
    (void)info;
    return remove(path);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*test)(void); } groups[] = {
        {"restore", restore}, {"metadata", metadata}, {"edits", edits}, {"layout", layout}, {"flags", flags},
        {"imports", imports}, {"swift", swift}, {"optimized", optimized}, {"many", many}
    };
    CHECK((argc == 2 || argc == 3) && realpath(argv[1], driver));
    char dir[] = "/tmp/driver-cache.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    unsigned ran = 0;
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        if (argc == 3 && strcmp(argv[2], groups[i].name)) continue;
        groups[i].test();
        ++ran;
    }
    CHECK(!chdir("/") && !nftw(dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS));
    CHECK(ran);
    puts("driver cache tests passed");
    return 0;
}
