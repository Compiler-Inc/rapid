/* The compiler as a program, started from the root of the tree: what it says about sources and jobs, that the number of
 * jobs, the order of the files and the cache do not change a byte, and how paths are written into debug info. Texts of
 * errors are those of the stock compiler. RAPIDC_SDK_IMAGE names the image of the macOS SDK, by default the one that the
 * scripts in tests/ use. */
#define _DARWIN_C_SOURCE
#include "../../../sdk/sdk_image_format.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static char compiler[PATH_MAX], image[PATH_MAX], root[] = "/tmp/rapidc-driver.XXXXXX", said[1 << 16];
static int failures;

static void fail(int line, const char *what) {
    printf("line %d: %s\n%s\n", line, what, said);
    failures++;
}
#define CHECK(c) do { if (!(c)) fail(__LINE__, #c); } while (0)

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) < 0 || fclose(f)) exit(3);
}

static char *get(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *data = malloc(1 << 20);
    *size = data ? fread(data, 1, 1 << 20, f) : 0;
    fclose(f);
    return data;
}

static bool equal(const char *a, const char *b) {
    size_t n = 0, m = 0;
    char *x = get(a, &n), *y = get(b, &m);
    bool same = x && y && n && n == m && !memcmp(x, y, n);
    free(x);
    free(y);
    return same;
}

static bool holds(const char *path, const char *text) {
    size_t n = 0;
    char *data = get(path, &n);
    bool found = data && memmem(data, n, text, strlen(text));
    free(data);
    return found;
}

/* Runs the compiler with these words; its output is in `said`. */
static int run(const char *words, ...) {
    char line[8192], *argv[256] = {compiler, "--sdk-image", image};
    va_list ap;
    va_start(ap, words);
    vsnprintf(line, sizeof line, words, ap);
    va_end(ap);
    int n = 3, status = 0;
    for (char *rest = line, *word; (word = strsep(&rest, " ")) != NULL && n < 255;) argv[n++] = word;
    argv[n] = NULL;
    posix_spawn_file_actions_t io;
    posix_spawn_file_actions_init(&io);
    posix_spawn_file_actions_addopen(&io, 1, "said", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&io, 1, 2);
    pid_t pid;
    int error = posix_spawn(&pid, compiler, &io, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&io);
    if (error) return -1;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    size_t size = 0;
    char *text = get("said", &size);
    snprintf(said, sizeof said, "%.*s", (int)size, text ? text : "");
    free(text);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
}
#define SAYS(text) CHECK(strstr(said, text))

static void check_names(void) {
    put("a/X.swift", "private func h() -> Int { return 1 }\npublic func fa() -> Int { return h() }\n");
    put("b/X.swift", "private func h() -> Int { return 2 }\npublic func fb() -> Int { return h() }\n");
    put("b/Y.swift", "public func fy() -> Int { return 3 }\n");
    CHECK(run("-c -parse-as-library -module-name M b/Y.swift a/X.swift ./b/X.swift b/../b/X.swift"));
    SAYS("error: filename \"X.swift\" used twice: 'a/X.swift' and './b/X.swift'\n");
    SAYS("note: filenames are used to distinguish private declarations with the same name\n");
    CHECK(access("X.o", F_OK) && access("Y.o", F_OK));
    put("batch.tsv", "a/X.swift\t1.o\nb/X.swift\t2.o\n");
    CHECK(run("--batch batch.tsv --module-name M"));
    SAYS("used twice: 'a/X.swift' and 'b/X.swift'");
    CHECK(access("1.o", F_OK));
}

static void check_jobs(void) {
    enum { FILES = 23 };
    char forward[1024] = "", backward[1024] = "", name[32], text[512];
    for (int i = 0; i < FILES; i++) {
        snprintf(name, sizeof name, "%sF%d.swift", i ? " " : "", i);
        strcat(forward, name);
        snprintf(name, sizeof name, "%sF%d.swift", i ? " " : "", FILES - 1 - i);
        strcat(backward, name);
        snprintf(name, sizeof name, "F%d.swift", i);
        snprintf(text, sizeof text, "private func one(_ x: Int) -> Int { return x + %d }\n"
                 "public func f%d(_ x: Int) -> Int { return one(x) * 2%s }\n", i, i, i % 3 ? " + f0(x)" : "");
        put(name, text);
    }
    CHECK(run("-c -j 1 -parse-as-library -module-name M %s", forward) == 0);
    mkdir("one", 0755);
    for (int i = 0; i < FILES; i++) {
        char from[32], to[32];
        snprintf(from, sizeof from, "F%d.o", i);
        snprintf(to, sizeof to, "one/F%d.o", i);
        CHECK(!rename(from, to));
    }
    const char *const ways[] = {"-j 2", "-j 9", "-j23", "-j 64", "-num-threads 0", "-num-threads 16", "-j 3 -num-threads 0"};
    for (size_t w = 0; w < 2 * sizeof ways / sizeof *ways; w++) {
        CHECK(run("-c %s -parse-as-library -module-name M %s", ways[w / 2], w % 2 ? backward : forward) == 0);
        for (int i = 0; i < FILES; i++) {
            char now[32], first[32];
            snprintf(now, sizeof now, "F%d.o", i);
            snprintf(first, sizeof first, "one/F%d.o", i);
            CHECK(equal(now, first));
            unlink(now);
        }
    }
    CHECK(run("-c -j 0 F0.swift"));
    SAYS("invalid value '0' in '-j'");
    CHECK(run("-c -j -1 F0.swift"));
    SAYS("invalid value '-1' in '-j'");
    CHECK(run("-c -num-threads x F0.swift"));
    SAYS("invalid value 'x' in '-num-threads'");

    const char *first = strrchr(backward, ' ') + 1;
    const char *last = strrchr(forward, ' ') + 1;
    put(first, "func pick<T>(_ a: T, _ b: T) -> T { a }\n");
    put(last, "public func result(_ x: Int) -> Int { pick(x, 17) }\n");
    const char *flags = "-c -O -parse-as-library -module-name M";
    CHECK(run("%s -wmo -o combined.o %s %s", flags, last, first) == 0);
    CHECK(holds("combined.o", "4pick") && holds("combined.o", "6result"));
    put("whole.json", "{\"\": {\"object\": \"merged.o\"}}");
    CHECK(run("%s -whole-module-optimization -output-file-map whole.json %s %s", flags, last, first) == 0);
    CHECK(equal("merged.o", "combined.o"));
    CHECK(run("%s -wmo -j 1 -num-threads 2 %s %s", flags, last, first) == 0);
    CHECK(holds("F0.o", "4pick") && holds("F22.o", "6result") && !holds("F22.o", "4pick"));
    CHECK(!rename("F22.o", "partition.o"));
    CHECK(run("%s -wmo -j 2 -num-threads 2 %s %s", flags, last, first) == 0);
    CHECK(equal("F22.o", "partition.o"));
    const char *cache = "-wmo --build-cache-dir whole-cache --build-cache-stats";
    CHECK(run("%s %s %s %s", flags, cache, last, first) == 0);
    SAYS("hits=0 misses=1");
    CHECK(equal("M.o", "combined.o"));
    CHECK(!unlink("M.o"));
    CHECK(run("%s %s %s %s", flags, cache, last, first) == 0);
    SAYS("hits=1 misses=0");
    CHECK(equal("M.o", "combined.o"));
    CHECK(run("%s %s -num-threads 2 %s %s", flags, cache, last, first) == 0);
    SAYS("hits=0 misses=2");
    CHECK(run("%s %s -num-threads 2 %s %s", flags, cache, last, first) == 0);
    SAYS("hits=2 misses=0");
    put(first, "func pick<T>(_ a: T, _ b: T) -> T { b }\n");
    CHECK(run("%s %s -num-threads 2 %s %s", flags, cache, last, first) == 0);
    SAYS("hits=0 misses=2");
    CHECK(holds("F22.o", "6result") && !equal("F22.o", "partition.o"));
    CHECK(run("%s %s %s %s", flags, cache, last, first) == 0);
    SAYS("hits=0 misses=1");
    CHECK(holds("M.o", "6result") && !equal("M.o", "combined.o"));
    put(first, "func pick<T>(_ a: T, _ b: T) -> T { missing(a) }\n");
    CHECK(run("%s -wmo -o bad.o %s %s", flags, last, first) != 0);
    CHECK(strstr(said, first) && access("bad.o", F_OK) != 0);

    put(first, "@inline( never ) func kept<T>(_ x: T) -> T { x }\n");
    put(last, "public func result(_ x: Int) -> Int { kept(x) }\n");
    CHECK(run("%s -wmo -j 1 -num-threads 2 %s %s", flags, last, first) == 0);
    CHECK(holds("F22.o", "4kept"));

    put(first, "func lookup(_ i: Int) -> Int { let t = [8, 2, 3, 7, 5, 1, 6, 4]\n return t[i] }\n");
    put(last, "public func result(_ x: Int) -> Int { lookup(x) }\n");
    CHECK(run("%s -wmo -o table.o %s %s", flags, last, first) == 0);
    CHECK(holds("table.o", "__const_arr_"));

    /* Both the parameter and the noescape operand need the nested type
     * substitution, including the indirect result and the error slot. */
    put(first, "struct Vessel<T> {\n"
               "  struct Handle { let value: T }\n"
               "  let item: T\n"
               "  func read<R>(_ body: (Handle) throws -> R) rethrows -> R { try body(Handle(value: item)) }\n"
               "  func first() -> T { read { $0.value } }\n"
               "}\n");
    put(last, "public func result(_ x: Int) -> Int { Vessel(item: x).first() }\n");
    CHECK(run("%s -j 1 %s %s", flags, last, first) == 0);
    CHECK(run("%s -wmo -j 1 -num-threads 2 %s %s", flags, last, first) == 0);
    CHECK(holds("F0.o", "6Vessel") && holds("F22.o", "6result") && !holds("F22.o", "6Vessel"));

    /* The explicit iterator has no loop to fuse. Its concrete template
     * must survive until the collection witnesses have been resolved. */
    put(first, "public func head(_ v: [Int]) -> Int {\n"
               "  var it = v.makeIterator()\n"
               "  return it.next() ?? 0\n"
               "}\n"
               "public func clamp(_ x: Double, _ y: Double) -> Double { min(x, max(y, x)) }\n"
               "public func inside(_ x: Int, _ y: Int, _ z: Int) -> Bool { (x..<y) ~= z }\n"
               "public func shifted(_ x: Int, _ n: UInt8) -> Int { x << n }\n");
    /* Resolve strong imports against the host image. */
    char host[128] = {0};
    CHECK(run("--version") == 0 && sscanf(said, "%*[^\n]\nTarget: %127s", host) == 1);
    CHECK(run("%s -target %s -wmo -o indices.o %s", flags, host, first) == 0);
    CHECK(holds("indices.o", "4head") && !holds("indices.o", "16IndexingIteratorV4next"));
    CHECK(!holds("indices.o", "3minyxx") && !holds("indices.o", "3maxyxx"));
    CHECK(!holds("indices.o", "3zzloiy") && !holds("indices.o", "2teoiy"));

    /* The signature of produce is visible to the module. The concrete
     * value and conformance records belong to the defining file. */
    put(first, "protocol Issue {}\n"
               "fileprivate struct Hidden: Issue { let code: Int }\n"
               "func produce(_ n: Int) -> any Issue { Hidden(code: n) }\n"
               "fileprivate final class Box { let n: Int; init(_ n: Int) { self.n = n } }\n"
               "func makeBox(_ n: Int) -> AnyObject { Box(n) }\n");
    put(last, "func fail(_ n: Int) -> any Issue { produce(n) }\n"
              "public func hold(_ n: Int) -> AnyObject { makeBox(n) }\n");
    CHECK(run("%s -j 1 %s %s", flags, first, last) == 0);
    CHECK(holds("F22.o", "7produce") && !holds("F22.o", "6Hidden"));
    CHECK(holds("F22.o", "7makeBox"));
    CHECK(run("%s -wmo -num-threads 2 %s %s", flags, first, last) == 0);
    CHECK(holds("F22.o", "7produce") && !holds("F22.o", "6Hidden"));
    CHECK(run("%s -wmo -o types.o %s %s", flags, first, last) == 0);

    /* Opening the same error twice needs separate identities. */
    put(first, "extension Error { func tag() -> Int { 5 } }\n"
               "func inspect(_ x: any Error) -> Int { x.tag() }\n"
               "public func twice(_ x: any Error) -> Int { inspect(x) + inspect(x) }\n");
    CHECK(run("%s -o scopes.o %s", flags, first) == 0);
    CHECK(holds("scopes.o", "5twice"));
}

static void check_paths(void) {
    char here[PATH_MAX], source[PATH_MAX + 32];
    CHECK(getcwd(here, sizeof here));
    snprintf(source, sizeof source, "%s/a/X.swift", here);
#define DEBUG "-c -g -parse-as-library -module-name M "
    CHECK(run(DEBUG "%s", source) == 0);
    CHECK(holds("X.o", here) && holds("X.o", source));
    CHECK(run(DEBUG "-file-prefix-map %s=/MAPPED %s", here, source) == 0);
    CHECK(!holds("X.o", here) && holds("X.o", "/MAPPED/a/X.swift"));
    CHECK(run(DEBUG "-debug-prefix-map %s=/D -file-prefix-map /none=/F %s", here, source) == 0);
    CHECK(!holds("X.o", here) && holds("X.o", "/D/a/X.swift"));
    CHECK(run(DEBUG "-file-compilation-dir . ./a/X.swift") == 0);
    CHECK(!holds("X.o", here) && holds("X.o", "a/X.swift"));
    rename("X.o", "first.o");
    mkdir("other", 0755);
    mkdir("other/a", 0755);
    put("other/a/X.swift", "private func h() -> Int { return 1 }\npublic func fa() -> Int { return h() }\n");
    CHECK(!chdir("other"));
    CHECK(run(DEBUG "-file-compilation-dir . a/X.swift") == 0);
    CHECK(!chdir(here));
    CHECK(equal("first.o", "other/X.o"));
    CHECK(run("-c -debug-prefix-map x a/X.swift"));
    SAYS("error: values for '-debug-prefix-map' must be in the format 'original=remapped', but 'x' was provided");
    CHECK(run("-c a/X.swift -file-prefix-map -o"));
    SAYS("but '-o' was provided");
}

static void check_cache(void) {
#define CACHED "-c -parse-as-library -module-name M --build-cache-dir cache --build-cache-stats "
    unlink("X.o");
    CHECK(run(CACHED "a/X.swift") == 0);
    SAYS("hits=0 misses=1");
    CHECK(run(CACHED "a/X.swift") == 0);
    SAYS("hits=1 misses=0");
    CHECK(run(CACHED "-j 7 -diagnostic-style=llvm a/X.swift") == 0 || run(CACHED "-j 7 a/X.swift") == 0);
    SAYS("hits=1 misses=0");
    const char *const others[] = {"-g", "-g -file-compilation-dir /z", "-g -debug-prefix-map /q=/r", "-enable-testing", "-D NAME",
                                  "-g -debug-prefix-map /q=/s"};
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        CHECK(run(CACHED "%s a/X.swift", others[i]) == 0);
        SAYS("hits=0 misses=1");
    }
}

/* An option is honoured, has a reason to change nothing, or is refused by name, and every fault of the line ends with 1. */
static void check_options(void) {
    static const struct { const char *words, *says; } wrong[] = {
        {"-foo", "error: unknown argument: '-foo'\n"},
        {"-Ox a/X.swift", "error: unknown argument: '-Ox'\n"},
        {"-Xfrontend -foo", "<unknown>:0: error: unknown argument: '-foo'\n"},
        {"-c a/X.swift -o", "error: missing argument value for '-o'\n"},
        {"-Xfrontend -module-name", "<unknown>:0: error: missing argument value for '-module-name', expected 1 argument(s)\n"},
        {"-c -lto=llvm-full a/X.swift", "error: option '-lto=' is not supported yet"},
        {"-c -ld-path=/x a/X.swift", "error: option '-ld-path=' is not supported yet"},
        {"-c -link-objc-runtime a/X.swift", "error: option '-link-objc-runtime' is not supported yet"},
        {"-c -output-file-map none.json a/X.swift", "error: unable to load output file map 'none.json': The file \u201cnone.json"},
        {"-c -output-file-map a/X.swift a/X.swift", "error: unable to load output file map 'a/X.swift': The data"},
        {"-c -working-directory none a/X.swift", "error: cannot use the working directory '/"},
        {"-c -Xfrontend -disable-reflection-metadata a/X.swift",
         "<unknown>:0: error: option '-disable-reflection-metadata' is not supported yet"},
        {"-c -disable-reflection-metadata a/X.swift", "warning: save unknown driver flag -disable-reflection-metadata as "
         "additional swift-frontend flag\n<unknown>:0: error: option '-disable-reflection-metadata' is not supported yet"},
        {"-c -swift-version 7 a/X.swift", "<unknown>:0: error: invalid value '7' in '-swift-version 7'\n"},
        {"-c -Xfrontend -warn-long-expression-type-checking=-1 a/X.swift",
         "<unknown>:0: error: invalid value '-1' in '-warn-long-expression-type-checking='\n"},
        {"-c -Xfrontend -warn-long-expression-type-checking= a/X.swift",
         "<unknown>:0: error: invalid value '' in '-warn-long-expression-type-checking='\n"},
        {"-c -Xfrontend -warn-long-expression-type-checking=abc a/X.swift",
         "<unknown>:0: error: invalid value 'abc' in '-warn-long-expression-type-checking='\n"},
        {"-c -Xfrontend -warn-long-function-bodies=-5 a/X.swift",
         "<unknown>:0: error: invalid value '-5' in '-warn-long-function-bodies='\n"},
        {"-c -Xfrontend -warn-long-function-bodies= a/X.swift",
         "<unknown>:0: error: invalid value '' in '-warn-long-function-bodies='\n"},
        {"-c -warn-long-expression-type-checking=bad a/X.swift",
         "warning: save unknown driver flag -warn-long-expression-type-checking=bad as additional swift-frontend flag\n"
         "<unknown>:0: error: invalid value 'bad' in '-warn-long-expression-type-checking='\n"},
        {"-c -language-mode 3 a/X.swift", "invalid value '3' in '-language-mode 3'"},
        {"-c -language-mode 4.1 a/X.swift", "invalid value '4.1' in '-language-mode 4.1'"},
        {"-c -strict-concurrency=x a/X.swift", "error: invalid value 'x' in '-strict-concurrency=x'\n"},
        {"-c -D 1x -Da-b a/X.swift", "error: conditional compilation flags must be valid Swift identifiers (rather than '1x')\n"
         "error: conditional compilation flags must be valid Swift identifiers (rather than 'a-b')\n"},
        {"-c -module-name a-b a/X.swift", "error: module name \"a-b\" is not a valid identifier\n"},
        {"-c a/X.swift b/Y.swift -o x.o", "error: cannot specify -o when generating multiple output files\n"},
        {"-c", "error: no input files\n"},
        {"a/X.swift", "a program cannot be linked yet"},
        {"-target none a/X.swift", "error: unsupported target 'none'\n"},
    };
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        const int status = run("%s", wrong[i].words);
        if (status != 1 || !strstr(said, wrong[i].says)) printf("%s: status %d\n", wrong[i].words, status), fail(__LINE__, wrong[i].says);
        CHECK(access("X.o", F_OK));
    }
    /* What changes nothing, in either place, and the later of two. */
    CHECK(run("-c -parse-as-library a/X.swift") == 0);
    CHECK(!rename("X.o", "plain.o"));
    static const char *const same[] = {
        "-module-cache-path /none", "-no-color-diagnostics", "-serialize-debugging-options -enable-batch-mode",
        "-Xfrontend -serialize-debugging-options", "-framework Unseen -lunseen", "-g -gnone", "-O -Onone", "-language-mode 6",
        "-language-mode 5 -swift-version 6", "-language-mode 4.2 -swift-version 6", "-swift-version 4 -language-mode 6",
        "-Xfrontend -warn-long-expression-type-checking=200 -Xfrontend -warn-long-function-bodies=100",
        "-Xfrontend -warn-long-expression-type-checking=0 -Xfrontend -warn-long-function-bodies=0",
        "-warn-long-expression-type-checking=200 -warn-long-function-bodies=100",
    };
    for (size_t i = 0; i < sizeof same / sizeof *same; i++) {
        CHECK(run("-c -parse-as-library %s a/X.swift", same[i]) == 0);
        if (!equal("X.o", "plain.o")) fail(__LINE__, same[i]);
        unlink("X.o");
    }
    CHECK(run("-c -parse-as-library -Xfrontend -lseen a/X.swift") == 0 && holds("X.o", "-lseen"));
    unlink("X.o");
    CHECK(run("-c -parse-as-library -DX=1 a/X.swift") == 0);
    SAYS("warning: conditional compilation flags do not have values in Swift; they are either present or absent (rather than 'X=1')\n");
    unlink("X.o");
    put("#s.swift", "public func f() {}\n");
    put("words", "-c -parse-as-library #s.swift // a/X.swift\n// all of this line\n");
    CHECK(run("@words"));
    SAYS("error: unexpected input file: /\n");
    put("words", "-c -parse-as-library #s.swift\n// b/Y.swift\na/X.swift\n");
    CHECK(run("@words") == 0 && !access("#s.o", F_OK) && !access("X.o", F_OK) && access("Y.o", F_OK));
    unlink("X.o");
}

/* What build tools ask first. tests/ask_diff.sh compares the answers with those of the stock compiler. */
static void check_questions(void) {
    CHECK(run("--version") == 0 && !strncmp(said, "Swift version 6.4.4 (", 21) && strstr(said, "\nTarget: arm64-apple-macosx"));
    CHECK(run("-version -target arm64-apple-ios17.0") == 0 && strstr(said, "\nTarget: arm64-apple-macosx"));
    CHECK(run("-print-target-info -target arm64-apple-ios16.0-simulator -sdk a\"b") == 0);
    SAYS("\"unversionedTriple\": \"arm64-apple-ios-simulator\"");
    SAYS("\"swiftRuntimeCompatibilityVersion\": \"5.7\"");
    SAYS("\"libraryName\": \"swiftCompatibilityPacks\"");
    SAYS("\"sdkPath\": \"a\\\"b\"");
    CHECK(run("-print-target-info -target arm64-apple-ios17.0") == 0);
    SAYS("\"unversionedTriple\": \"arm64-apple-ios\"");
    SAYS("\"moduleTriple\": \"arm64-apple-ios\"");
    SAYS("\"platform\": \"iphoneos\"");
    CHECK(run("-print-target-info -target arm64-apple-macosx27.0") == 0 && strstr(said, "\"compatibilityLibraries\": [ ]"));
    CHECK(run("-print-target-info -target arm64-other-ios17.0") == 1);
    SAYS("error: nothing is known of the target 'arm64-other-ios17.0'\n");
    CHECK(run("-print-target-info -bogus") == 1);
}

static void check_map(void) {
    char here[PATH_MAX], text[4 * PATH_MAX];
    CHECK(getcwd(here, sizeof here));
    mkdir("out", 0755);
    put("map.json", "{ \"\": {\"swift-dependencies\": \"m.swiftdeps\"},\n  \"./a/X.swift\": {\"object\": \"out/x.swift.o\", "
        "\"unknown\": \"none\", \"object\": \"out/second.o\"}, \"c.swift\": {\"object\": \"out/c.o\"} }\n");
#define MAPPED "-c -parse-as-library -module-name M -output-file-map "
    unlink("X.o");
    unlink("Y.o");
    CHECK(run(MAPPED "map.json a/X.swift b/Y.swift") == 0);
    CHECK(!access("out/x.swift.o", F_OK) && !access("Y.o", F_OK) && access("X.o", F_OK) && access("out/second.o", F_OK));
    CHECK(access("m.swiftdeps", F_OK) && access("none", F_OK));
    /* -whole-module-optimization with threads: an object for each file */
    unlink("out/x.swift.o");
    CHECK(run(MAPPED "map.json -wmo -enable-batch-mode -num-threads 2 a/X.swift b/Y.swift") == 0);
    SAYS("warning: ignoring '-enable-batch-mode' because '-whole-module-optimization' was also specified\n");
    CHECK(!access("out/x.swift.o", F_OK));
    CHECK(run("-c -parse-as-library -module-name M -wmo -no-whole-module-optimization a/X.swift") == 0);
    /* -working-directory: every path is one of that folder, and the sources have whole names */
    unlink("a/X.o");
    CHECK(run("-c -g -parse-as-library -module-name M -working-directory a X.swift") == 0);
    snprintf(text, sizeof text, "%s/a/X.swift", here);
    CHECK(holds("a/X.o", text));
    snprintf(text, sizeof text, "{\"X.swift\": {\"object\": \"../out/w.o\"}}");
    put("a/map.json", text);
    CHECK(run(MAPPED "map.json -working-directory %s/a X.swift", here) == 0 && !access("out/w.o", F_OK));
}

static void check_twice(void) {
    CHECK(run("-c -enable-deterministic-check -parse-as-library -module-name M a/X.swift b/Y.swift") == 0);
    SAYS("remark: produced matching output file 'X.o' for deterministic check: hash '");
    SAYS("remark: produced matching output file 'Y.o' for deterministic check: hash '");
    put("table.swift", "public func lookup(_ i: Int) -> Int { [2, 3, 5, 7, 11][i] }\n");
    CHECK(run("-c -O -enable-deterministic-check -parse-as-library -module-name M table.swift") == 0);
    CHECK(holds("table.o", "__const_arr_"));
}

static void check_image_errors(void) {
    put("circ.swift", "typealias A = B\ntypealias B = A\n");
    put("bad.swift", "public func broken( {\n");
    put("circ.tsv", "circ.swift\t/dev/null\n");
    put("bad.tsv", "bad.swift\t/dev/null\n");
    CHECK(run("-target arm64-apple-macosx26.0 --one=only --one-open=all -module-name M --survey-module-image circ.rmi --one-report=circ.rep --batch circ.tsv") == 1);
    SAYS("cannot prepare module image: type alias 'A' references itself");
    CHECK(!strstr(said, "the module was not opened"));
    CHECK(run("-target arm64-apple-macosx26.0 --one=only --one-open=all -module-name M --survey-module-image bad.rmi --one-report=bad.rep --batch bad.tsv") == 1);
    SAYS("cannot prepare module image: syntax error:");
    CHECK(!strstr(said, "the module was not opened"));
}

int main(void) {
    if (!realpath("compiler/rapidc_v6", compiler)) return puts("compiler/rapidc_v6 is not built"), 1;
    const char *named = getenv("RAPIDC_SDK_IMAGE"), *home = getenv("HOME");
    if (!named) named = getenv("RAPID_SDK_IMAGE");
    if (named) snprintf(image, sizeof image, "%s", named);
    else snprintf(image, sizeof image, "%s/.cache/rapid/sdk-macos-format%u.img", home ? home : "", (unsigned)SDK_IMG_VERSION);
    if (access(image, R_OK)) return printf("no SDK image %s: nothing is compiled\n", image), 0;
    if (!mkdtemp(root) || chdir(root) || mkdir("a", 0755) || mkdir("b", 0755)) return 1;
    check_names();
    check_options();
    check_jobs();
    check_paths();
    check_cache();
    check_questions();
    check_map();
    check_twice();
    check_image_errors();
    char command[64];
    snprintf(command, sizeof command, "rm -rf %s", root);
    if (failures) printf("kept %s\n", root);
    else return system(command) != 0;
    return 1;
}
