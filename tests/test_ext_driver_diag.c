/* Pass the driver path and optionally one group (diagnostics, warnings, flags,
 * paths, batch, cache, parity, header). The installed libclang reads every .dia
 * file back. DIAG_LIBCLANG selects another copy of it. */
#define _DARWIN_C_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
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

static void fail(int line, const char *what) {
    fprintf(stderr, "driver diagnostics test line %d: %s\n", line, what);
    FILE *fp = fopen("stderr.txt", "r");
    if (fp) {
        char linebuf[512];
        while (fgets(linebuf, sizeof(linebuf), fp)) fputs(linebuf, stderr);
        fclose(fp);
    }
    exit(1);
}
#define CHECK(c) do { if (!(c)) fail(__LINE__, #c); } while (0)

static void run(int line, int expected, const char *const args[]) {
    posix_spawn_file_actions_t act;
    CHECK(!posix_spawn_file_actions_init(&act));
    int flags = O_WRONLY | O_CREAT | O_TRUNC;
    CHECK(!posix_spawn_file_actions_addopen(&act, STDOUT_FILENO, "stdout.txt", flags, 0600));
    CHECK(!posix_spawn_file_actions_addopen(&act, STDERR_FILENO, "stderr.txt", flags, 0600));
    pid_t pid, got;
    CHECK(!posix_spawnp(&pid, args[0], &act, NULL, (char *const *)args, environ));
    CHECK(!posix_spawn_file_actions_destroy(&act));
    int status = 0;
    do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (got != pid || code != expected) {
        for (size_t i = 0; args[i]; ++i) fprintf(stderr, "%s ", args[i]);
        fprintf(stderr, "(exit %d, expected %d)\n", code, expected);
        fail(line, "unexpected command result");
    }
}

#define RUN(status, ...) run(__LINE__, status, (const char *const[]){"timeout", "60", __VA_ARGS__, NULL})
#define DRIVER driver, "-swift-version", "6", "-parse-as-library", "-target", "macos"
#define TYPECHECK DRIVER, "-typecheck"
#define SERIALIZE "-serialize-diagnostics-path"
#define JSON "--diagnostics-format", "json"

static void put(const char *path, const char *text) {
    FILE *fp = fopen(path, "wb");
    CHECK(fp && fputs(text, fp) >= 0 && !fclose(fp));
}

static char *read_file(const char *path, size_t *n) {
    FILE *fp = fopen(path, "rb");
    if (!fp) fail(__LINE__, path);
    CHECK(!fseek(fp, 0, SEEK_END));
    long size = ftell(fp);
    CHECK(size >= 0 && !fseek(fp, 0, SEEK_SET));
    char *s = malloc((size_t)size + 1);
    CHECK(s && fread(s, 1, (size_t)size, fp) == (size_t)size && !fclose(fp));
    s[size] = 0;
    if (n) *n = (size_t)size;
    return s;
}

static void quiet(void) {
    char *s = read_file("stderr.txt", NULL);
    CHECK(!*s);
    free(s);
}

static void expect(int line, const char *path, const char *text, bool present) {
    char *s = read_file(path, NULL);
    if ((strstr(s, text) != NULL) != present) {
        fprintf(stderr, "%s: %s '%s'\n%s\n", path, present ? "missing" : "unexpected", text, s);
        fail(line, "text check");
    }
    free(s);
}
#define HAS(path, text) expect(__LINE__, path, text, true)
#define LACKS(path, text) expect(__LINE__, path, text, false)
#define ABSENT(path) CHECK(access(path, F_OK) != 0 && errno == ENOENT)

static void check_report(const char *level, const char *message, bool json) {
    char tag[64];
    snprintf(tag, sizeof(tag), json ? "\"severity\":\"%s\"" : "%s: ", level);
    char *s = read_file("stderr.txt", NULL);
    const char *first = strstr(s, tag);
    CHECK(first && !strstr(first + 1, tag) && strstr(s, message));
    if (json) {
        const char *nl = strchr(s, '\n');
        CHECK(*s == '{' && nl && nl > s && nl[-1] == '}' && !nl[1]);
        CHECK(strstr(s, "\"message\":") && strstr(s, "\"line\":") && strstr(s, "\"column\":"));
    }
    free(s);
    s = read_file("stdout.txt", NULL);
    CHECK(!strstr(s, tag) && (!json || !*s));
    free(s);
}

/* Use the installed reader independently of the writer under test. */
typedef struct { const void *data; unsigned flags; } DString;
typedef struct { const void *data[2]; unsigned encoded; } DPoint;
typedef struct { const void *data[2]; unsigned begin, end; } DRange;
static struct {
    void *lib;
    void *(*loadDiagnostics)(const char *, unsigned *, DString *);
    void (*disposeDiagnosticSet)(void *);
    unsigned (*getNumDiagnosticsInSet)(void *);
    void *(*getDiagnosticInSet)(void *, unsigned);
    void (*disposeDiagnostic)(void *);
    unsigned (*getDiagnosticSeverity)(void *);
    DString (*getDiagnosticSpelling)(void *);
    DPoint (*getDiagnosticLocation)(void *);
    unsigned (*getDiagnosticNumRanges)(void *);
    DRange (*getDiagnosticRange)(void *, unsigned);
    DPoint (*getRangeStart)(DRange);
    DPoint (*getRangeEnd)(DRange);
    unsigned (*getDiagnosticNumFixIts)(void *);
    void (*getSpellingLocation)(DPoint, void **, unsigned *, unsigned *, unsigned *);
    DString (*getFileName)(void *);
    const char *(*getCString)(DString);
    void (*disposeString)(DString);
} reader;

static void open_reader(void) {
    char found[PATH_MAX];
    const char *path = getenv("DIAG_LIBCLANG");
    if (!path || !*path) {
        RUN(0, "xcrun", "--find", "clang");
        char *tool = read_file("stdout.txt", NULL), *bin = strstr(tool, "/bin/clang");
        CHECK(bin);
        snprintf(found, sizeof(found), "%.*s/lib/libclang.dylib", (int)(bin - tool), tool);
        free(tool);
        path = found;
    }
    reader.lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!reader.lib) fprintf(stderr, "%s\n", dlerror());
    CHECK(reader.lib);
#define LOAD(name) do { \
    void *sym = dlsym(reader.lib, "clang_" #name); \
    CHECK(sym); \
    memcpy(&reader.name, &sym, sizeof(sym)); \
} while (0)
    LOAD(loadDiagnostics);
    LOAD(disposeDiagnosticSet);
    LOAD(getNumDiagnosticsInSet);
    LOAD(getDiagnosticInSet);
    LOAD(disposeDiagnostic);
    LOAD(getDiagnosticSeverity);
    LOAD(getDiagnosticSpelling);
    LOAD(getDiagnosticLocation);
    LOAD(getDiagnosticNumRanges);
    LOAD(getDiagnosticRange);
    LOAD(getRangeStart);
    LOAD(getRangeEnd);
    LOAD(getDiagnosticNumFixIts);
    LOAD(getSpellingLocation);
    LOAD(getFileName);
    LOAD(getCString);
    LOAD(disposeString);
#undef LOAD
}

typedef struct {
    unsigned severity;
    const char *file;           /* NULL only for an empty set */
    unsigned line, col;
    const char *message;
    const char *highlight;      /* source text of the only range, NULL for no range */
} Expected;

static size_t place(DPoint at, const char *file, unsigned *line, unsigned *col) {
    void *source = NULL;
    unsigned offset;
    reader.getSpellingLocation(at, &source, line, col, &offset);
    CHECK(source);
    DString name = reader.getFileName(source);
    CHECK(reader.getCString(name) && !strcmp(reader.getCString(name), file));
    reader.disposeString(name);
    return offset;
}

/* Line, byte column and byte offset are stored separately and must agree. */
static void check_offset(const char *text, unsigned line, unsigned col, size_t offset) {
    const char *start = text;
    for (unsigned i = 1; i < line; ++i) {
        start = strchr(start, '\n');
        CHECK(start);
        ++start;
    }
    CHECK(offset <= strlen(text) && offset == (size_t)(start - text) + col - 1);
}

static void check_set(int at, const char *path, const Expected *want, unsigned count) {
    size_t n;
    char *data = read_file(path, &n);
    CHECK(n > 4 && !(n % 4) && !memcmp(data, "DIAG", 4));
    free(data);
    unsigned err = 0;
    DString reason = {0};
    void *set = reader.loadDiagnostics(path, &err, &reason);
    reader.disposeString(reason);
    CHECK(set && !err);
    unsigned found = reader.getNumDiagnosticsInSet(set);
    if (found != count) {
        fprintf(stderr, "%s: %u diagnostics, expected %u\n", path, found, count);
        fail(at, "diagnostic count");
    }
    for (unsigned i = 0; i < count; ++i) {
        const Expected *w = &want[i];
        void *d = reader.getDiagnosticInSet(set, i);
        DString msg = reader.getDiagnosticSpelling(d);
        const char *text = reader.getCString(msg);
        unsigned line, col, severity = reader.getDiagnosticSeverity(d);
        size_t offset = place(reader.getDiagnosticLocation(d), w->file, &line, &col);
        if (severity != w->severity || line != w->line || col != w->col || !text || strcmp(text, w->message)) {
            fprintf(stderr, "%s[%u]: severity %u at %u:%u: %s\n", path, i, severity, line, col, text);
            fail(at, "diagnostic contents");
        }
        reader.disposeString(msg);
        if (access(w->file, F_OK) == 0) {
            char *source = read_file(w->file, NULL);
            check_offset(source, line, col, offset);
            CHECK(reader.getDiagnosticNumRanges(d) == (w->highlight != NULL));
            if (w->highlight) {
                DRange range = reader.getDiagnosticRange(d, 0);
                size_t begin = place(reader.getRangeStart(range), w->file, &line, &col);
                check_offset(source, line, col, begin);
                size_t end = place(reader.getRangeEnd(range), w->file, &line, &col);
                check_offset(source, line, col, end);
                CHECK(end - begin == strlen(w->highlight) && !strncmp(source + begin, w->highlight, end - begin));
            }
            free(source);
        }
        /* The frontend offers no fix-its, so none can be stored. */
        CHECK(reader.getDiagnosticNumFixIts(d) == 0);
        reader.disposeDiagnostic(d);
    }
    reader.disposeDiagnosticSet(set);
}

enum { NOTE = 1, WARNING = 2, ERROR = 3 };
#define DIA(path, ...) do { \
    const Expected want_[] = {__VA_ARGS__}; \
    check_set(__LINE__, path, want_, sizeof(want_) / sizeof(want_[0])); \
} while (0)
#define EMPTY_DIA(path) check_set(__LINE__, path, NULL, 0)
#define PARSE_ERROR "expected parameter name followed by ':'"

static void diagnostics(void) {
    put("success.dia", "old output");
    RUN(0, TYPECHECK, SERIALIZE, "success.dia", "Valid.swift");
    quiet();
    EMPTY_DIA("success.dia");
    RUN(0, TYPECHECK, "-Xfrontend", SERIALIZE, "-Xfrontend", "with space.dia", "Valid.swift");
    quiet();
    EMPTY_DIA("with space.dia");

    RUN(1, TYPECHECK, SERIALIZE, "parse.dia", "Broken.swift");
    check_report("error", "Broken.swift:2:14: ", false);
    DIA("parse.dia", {ERROR, "Broken.swift", 2, 14, PARSE_ERROR, NULL});
    put("bad\"name.swift", "\nfunc broken( {");
    RUN(1, TYPECHECK, JSON, "-Xfrontend", SERIALIZE, "-Xfrontend", "quoted.dia", "bad\"name.swift");
    check_report("error", "\"file\":\"bad\\\"name.swift\"", true);
    DIA("quoted.dia", {ERROR, "bad\"name.swift", 2, 14, PARSE_ERROR, NULL});

    /* A type error, after a scalar of two bytes and with CRLF lines. */
    put("Type.swift", "// caf\xc3\xa9\r\npublic func bad() -> Int { /* \xc3\xa9 */ return \"x\" }\r\n");
    RUN(1, DRIVER, "-emit-object", "-o", "Type.o", SERIALIZE, "type.dia", "Type.swift");
    check_report("error", "Type.swift:2:", false);
    ABSENT("Type.o");
    DIA("type.dia", {ERROR, "Type.swift", 2, 44,
        "cannot convert return expression of type 'String' to return type 'Int'", NULL});

    /* A file without native support fails after the frontend. */
    put("Late.swift", "import Foundation\n@objc public class Late: NSObject { @objc public func f() {} }\n");
    RUN(1, DRIVER, "-emit-object", "-o", "Late.o", SERIALIZE, "late.dia", "Late.swift");
    char *text = read_file("stderr.txt", NULL), *message = strstr(text, "error: ");
    CHECK(message && !strncmp(text, "Late.swift:1:1: ", 16));
    message += strlen("error: ");
    message[strcspn(message, "\n")] = 0;
    DIA("late.dia", {ERROR, "Late.swift", 1, 1, message, NULL});
    free(text);
}

static void warnings(void) {
    put("Notice.swift", "// comment\n#warning(\"review value\")\npublic func f() {}\n");
    RUN(0, TYPECHECK, SERIALIZE, "notice.dia", "Notice.swift");
    check_report("warning", "Notice.swift:2:10: ", false);
    DIA("notice.dia", {WARNING, "Notice.swift", 2, 10, "review value", "\"review value\""});
    RUN(0, DRIVER, "-emit-object", "-o", "notice.o", "Notice.swift");
    check_report("warning", "review value", false);
    CHECK(!access("notice.o", F_OK));
    RUN(1, DRIVER, "-warnings-as-errors", JSON, SERIALIZE, "raised.dia",
        "-emit-object", "-o", "raised.o", "Notice.swift");
    check_report("error", "review value", true);
    DIA("raised.dia", {ERROR, "Notice.swift", 2, 10, "review value", "\"review value\""});
    ABSENT("raised.o");
    RUN(1, DRIVER, "-warnings-as-errors", "-emit-object", "-o", "raised.o", "Notice.swift");
    HAS("stdout.txt", "ERROR\tNotice.swift\treview value\n");

    /* The last of the two opposite options counts. */
    RUN(0, TYPECHECK, "-warnings-as-errors", "-no-warnings-as-errors", "Notice.swift");
    check_report("warning", "review value", false);
    RUN(1, TYPECHECK, "-no-warnings-as-errors", "-warnings-as-errors", "Notice.swift");
    check_report("error", "review value", false);
    RUN(0, TYPECHECK, "-warnings-as-errors", "Valid.swift");
    quiet();

    /* Reusing the prior path must replace the warning with an empty set. */
    RUN(0, TYPECHECK, "-suppress-warnings", JSON, SERIALIZE, "notice.dia", "Notice.swift");
    quiet();
    EMPTY_DIA("notice.dia");
    put("Rejected.swift", "#warning(\"ignored\")\n#error(\"not supported\")\n");
    RUN(1, TYPECHECK, "-suppress-warnings", SERIALIZE, "error.dia", "Rejected.swift");
    check_report("error", "not supported", false);
    DIA("error.dia", {ERROR, "Rejected.swift", 2, 8, "not supported", "\"not supported\""});
    LACKS("stderr.txt", "warning:");
    LACKS("stderr.txt", "ignored");

    /* Several files. A file can need the operators of another one. */
    put("Operator.swift", "infix operator <+>: AdditionPrecedence\n"
        "func <+> (a: Int, b: Int) -> Int { return a + b }\n");
    put("Uses.swift", "#if ABSENT\n#warning(\"inactive\")\n#endif\n"
        "// #warning(\"comment\")\nlet text = \"#warning(1)\"\n"
        "func add() -> Int {\n    #warning(\"body\")\n    return 1 <+> 2\n}\n");
    RUN(0, DRIVER, "-emit-module-path", "many.rapidmod", SERIALIZE, "many.dia", "Notice.swift",
        "Uses.swift", "Operator.swift");
    DIA("many.dia", {WARNING, "Notice.swift", 2, 10, "review value", "\"review value\""},
        {WARNING, "Uses.swift", 7, 14, "body", "\"body\""});
}

static void flags(void) {
    RUN(1, TYPECHECK, "Valid.swift", SERIALIZE);
    check_report("error", SERIALIZE, false);
    RUN(1, TYPECHECK, JSON, "Valid.swift", "-emit-objc-header-path");
    check_report("error", "-emit-objc-header-path", true);
#define CONFLICT "conflicting options '-warnings-as-errors' and '-suppress-warnings'"
    RUN(1, TYPECHECK, "-suppress-warnings", "-warnings-as-errors", "Valid.swift");
    check_report("error", CONFLICT, false);
    RUN(1, TYPECHECK, "-warnings-as-errors", "-suppress-warnings", JSON, "Valid.swift");
    check_report("error", CONFLICT, true);
    RUN(0, TYPECHECK, "-warnings-as-errors", "-suppress-warnings", "-no-warnings-as-errors", "Valid.swift");
    quiet();
    RUN(1, DRIVER, "--audit", ".", SERIALIZE, "audit.dia");
    ABSENT("audit.dia");
}

static void paths(void) {
    RUN(1, DRIVER, "-emit-object", "-o", "missing.o", SERIALIZE, "missing/out.dia", "Valid.swift");
    check_report("error", "missing/out.dia", false);
    ABSENT("missing.o");
    CHECK(!mkdir("folder.dia", 0700) && !mkdir("locked", 0500));
    put("readonly.dia", "old output");
    CHECK(!chmod("readonly.dia", 0400));
    RUN(1, DRIVER, "-emit-object", "-o", "missing.o", SERIALIZE, "folder.dia", "Valid.swift");
    check_report("error", "folder.dia", false);
    RUN(1, DRIVER, "-emit-object", "-o", "missing.o", SERIALIZE, "readonly.dia", "Valid.swift");
    check_report("error", "readonly.dia", false);
    HAS("readonly.dia", "old output");
    ABSENT("missing.o");
    if (geteuid()) {
        RUN(1, TYPECHECK, SERIALIZE, "locked/out.dia", "Valid.swift");
        check_report("error", "locked/out.dia", false);
    }
    RUN(0, TYPECHECK, SERIALIZE, "/dev/null", "Valid.swift");

    /* An overlap must be found before anything is written. */
    put("Keep.swift", "public func keep() {}\n");
    RUN(1, TYPECHECK, SERIALIZE, "Keep.swift", "Keep.swift");
    check_report("error", "Keep.swift", false);
    HAS("Keep.swift", "public func keep() {}\n");
    CHECK(!link("Keep.swift", "keep.dia"));
    RUN(1, TYPECHECK, SERIALIZE, "keep.dia", "Keep.swift");
    HAS("Keep.swift", "public func keep() {}\n");
    RUN(1, DRIVER, "-emit-object", "-o", "same.out", SERIALIZE, "same.out", "Keep.swift");
    ABSENT("same.out");
    RUN(1, TYPECHECK, "-emit-objc-header-path", "missing/Api.h", SERIALIZE, "ok.dia", "Valid.swift");
    check_report("error", "missing/Api.h", false);
}

/* The reference compiler builds what a batch leaves out. The object of a file
 * that it would reject must therefore not exist, and exit code 0 means no error. */
static void batch(void) {
    put("Stop.swift", "\n#error(\"stop here\")\npublic func stop() {}\n");
    put("Warn.swift", "#warning(\"later\")\npublic func warn() {}\n");
    put("all.tsv", "Valid.swift\tvalid.o\nStop.swift\tstop.o\nWarn.swift\twarn.o\nBroken.swift\tbroken.o\n");
    RUN(0, DRIVER, "--batch", "all.tsv", "-emit-objc-header-path", "batch.h", SERIALIZE, "batch.dia");
    HAS("stdout.txt", "OK\tValid.swift\n");
    HAS("stdout.txt", "FALLBACK\tStop.swift\terror at line 2: stop here\n");
    HAS("stdout.txt", "OK\tWarn.swift\n");
    HAS("stdout.txt", "FALLBACK\tBroken.swift\t");
    HAS("stderr.txt", "Warn.swift:1:10: warning: later\n");
    HAS("stderr.txt", "batch.h:1:1: note: not written because a source file has errors\n");
    CHECK(!access("valid.o", F_OK) && !access("warn.o", F_OK));
    ABSENT("stop.o");
    ABSENT("broken.o");
    ABSENT("batch.h");
    DIA("batch.dia", {NOTE, "Stop.swift", 2, 8, "stop here", "\"stop here\""},
        {NOTE, "Broken.swift", 2, 14, PARSE_ERROR, NULL},
        {WARNING, "Warn.swift", 1, 10, "later", "\"later\""},
        {NOTE, "batch.h", 1, 1, "not written because a source file has errors", NULL});

    put("two.tsv", "Valid.swift\tvalid2.o\nWarn.swift\twarn2.o\n");
    RUN(0, DRIVER, JSON, "-warnings-as-errors", "--batch", "two.tsv", SERIALIZE, "raised.dia");
    HAS("stderr.txt", "\"file\":\"Warn.swift\",\"line\":1,\"column\":10,\"severity\":\"error\",\"message\":\"later\"");
    CHECK(!access("valid2.o", F_OK));
    ABSENT("warn2.o");
    DIA("raised.dia", {NOTE, "Warn.swift", 1, 10, "later", "\"later\""});
    RUN(0, DRIVER, "-suppress-warnings", "--batch", "two.tsv", "-emit-objc-header-path", "batch.h",
        SERIALIZE, "raised.dia");
    quiet();
    EMPTY_DIA("raised.dia");
    CHECK(!access("warn2.o", F_OK) && !access("batch.h", F_OK));

    put("bad.tsv", "Valid.swift\tvalid3.o\nno separator\n");
    RUN(1, DRIVER, "--batch", "bad.tsv", SERIALIZE, "manifest.dia");
    check_report("error", "bad.tsv:2:1: ", false);
}

/* A cached run repeats no diagnostics, so a run with a warning is never stored. */
static void cache(void) {
    put("Cached.swift", "#warning(\"again\")\npublic func cached() -> Int { return 3 }\n");
#define CACHED(status, ...) RUN(status, DRIVER, "--build-cache-dir", "store", "--build-cache-stats", \
    "-emit-object", "-o", "cached.o", SERIALIZE, "cached.dia", "Cached.swift", __VA_ARGS__)
    for (int i = 0; i < 2; ++i) {
        CACHED(0, "-Onone");
        HAS("stderr.txt", "Cached.swift:1:10: warning: again\n");
        DIA("cached.dia", {WARNING, "Cached.swift", 1, 10, "again", "\"again\""});
    }
    CACHED(1, "-warnings-as-errors");
    DIA("cached.dia", {ERROR, "Cached.swift", 1, 10, "again", "\"again\""});
    CACHED(0, "-suppress-warnings");
    HAS("stderr.txt", "hits=0 misses=1");
    CACHED(0, "-suppress-warnings");
    HAS("stderr.txt", "hits=1 misses=0");
    EMPTY_DIA("cached.dia");
    CACHED(0, "-Onone");
    DIA("cached.dia", {WARNING, "Cached.swift", 1, 10, "again", "\"again\""});
}

/* Compare both compilers on the same files, in text and in the stored set. */
static void parity(void) {
    static const struct { const char *name, *text; } inputs[] = {
        {"P0.swift", "public func fine() {}\n"},
        {"P1.swift", "let \xc3\xa9 = 1; #warning(\"caf\xc3\xa9 x\")\n\t#warning(  \"t\"  )\n#if FOO\n"
                     "#warning(\"off\")\n#else\n#warning(\"on\")\n#endif\n"
                     "func f(_ i: Int) { switch i {\n#warning(\"sw\")\ncase 1: break\ndefault: break } }\n"
                     "struct S {\n #warning(\"mem\")\n var a = 1 }\n"
                     "func g() { let h = { () -> Int in\n #warning(\"closure\")\n return 2 }\n _ = h() }\n"},
        {"P2.swift", "public func a() {}\r\n#error(\"stop\")\r\n"},
        {"P3.swift", "#warning(\"say \\\"hi\\\" \\u{e9}\\u{1F600}\\t\\\\\")\n#warning(\"\")\n"
                     "#warning(#\"raw \"\\n\" \\#u{41}\"#)\n"},
    };
    static const char *const modes[] = {"-Onone", "-suppress-warnings", "-warnings-as-errors"};
    RUN(0, "xcrun", "--sdk", "macosx", "--show-sdk-path");
    char *sdk = read_file("stdout.txt", NULL);
    sdk[strcspn(sdk, "\n")] = 0;
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        const char *name = inputs[i].name;
        put(name, inputs[i].text);
        for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); ++m) {
            int status = i == 2 || (m == 2 && (i == 1 || i == 3)) ? 1 : 0;
            RUN(status, "xcrun", "swiftc", "-frontend", "-typecheck", "-sdk", sdk, "-swift-version", "6",
                "-parse-as-library", "-diagnostic-style", "llvm", modes[m], SERIALIZE, "want.dia", name);
            char *text = read_file("stderr.txt", NULL);
            RUN(status, TYPECHECK, modes[m], SERIALIZE, "have.dia", name);
            unsigned count = 0;
            for (char *line = text, *end; *line; line = end) {
                end = strchr(line, '\n');
                end = end ? end + 1 : line + strlen(line);
                if (strncmp(line, name, strlen(name))) continue; /* a source excerpt */
                char copy[256];
                snprintf(copy, sizeof(copy), "%.*s", (int)(end - line), line);
                HAS("stderr.txt", copy);
                ++count;
            }
            free(text);
            void *sets[2];
            const char *const files[] = {"want.dia", "have.dia"};
            for (int k = 0; k < 2; ++k) {
                unsigned err;
                DString reason = {0};
                sets[k] = reader.loadDiagnostics(files[k], &err, &reason);
                reader.disposeString(reason);
                CHECK(sets[k] && reader.getNumDiagnosticsInSet(sets[k]) == count);
            }
            for (unsigned j = 0; j < count; ++j) {
                void *d[] = {reader.getDiagnosticInSet(sets[0], j), reader.getDiagnosticInSet(sets[1], j)};
                CHECK(reader.getDiagnosticSeverity(d[0]) == reader.getDiagnosticSeverity(d[1]));
                CHECK(reader.getDiagnosticNumRanges(d[0]) == 1 && reader.getDiagnosticNumRanges(d[1]) == 1);
                CHECK(reader.getDiagnosticNumFixIts(d[0]) == 0 && reader.getDiagnosticNumFixIts(d[1]) == 0);
                DString msg[] = {reader.getDiagnosticSpelling(d[0]), reader.getDiagnosticSpelling(d[1])};
                CHECK(!strcmp(reader.getCString(msg[0]), reader.getCString(msg[1])));
                size_t offset[2][3];
                unsigned line[2][3], col[2][3];
                for (int k = 0; k < 2; ++k) {
                    DRange range = reader.getDiagnosticRange(d[k], 0);
                    offset[k][0] = place(reader.getDiagnosticLocation(d[k]), name, &line[k][0], &col[k][0]);
                    offset[k][1] = place(reader.getRangeStart(range), name, &line[k][1], &col[k][1]);
                    offset[k][2] = place(reader.getRangeEnd(range), name, &line[k][2], &col[k][2]);
                    reader.disposeString(msg[k]);
                    reader.disposeDiagnostic(d[k]);
                }
                CHECK(!memcmp(offset[0], offset[1], sizeof(offset[0])) && !memcmp(line[0], line[1], sizeof(line[0])) &&
                      !memcmp(col[0], col[1], sizeof(col[0])));
            }
            reader.disposeDiagnosticSet(sets[0]);
            reader.disposeDiagnosticSet(sets[1]);
        }
    }
    free(sdk);
    RUN(1, "xcrun", "swiftc", "-typecheck", "-warnings-as-errors", "-suppress-warnings", "P0.swift");
    HAS("stderr.txt", "error: " CONFLICT "\n");
    RUN(0, "xcrun", "swiftc", "-typecheck", "-parse-as-library", "-warnings-as-errors", "-suppress-warnings",
        "-no-warnings-as-errors", "P1.swift");
    quiet();
}

static void header(void) {
    put("Types.swift",
        "import Foundation\n"
        "@objc(BRState) public enum State: Int { case idle, ready = 3 }\n"
        "@objc(BRReader) public protocol Reader: AnyObject { func started(_ state: State) }\n");
    put("Store.swift",
        "import Foundation\n"
        "@objc(BRStore) @objcMembers public final class Store: NSObject {\n"
        "    public weak var reader: Reader?\n"
        "    public var groups: [String: [String]] = [:]\n"
        "    public func begin() { reader?.started(.ready) }\n"
        "    public func fetch(_ key: String) async throws -> String { return key + \"!\" }\n"
        "    public func check(_ n: Int) throws { if n < 0 { throw NSError(domain: \"Store\", code: n) } }\n"
        "    @nonobjc public func internalOnly() {}\n"
        "    func moduleOnly() {}\n"
        "}\n"
        "@objc public class Partial: NSObject { @objc public func seen() -> Int { return 7 }\n"
        "    public func plain() {} }\n"
        "@objc class Hidden: NSObject {}\n");
    put("Client.m",
        "#import \"Public API.h\"\n"
        "@interface Listener : NSObject <BRReader>\n@property BRState state;\n@end\n"
        "@implementation Listener\n- (void)started:(BRState)state { self.state = state; }\n@end\n"
        "int main(void) { @autoreleasepool {\n"
        "    BRStore *store = [BRStore new];\n"
        "    Listener *listener = [Listener new];\n"
        "    store.reader = listener;\n"
        "    [store begin];\n"
        "    if (listener.state != BRStateReady || BRStateReady != 3) return 1;\n"
        "    store.groups = @{@\"names\": @[@\"first\"]};\n"
        "    NSString *item = store.groups[@\"names\"].firstObject;\n"
        "    if (![item isEqualToString:@\"first\"]) return 2;\n"
        "    NSError *error = nil;\n"
        "    if (![store check:1 error:&error] || error) return 3;\n"
        "    if ([store check:-4 error:&error] || error.code != -4) return 4;\n"
        "    if ([Partial new].seen != 7) return 5;\n"
        "    __block NSString *result = nil;\n"
        "    dispatch_semaphore_t done = dispatch_semaphore_create(0);\n"
        "    [store fetch:item completionHandler:^(NSString *text, NSError *e) {\n"
        "        if (!e) result = text;\n"
        "        dispatch_semaphore_signal(done);\n"
        "    }];\n"
        "    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC))) return 6;\n"
        "    return [result isEqualToString:@\"first!\"] ? 0 : 7;\n"
        "} }\n");
#define API DRIVER, "-module-name", "Bridge", "-emit-objc-header-path", "Public API.h"
    RUN(0, API, SERIALIZE, "header.dia", "Store.swift", "Types.swift");
    quiet();
    EMPTY_DIA("header.dia");
    HAS("Public API.h", "BRIDGE_SWIFT_H");
    static const char *const absent[] = {"internalOnly", "moduleOnly", "plain", "Hidden"};
    for (size_t i = 0; i < 4; ++i) LACKS("Public API.h", absent[i]);
    struct stat st;
    mode_t mask = umask(0);
    umask(mask);
    CHECK(!stat("Public API.h", &st) && (st.st_mode & 0777) == (0666 & ~mask));
    static const char *const levels[] = {"-Onone", "-O"};
    for (size_t i = 0; i < 2; ++i) {
        RUN(0, "xcrun", "swiftc", "-swift-version", "6", "-parse-as-library", "-module-name", "Bridge", "-wmo",
            levels[i], "-c", "Store.swift", "Types.swift", "-o", "bridge.o");
        RUN(0, "xcrun", "clang", "-fmodules", "-fobjc-arc", "-Wall", "-Wextra", "-Werror", "-c",
            "Client.m", "-o", "client.o");
        RUN(0, "xcrun", "swiftc", "client.o", "bridge.o", "-o", "client");
        RUN(0, "./client");
    }

    /* The type checker can write it too, and an app also sees internal declarations. */
    char *before = read_file("Public API.h", NULL);
    put("Small.swift", "import Foundation\n"
        "@objc public class Small: NSObject { @objc public func size() -> Int { return 1 } }\n");
    RUN(0, TYPECHECK, "-emit-objc-header-path", "checked.h", "Small.swift");
    RUN(1, TYPECHECK, "-emit-object", "-o", "small.o", "Small.swift");
    HAS("checked.h", "@interface Small : NSObject");
    HAS("checked.h", "- (NSInteger)size");
    put("Imported.h", "#import <Foundation/Foundation.h>\n");
    put("App.swift", "@main struct App { static func main() {} }\n");
    RUN(0, DRIVER, "-emit-objc-header-path", "app.h", "Store.swift", "Types.swift", "App.swift");
    HAS("app.h", "@interface Hidden");
    HAS("app.h", "moduleOnly");
    LACKS("app.h", "plain");
    RUN(0, DRIVER, "-import-objc-header", "Imported.h", "-emit-objc-header-path", "app.h",
        "Store.swift", "Types.swift");
    HAS("app.h", "@interface Hidden");

    RUN(1, API, "-emit-module-path", "partial.rapidmod", SERIALIZE, "failed.dia", "Types.swift", "Broken.swift");
    check_report("error", "Broken.swift:2:", false);
    DIA("failed.dia", {ERROR, "Broken.swift", 2, 14, PARSE_ERROR, NULL});
    char *after = read_file("Public API.h", NULL);
    CHECK(!strcmp(before, after));
    free(before);
    free(after);
    ABSENT("partial.rapidmod");
}

static int remove_entry(const char *path, const struct stat *st, int kind, struct FTW *info) {
    (void)st; (void)kind; (void)info;
    return remove(path);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*test)(void); } groups[] = {
        {"diagnostics", diagnostics}, {"warnings", warnings}, {"flags", flags}, {"paths", paths},
        {"batch", batch}, {"cache", cache}, {"parity", parity}, {"header", header}
    };
    CHECK((argc == 2 || argc == 3) && realpath(argv[1], driver));
    char dir[] = "/tmp/driver-diag.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    open_reader();
    put("Valid.swift", "public func valid() -> Int { return 1 }\n");
    put("Broken.swift", "\nfunc broken( {");
    unsigned ran = 0;
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        if (argc == 3 && strcmp(argv[2], groups[i].name)) continue;
        groups[i].test();
        ++ran;
    }
    CHECK(!chdir("/") && !nftw(dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS));
    CHECK(!dlclose(reader.lib));
    CHECK(ran);
    puts("driver diagnostics tests passed");
    return 0;
}
