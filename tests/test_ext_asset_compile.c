/*
 * Resource compiler checks. Expectations come from the platform's own tools:
 * NSPropertyListSerialization and NSJSONSerialization (loaded at run time and
 * driven through the Objective-C runtime), `plutil -convert binary1` for exact
 * bytes, `plutil -lint`, and `xcstringstool compile` for string catalogs.
 *
 * Set ASSET_TEST_VERIFY=1 to also run xcstringstool on every catalog that this
 * file claims to be good or bad (one child process per catalog) and ten times as
 * many random documents. ASSET_TEST_TIMING=1 prints a line per group, and
 * ASSET_TEST_KEEP=1 keeps the temporary directory.
 */
#include "../tools/asset_compile.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* ---- harness ---------------------------------------------------------- */

static unsigned checks, failures;
enum { MAX_PRINTED = 200 };

__attribute__((format(printf, 4, 5)))
static bool check_at(const char *file, int line, bool ok, const char *format, ...) {
    ++checks;
    if (ok) return true;
    if (++failures <= MAX_PRINTED) {
        va_list args;
        va_start(args, format);
        fprintf(stderr, "%s:%d: ", file, line);
        vfprintf(stderr, format, args);
        fputc('\n', stderr);
        va_end(args);
    } else if (failures == MAX_PRINTED + 1) {
        fprintf(stderr, "further failures are only counted\n");
    }
    return false;
}
#define CHECK(expr) check_at(__FILE__, __LINE__, (expr), "%s", #expr)
#define CHECKF(expr, ...) check_at(__FILE__, __LINE__, (expr), __VA_ARGS__)
/* For table rows: blames the row, not the loop that walks the table. */
#define CHECK_ROW(line, expr, ...) check_at(__FILE__, (line), (expr), __VA_ARGS__)

static void die(const char *what) {
    fprintf(stderr, "asset_compile test cannot run: %s\n", what);
    exit(2);
}

typedef struct {
    char *p;
    size_t n, cap;
} Str;

static void put(Str *s, const void *data, size_t n) {
    if (s->n + n + 1 > s->cap) {
        s->cap = (s->n + n + 1) * 2;
        s->p = realloc(s->p, s->cap);
        if (!s->p) die("out of memory");
    }
    if (n) memcpy(s->p + s->n, data, n);
    s->n += n;
    s->p[s->n] = 0;
}
static void puts_(Str *s, const char *text) { put(s, text, strlen(text)); }
static void putc_(Str *s, int c) { char b = (char)c; put(s, &b, 1); }
__attribute__((format(printf, 2, 3)))
static void putf(Str *s, const char *format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= sizeof(text)) die("putf overflow");
    put(s, text, (size_t)n);
}
static void reset(Str *s) { s->n = 0; put(s, "", 0); }
static void drop(Str *s) { free(s->p); *s = (Str){0}; }
/* Catalog and XML literals below use ' for " to stay readable. */
static void put_quoted(Str *s, const char *text) {
    size_t start = s->n;
    puts_(s, text);
    for (size_t i = start; i < s->n; ++i) if (s->p[i] == '\'') s->p[i] = '"';
}

/* Printable, bounded form of arbitrary bytes for messages. */
static const char *show(const void *data, size_t n) {
    static char text[420];
    const uint8_t *b = data;
    size_t used = 0;
    for (size_t i = 0; i < n && used < sizeof(text) - 12; ++i) {
        if (b[i] >= 0x20 && b[i] < 0x7f) text[used++] = (char)b[i];
        else used += (size_t)snprintf(text + used, sizeof(text) - used, "\\x%02x", b[i]);
    }
    if (n > 100 && used >= sizeof(text) - 12) used += (size_t)snprintf(text + used, 8, "...");
    text[used] = 0;
    return text;
}

/* ---- reference decoder ------------------------------------------------ */

#define CF_FUNCTIONS(X) \
    X(CFGetTypeID) X(CFEqual) X(CFArrayGetTypeID) X(CFArrayGetCount) X(CFArrayGetValueAtIndex) \
    X(CFBooleanGetTypeID) X(CFBooleanGetValue) X(CFDataGetTypeID) X(CFDataGetLength) \
    X(CFDataGetBytePtr) X(CFDateGetTypeID) X(CFDateGetAbsoluteTime) X(CFDictionaryGetTypeID) \
    X(CFDictionaryGetCount) X(CFDictionaryGetKeysAndValues) X(CFDictionaryGetValueIfPresent) \
    X(CFNullGetTypeID) X(CFNumberGetTypeID) X(CFNumberIsFloatType) X(CFNumberGetValue) \
    X(CFNumberCompare) X(CFStringGetTypeID) X(CFStringGetLength) X(CFStringGetCharacters)

static struct {
    void *handle;
#define X(name) __typeof__(&name) name;
    CF_FUNCTIONS(X)
#undef X
    void *(*pool_push)(void);
    void (*pool_pop)(void *);
    void *(*get_class)(const char *);
    void *(*get_selector)(const char *);
    void *send;
    uint32_t (*uid_value)(CFTypeRef);
    CFTypeID (*uid_type)(void);
    void *plist_class, *json_class, *data_class;
    void *plist_selector, *json_selector, *data_selector;
} ref;

static void *symbol(const char *name) {
    void *p = dlsym(ref.handle, name);
    if (!p) p = dlsym(RTLD_DEFAULT, name);
    return p;
}

static void ref_open(void) {
    ref.handle = dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_NOW);
    if (!ref.handle) die("Foundation did not load");
#define X(name) *(void **)&ref.name = symbol(#name); if (!ref.name) die("missing " #name);
    CF_FUNCTIONS(X)
#undef X
    *(void **)&ref.pool_push = symbol("objc_autoreleasePoolPush");
    *(void **)&ref.pool_pop = symbol("objc_autoreleasePoolPop");
    *(void **)&ref.get_class = symbol("objc_getClass");
    *(void **)&ref.get_selector = symbol("sel_registerName");
    ref.send = symbol("objc_msgSend");
    *(void **)&ref.uid_value = symbol("_CFKeyedArchiverUIDGetValue");
    *(void **)&ref.uid_type = symbol("_CFKeyedArchiverUIDGetTypeID");
    if (!ref.pool_push || !ref.pool_pop || !ref.get_class || !ref.get_selector || !ref.send ||
        !ref.uid_value || !ref.uid_type) die("missing runtime symbol");
    ref.plist_class = ref.get_class("NSPropertyListSerialization");
    ref.json_class = ref.get_class("NSJSONSerialization");
    ref.data_class = ref.get_class("NSData");
    if (!ref.plist_class || !ref.json_class || !ref.data_class) die("missing Foundation class");
    ref.plist_selector = ref.get_selector("propertyListWithData:options:format:error:");
    ref.json_selector = ref.get_selector("JSONObjectWithData:options:error:");
    ref.data_selector = ref.get_selector("dataWithBytes:length:");
}

/* Every CFTypeRef below is autoreleased: callers hold a pool. */
static void *ref_data(const void *bytes, size_t n) {
    return ((void *(*)(void *, void *, const void *, unsigned long))ref.send)
        (ref.data_class, ref.data_selector, bytes, n);
}
static CFTypeRef ref_plist(const void *bytes, size_t n) {
    return ((CFTypeRef (*)(void *, void *, void *, unsigned long, void *, void *))ref.send)
        (ref.plist_class, ref.plist_selector, ref_data(bytes, n), 0, NULL, NULL);
}

static bool has_null(CFTypeRef v) {
    CFTypeID type = ref.CFGetTypeID(v);
    if (type == ref.CFNullGetTypeID()) return true;
    if (type == ref.CFArrayGetTypeID()) {
        for (CFIndex i = 0; i < ref.CFArrayGetCount(v); ++i)
            if (has_null(ref.CFArrayGetValueAtIndex(v, i))) return true;
    } else if (type == ref.CFDictionaryGetTypeID()) {
        CFIndex n = ref.CFDictionaryGetCount(v);
        const void **values = calloc((size_t)n + 1, sizeof(*values));
        if (!values) die("out of memory");
        ref.CFDictionaryGetKeysAndValues(v, NULL, values);
        bool found = false;
        for (CFIndex i = 0; i < n && !found; ++i) found = has_null(values[i]);
        free(values);
        return found;
    }
    return false;
}

/* Mutable containers + JSON5 is what plutil uses: the last duplicate wins. */
static CFTypeRef ref_json(const void *bytes, size_t n) {
    CFTypeRef v = ((CFTypeRef (*)(void *, void *, void *, unsigned long, void *))ref.send)
        (ref.json_class, ref.json_selector, ref_data(bytes, n), 1ul | 8ul, NULL);
    return v && !has_null(v) ? v : NULL;
}

/*
 * The platform parser leaks error objects for much of the input it rejects. So
 * a second copy of this program gives the verdicts, and this process, which must
 * itself be free of leaks, only decodes input known to be good.
 */
enum { REF_REJECTS = 0, REF_PLIST = 1, REF_JSON = 2 };
static int judge = -1;
static pid_t judge_pid;

static bool transfer(int fd, void *data, size_t n, bool sending) {
    for (char *p = data; n;) {
        ssize_t done = sending ? write(fd, p, n) : read(fd, p, n);
        if (done < 0 && errno == EINTR) continue;
        if (done <= 0) return false;
        p += done;
        n -= (size_t)done;
    }
    return true;
}

/* plutil's own order: binary, XML and text first, JSON only when they fail. */
static int judge_serve(void) {
    ref_open();
    char *data = NULL;
    for (uint64_t n; transfer(0, &n, sizeof(n), false);) {
        data = realloc(data, n + 1);
        if (!data || !transfer(0, data, n, false)) return 1;
        void *pool = ref.pool_push();
        uint8_t verdict = ref_plist(data, n) ? REF_PLIST : ref_json(data, n) ? REF_JSON : REF_REJECTS;
        ref.pool_pop(pool);
        if (!transfer(0, &verdict, 1, true)) return 1;
    }
    free(data);
    return 0;
}

static void judge_start(void) {
    char self[2048];
    uint32_t size = sizeof(self);
    int ends[2], on = 1;
    if (_NSGetExecutablePath(self, &size) || socketpair(AF_UNIX, SOCK_STREAM, 0, ends)) die("socketpair");
    judge_pid = fork();
    if (judge_pid < 0) die("fork");
    if (!judge_pid) {
        dup2(ends[1], 0);
        close(ends[0]);
        close(ends[1]);
        execl(self, self, "--judge", (char *)NULL);
        _exit(127);
    }
    close(ends[1]);
    judge = ends[0];
    fcntl(judge, F_SETFD, FD_CLOEXEC);
    setsockopt(judge, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
}

static void judge_stop(void) {
    int status = 0;
    close(judge);
    if (waitpid(judge_pid, &status, 0) != judge_pid || status) die("the reference process failed");
}

static CFTypeRef ref_any(const void *bytes, size_t n) {
    uint64_t size = n;
    uint8_t verdict = REF_REJECTS;
    if (!transfer(judge, &size, sizeof(size), true) || !transfer(judge, (void *)(uintptr_t)bytes, n, true) ||
        !transfer(judge, &verdict, 1, false)) die("the reference process ended early");
    return verdict == REF_PLIST ? ref_plist(bytes, n) : verdict == REF_JSON ? ref_json(bytes, n) : NULL;
}

static void describe(CFTypeRef v, char *out, size_t cap) {
    if (!v) { snprintf(out, cap, "nothing"); return; }
    CFTypeID type = ref.CFGetTypeID(v);
    if (type == ref.CFBooleanGetTypeID()) {
        snprintf(out, cap, "%s", ref.CFBooleanGetValue(v) ? "true" : "false");
    } else if (type == ref.CFNumberGetTypeID()) {
        double d = 0;
        int64_t i = 0;
        ref.CFNumberGetValue(v, kCFNumberDoubleType, &d);
        ref.CFNumberGetValue(v, kCFNumberSInt64Type, &i);
        if (ref.CFNumberIsFloatType(v)) snprintf(out, cap, "real %a", d);
        else snprintf(out, cap, "int %lld", (long long)i);
    } else if (type == ref.CFDateGetTypeID()) {
        snprintf(out, cap, "date %.17g", ref.CFDateGetAbsoluteTime(v));
    } else if (type == ref.CFDataGetTypeID()) {
        snprintf(out, cap, "data[%ld] %s", (long)ref.CFDataGetLength(v),
                 show(ref.CFDataGetBytePtr(v), (size_t)ref.CFDataGetLength(v)));
    } else if (type == ref.CFStringGetTypeID()) {
        CFIndex n = ref.CFStringGetLength(v), m = n < 60 ? n : 60;
        UniChar units[60];
        ref.CFStringGetCharacters(v, CFRangeMake(0, m), units);
        size_t used = (size_t)snprintf(out, cap, "string[%ld] \"", (long)n);
        for (CFIndex i = 0; i < m && used + 8 < cap; ++i)
            used += (size_t)snprintf(out + used, cap - used,
                                     units[i] >= 0x20 && units[i] < 0x7f ? "%c" : "\\u%04x", units[i]);
        snprintf(out + used, cap - used, "\"");
    } else if (type == ref.CFArrayGetTypeID()) {
        snprintf(out, cap, "array[%ld]", (long)ref.CFArrayGetCount(v));
    } else if (type == ref.CFDictionaryGetTypeID()) {
        snprintf(out, cap, "dict[%ld]", (long)ref.CFDictionaryGetCount(v));
    } else if (type == ref.uid_type()) {
        snprintf(out, cap, "uid %u", ref.uid_value(v));
    } else {
        snprintf(out, cap, "type %lu", (unsigned long)type);
    }
}

/* Strict: 1, 1.0 and true differ, reals compare by bits, strings by code unit. */
static bool same(CFTypeRef a, CFTypeRef b, char *why, size_t cap) {
    bool ok = a && b && ref.CFGetTypeID(a) == ref.CFGetTypeID(b);
    if (ok) {
        CFTypeID type = ref.CFGetTypeID(a);
        if (type == ref.CFNumberGetTypeID()) {
            ok = ref.CFNumberIsFloatType(a) == ref.CFNumberIsFloatType(b);
            if (ok && ref.CFNumberIsFloatType(a)) {
                double x = 0, y = 0;
                ref.CFNumberGetValue(a, kCFNumberDoubleType, &x);
                ref.CFNumberGetValue(b, kCFNumberDoubleType, &y);
                ok = !memcmp(&x, &y, sizeof(x)) || (x != x && y != y);
            } else if (ok) {
                ok = ref.CFNumberCompare(a, b, NULL) == kCFCompareEqualTo;
            }
        } else if (type == ref.CFDateGetTypeID()) {
            ok = ref.CFDateGetAbsoluteTime(a) == ref.CFDateGetAbsoluteTime(b);
        } else if (type == ref.uid_type()) {
            ok = ref.uid_value(a) == ref.uid_value(b);
        } else if (type == ref.CFArrayGetTypeID()) {
            CFIndex n = ref.CFArrayGetCount(a);
            ok = n == ref.CFArrayGetCount(b);
            for (CFIndex i = 0; ok && i < n; ++i) {
                if (same(ref.CFArrayGetValueAtIndex(a, i), ref.CFArrayGetValueAtIndex(b, i), why, cap)) continue;
                char inner[600];
                snprintf(inner, sizeof(inner), "%s", why);
                snprintf(why, cap, "[%ld]%s", (long)i, inner);
                return false;
            }
        } else if (type == ref.CFDictionaryGetTypeID()) {
            CFIndex n = ref.CFDictionaryGetCount(a);
            ok = n == ref.CFDictionaryGetCount(b);
            const void **keys = calloc((size_t)n * 2 + 1, sizeof(*keys));
            if (!keys) die("out of memory");
            ref.CFDictionaryGetKeysAndValues(a, keys, keys + n);
            for (CFIndex i = 0; i < n; ++i) {
                const void *other = NULL;
                if (ref.CFDictionaryGetValueIfPresent(b, keys[i], &other) &&
                    same(keys[n + i], other, why, cap)) continue;
                char inner[600], key[200];
                if (other) snprintf(inner, sizeof(inner), "%s", why);
                else snprintf(inner, sizeof(inner), ": key only on one side");
                describe(keys[i], key, sizeof(key));
                snprintf(why, cap, "{%s}%s", key, inner);
                free(keys);
                return false;
            }
            free(keys);
        } else {
            ok = ref.CFEqual(a, b);
        }
    }
    if (!ok) {
        char x[260], y[260];
        describe(a, x, sizeof(x));
        describe(b, y, sizeof(y));
        snprintf(why, cap, ": got %s, reference has %s", x, y);
    }
    return ok;
}

/* ---- files ------------------------------------------------------------ */

static char root[1024];

__attribute__((format(printf, 1, 2)))
static const char *at(const char *format, ...) {
    static char ring[8][1400];
    static unsigned next;
    char *path = ring[next++ % 8];
    int n = snprintf(path, sizeof(ring[0]), "%s/", root);
    va_list args;
    va_start(args, format);
    vsnprintf(path + n, sizeof(ring[0]) - (size_t)n, format, args);
    va_end(args);
    return path;
}

static void write_file(const char *path, const void *data, size_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t done = 0;
    while (fd >= 0 && done < n) {
        ssize_t w = write(fd, (const char *)data + done, n - done);
        if (w <= 0) break;
        done += (size_t)w;
    }
    if (fd < 0 || done != n || close(fd)) die(path);
}
static void write_text(const char *path, const char *text) { write_file(path, text, strlen(text)); }

static bool read_file(const char *path, Str *out) {
    reset(out);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return false; }
    char block[16384];
    ssize_t n;
    while ((n = read(fd, block, sizeof(block))) > 0) put(out, block, (size_t)n);
    close(fd);
    return n == 0;
}

static void make_dir(const char *path) {
    if (mkdir(path, 0755) && errno != EEXIST) die(path);
}

static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path);
        for (struct dirent *e; dir && (e = readdir(dir));) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char child[2048];
            snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
            remove_tree(child);
        }
        if (dir) closedir(dir);
        rmdir(path);
    } else {
        unlink(path);
    }
}

/* Every non-directory below a root, as sorted relative paths. */
typedef struct {
    char **items;
    size_t count, cap;
} Paths;

static int path_order(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static void walk(const char *base, const char *relative, Paths *out) {
    char path[2048];
    snprintf(path, sizeof(path), "%s/%s", base, relative);
    DIR *dir = opendir(path);
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[1024], full[2100];
        snprintf(child, sizeof(child), "%s%s%s", relative, *relative ? "/" : "", e->d_name);
        snprintf(full, sizeof(full), "%s/%s", base, child);
        struct stat st;
        if (lstat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) { walk(base, child, out); continue; }
        if (out->count == out->cap) {
            out->cap = out->cap * 2 + 16;
            out->items = realloc(out->items, out->cap * sizeof(*out->items));
            if (!out->items) die("out of memory");
        }
        out->items[out->count++] = strdup(child);
    }
    if (dir) closedir(dir);
}
static Paths list_files(const char *base) {
    Paths out = {0};
    walk(base, "", &out);
    if (out.count) qsort(out.items, out.count, sizeof(*out.items), path_order);
    return out;
}
static void free_paths(Paths *paths) {
    for (size_t i = 0; i < paths->count; ++i) free(paths->items[i]);
    free(paths->items);
    *paths = (Paths){0};
}

__attribute__((format(printf, 1, 2)))
static int shell(const char *format, ...) {
    char command[4096];
    va_list args;
    va_start(args, format);
    vsnprintf(command, sizeof(command), format, args);
    va_end(args);
    int status = system(command);
    return status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* ---- the compiler under test, with its contract checked on every call -- */

enum { JUNK = 0xA5 };

static bool zeroed(const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; ++i) if (b[i]) return false;
    return true;
}

static void check_error(int line, const char *name, const AcError *err) {
    CHECK_ROW(line, err->status > AC_OK && err->status <= AC_ERR_MEMORY, "%s: status %d", name, (int)err->status);
    const char *end = memchr(err->message, 0, sizeof(err->message));
    CHECK_ROW(line, end && end != err->message, "%s: message empty or not terminated", name);
    CHECK_ROW(line, (err->line == 0) == (err->column == 0), "%s: position %u:%u", name, err->line, err->column);
}

/* The input is copied to a buffer of its exact size so overreads are caught. */
static bool compile(int line, const char *name, const void *data, size_t n, AcInputFormat format,
                    AcBuffer *out, AcError *err) {
    uint8_t *exact = malloc(n ? n : 1);
    if (!exact) die("out of memory");
    if (n) memcpy(exact, data, n);
    memset(out, JUNK, sizeof(*out));
    memset(err, JUNK, sizeof(*err));
    bool ok = ac_plist_compile(exact, n, format, out, err);
    free(exact);
    if (ok) {
        CHECK_ROW(line, out->data && out->size >= 42 && !memcmp(out->data, "bplist00", 8),
                  "%s: accepted but no bplist00 output", name);
    } else {
        check_error(line, name, err);
        CHECK_ROW(line, zeroed(out, sizeof(*out)), "%s: output not zeroed on failure", name);
    }
    return ok;
}

/* ---- byte comparison, batched into few plutil processes ---------------- */

typedef struct {
    int line;
    char name[96];
    bool bytes;     /* false: lint only */
} Case;
static Case *cases;
static size_t case_count, case_cap;

static void batch_add(int line, const char *name, const void *in, size_t n, const AcBuffer *ours) {
    if (case_count == case_cap) {
        case_cap = case_cap * 2 + 256;
        cases = realloc(cases, case_cap * sizeof(*cases));
        if (!cases) die("out of memory");
    }
    Case *c = &cases[case_count];
    *c = (Case){.line = line, .bytes = in != NULL};
    snprintf(c->name, sizeof(c->name), "%s", name);
    if (in) write_file(at("batch/%05zu.in", case_count), in, n);
    write_file(at("batch/%05zu.out", case_count), ours->data, ours->size);
    ++case_count;
}

static void batch_run(void) {
    CHECKF(shell("cd '%s/batch' && plutil -convert binary1 -e ref -- *.in >convert.log 2>&1", root) == 0,
           "plutil refused an input that was accepted here");
    CHECKF(shell("cd '%s/batch' && plutil -lint -s -- *.out >lint.log 2>&1", root) == 0,
           "plutil -lint refused some output");
    Str ours = {0}, theirs = {0};
    if (read_file(at("batch/convert.log"), &ours) && ours.n) fprintf(stderr, "%.2000s", ours.p);
    if (read_file(at("batch/lint.log"), &ours) && ours.n) fprintf(stderr, "%.2000s", ours.p);
    for (size_t i = 0; i < case_count; ++i) {
        const Case *c = &cases[i];
        if (!c->bytes) continue;
        bool have = read_file(at("batch/%05zu.out", i), &ours) && read_file(at("batch/%05zu.ref", i), &theirs);
        if (!CHECK_ROW(c->line, have, "%s: plutil produced nothing", c->name)) continue;
        size_t d = 0;
        while (d < ours.n && d < theirs.n && ours.p[d] == theirs.p[d]) ++d;
        CHECK_ROW(c->line, ours.n == theirs.n && d == ours.n,
                  "%s: bytes differ from plutil at %zu (sizes %zu and %zu)", c->name, d, ours.n, theirs.n);
    }
    drop(&ours);
    drop(&theirs);
    free(cases);
    cases = NULL;
    case_count = case_cap = 0;
}

/* ---- differential check ------------------------------------------------ */

enum { REJECT = 0, ACCEPT = 1, ANY = 2, NO_BYTES = 4 };

/*
 * Compile `data` and hold the result against the reference: same verdict, same
 * decoded value and, through the batch, the same bytes. `expect` states what the
 * reference is known to do, which also catches a broken oracle.
 */
static bool differ(int line, const char *name, const void *data, size_t n, AcInputFormat format, int expect) {
    void *pool = ref.pool_push();
    CFTypeRef want = ref_any(data, n);
    int verdict = expect & 3;
    if (verdict != ANY)
        CHECK_ROW(line, (want != NULL) == (verdict == ACCEPT), "%s: the reference %s this: %s", name,
                  want ? "accepts" : "rejects", show(data, n));
    AcBuffer out, again;
    AcError err;
    bool ok = compile(line, name, data, n, AC_INPUT_AUTO, &out, &err);
    CHECK_ROW(line, ok == (want != NULL), "%s: %s, unlike the reference (%s): %s", name,
              ok ? "accepted" : "rejected", ok ? "" : err.message, show(data, n));
    if (ok && want) {
        char why[900] = "";
        CFTypeRef got = ref_plist(out.data, out.size);
        CHECK_ROW(line, same(got, want, why, sizeof(why)), "%s%s: %s", name, why, show(data, n));
        if (!(expect & NO_BYTES)) batch_add(line, name, data, n, &out);
    }
    if (format != AC_INPUT_AUTO) {
        bool ok2 = compile(line, name, data, n, format, &again, &err);
        CHECK_ROW(line, ok2 == ok, "%s: explicit format disagrees with detection: %s", name, show(data, n));
        if (ok && ok2)
            CHECK_ROW(line, again.size == out.size && !memcmp(again.data, out.data, out.size),
                      "%s: explicit format changes the bytes", name);
        if (ok2) ac_buffer_free(&again);
    }
    if (ok) ac_buffer_free(&out);
    ref.pool_pop(pool);
    return ok;
}

typedef struct {
    int line;
    int expect;
    const char *text;
    size_t size;
} Row;
#define OK(literal) {__LINE__, ACCEPT, literal, sizeof(literal) - 1}
#define NO(literal) {__LINE__, REJECT, literal, sizeof(literal) - 1}

/* Runs each row inside prefix + row + suffix. */
static void run_rows(const char *name, const Row *rows, size_t count, AcInputFormat format,
                     const char *prefix, const char *suffix) {
    Str doc = {0};
    for (size_t i = 0; i < count; ++i) {
        reset(&doc);
        puts_(&doc, prefix);
        put(&doc, rows[i].text, rows[i].size);
        puts_(&doc, suffix);
        differ(rows[i].line, name, doc.p, doc.n, format, rows[i].expect);
    }
    drop(&doc);
}
#define RUN(name, rows, format, prefix, suffix) run_rows(name, rows, COUNT(rows), format, prefix, suffix)

/* ---- XML -------------------------------------------------------------- */

#define XML_HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" \
    "<!DOCTYPE plist PUBLIC \"-//X//DTD PLIST 1.0//EN\" \"http://example.invalid/p.dtd\">\n" \
    "<plist version=\"1.0\">\n"

static const char info_plist[] = XML_HEAD
    "<dict>\n"
    "\t<key>CFBundleIdentifier</key>\n\t<string>com.example.demo</string>\n"
    "\t<key>CFBundleName</key>\n\t<string>Caf\xc3\xa9 &amp; \xf0\x9f\x8d\xb0</string>\n"
    "\t<key>CFBundleVersion</key>\n\t<string>42</string>\n"
    "\t<key>LSRequiresIPhoneOS</key>\n\t<true/>\n"
    "\t<key>UIRequiresFullScreen</key>\n\t<false/>\n"
    "\t<key>UIDeviceFamily</key>\n\t<array>\n\t\t<integer>1</integer>\n\t\t<integer>2</integer>\n\t</array>\n"
    "\t<key>CFBundleDocumentTypes</key>\n\t<array>\n"
    "\t\t<dict><key>CFBundleTypeName</key><string>One</string><key>LSItemContentTypes</key>"
    "<array><string>public.text</string></array></dict>\n"
    "\t\t<dict><key>CFBundleTypeName</key><string>Two</string><key>LSItemContentTypes</key>"
    "<array><string>public.data</string></array></dict>\n\t</array>\n"
    "\t<key>UILaunchScreen</key>\n\t<dict/>\n"
    "\t<key>Ratio</key><real>0.75</real><key>Big</key><integer>-9000000000</integer>\n"
    "\t<key>When</key><date>2024-02-29T12:34:56Z</date>\n"
    "\t<key>Blob</key>\n\t<data>\n\tAAECAwQFBgcICQoLDA0ODw==\n\t</data>\n"
    "</dict>\n</plist>\n";

static void check_xml(void) {
    static const Row documents[] = {
        /* Half a surrogate pair is an error only up to the end of the root element. */
        OK("\xff\xfe<\0t\0r\0u\0e\0/\0>\0\x3d\xd8"), NO("\xff\xfe<\0a\0>\0\x3d\xd8<\0/\0a\0>\0"),
        OK("<plist><true/></plist>"), OK("<true/>"), OK("<dict><key>a</key><true/></dict>"),
        OK("<key>a</key>"), OK("<plist>\n<!-- c --><?pi x?><false/> <!-- d -->\n</plist>"),
        OK("<!-- a -- b --><true/>"), OK("<!DOCTYPE plist><!DOCTYPE plist><true/>"),
        OK("<?xml version=\"1.0\"?><?xml version=\"1.0\"?><true/>"), OK("  \n<?xml version=\"1.0\"?><true/>"),
        OK("<plist><true/></plist>junk"), OK("<true/><false/>"), OK("<true/>\0\xff"),
        OK("<plist foo='1' bar><true/></plist>"), OK("<plist><true/></plist \n>"),
        OK("<array><plist><true/></plist></array>"), OK("<?\?><true/>"),
        OK("<array><!----><true/></array>"), OK("\xef\xbb\xbf<true/>"),
        OK("<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><string>\xe9</string>"),
        OK("<?xml version=\"1.0\" encoding='latin1'?><string>\xe9</string>"),
        OK("<?xml version=\"1.0\" encoding='windows-1252x'?><string>\xe9\x93</string>"),
        OK("<?xml version=\"1.0\" encoding='cp28591-8'?><string>\xe9\x93</string>"),
        OK("<?xml version=\"1.0\" encoding=\"us-ascii\"?><string>a</string>"),
        OK("\xff\xfe<\0t\0r\0u\0e\0/\0>\0"), OK("\xfe\xff\0<\0t\0r\0u\0e\0/\0>"),
        NO(""), NO("<"), NO("<x"), NO("<x>"), NO("<plist/>"), NO("<plist></plist>"), NO("<plist> \n</plist>"),
        NO("<plist><true/><true/></plist>"), NO("<plist><true/>junk</plist>"), NO("<plist>junk<true/></plist>"),
        NO("<plist><true/>"), NO("<plist><true/></plis>"), NO("junk<true/>"), NO("<PLIST><true/></PLIST>"),
        NO("<!----><true/>"), NO("<!---><true/>"), NO("<!-- <true/>"), NO("<!- x -><true/>"),
        NO("<!doctype plist><true/>"), NO("<!DOCTYPE plist []><true/>"),
        NO("<!DOCTYPE plist [<!ENTITY e \"x\">]><string>&e;</string>"),
        NO("<!DOCTYPE plist SYSTEM \"a>b\"><true/>"), NO("<?pi <true/>"), NO("<?xml version=\"1.0\"?>"),
        NO("<?xml version=\"1.0\"><true/>"), NO("\xef\xbb\xbf"), NO("\xff\xfe"), NO("\xc2\xa0<true/>"),
        NO("<?xml version=\"1.0\" encoding=\"bogus\"?><true/>"),
        NO("<?xml version=\"1.0\" encoding=\"UTF-16\"?><true/>"), NO("\v<true/>"),
    };
    static const Row values[] = {
        OK("<string/>"), OK("<string></string>"), OK("<string  />"), OK("<string> a\t\r\n b </string>"),
        OK("<string foo=\"bar\">a</string>"), OK("<string foo=\"a>b\">a</string>"), OK("<string / >a</string>"),
        OK("<string>a</string \n>"), OK("<string>a > b ]]></string>"),
        OK("<string>\xc3\xa9\xe6\x97\xa5\xf0\x9f\x98\x80</string>"), OK("<string>e\xcc\x81</string>"),
        OK("<string>\x01\x7f\0</string>"), OK("<string>\xef\xbb\xbf" "a</string>"),
        OK("<string>\xef\xbb\xbf\xef\xbb\xbf" "a</string>"), OK("<string>a\xef\xbb\xbf</string>"),
        OK("<string>&#xFEFF;a</string>"), OK("<string><![CDATA[a<b>&amp;]]></string>"),
        OK("<string>x<![CDATA[y]]>z<![CDATA[]]></string>"), OK("<string><![CDATA[a]]]]><![CDATA[>b]]></string>"),
        OK("<dict/>"), OK("<dict></dict>"), OK("<dict a='1'> <!-- c --> </dict>"),
        OK("<dict><key/><true/></dict>"), OK("<dict><key>a&amp;b</key><true/></dict>"),
        OK("<dict><key><![CDATA[k&]]></key><true/></dict>"), OK("<dict><key>a</key><key>b</key></dict>"),
        OK("<dict><key>a</key><string>1</string><key>a</key><string>2</string></dict>"),
        OK("<dict><key>a</key><integer>1</integer><key>b</key><true/><key>a</key><string>2</string></dict>"),
        OK("<dict><key>\xc3\xa9</key><integer>1</integer><key>e\xcc\x81</key><integer>2</integer></dict>"),
        OK("<array/>"), OK("<array></array>"), OK("<array><array/><dict/><array/><dict/></array>"),
        OK("<array><key>a</key><string>a</string></array>"), OK("<true></true>"), OK("<true />"), OK("<false x='1'/>"),
        OK("<dict><key>CF$UID</key><integer>1</integer></dict>"),
        OK("<dict><key>CF$UID</key><integer>256</integer></dict>"),
        OK("<dict><key>CF$UID</key><integer>65536</integer></dict>"),
        OK("<dict><key>CF$UID</key><integer>4294967296</integer></dict>"),
        OK("<dict><key>CF$UID</key><integer>-1</integer></dict>"),
        OK("<dict><key>CF$UID</key><real>5.7</real></dict>"), OK("<dict><key>CF$UID</key><string>1</string></dict>"),
        OK("<dict><key>CF$UID</key><true/></dict>"),
        OK("<dict><key>CF$UID</key><integer>1</integer><key>b</key><true/></dict>"),
        OK("<dict><key>CF$UID</key><integer>1</integer><key>CF$UID</key><integer>2</integer></dict>"),
        NO("<string>a"), NO("<string>a</str>"), NO("<string>a</strings>"), NO("<string>a</ string>"),
        NO("<string>a</string x>"), NO("<string/ >"), NO("< string>a</string>"), NO("<>"), NO("<String>a</String>"),
        NO("<string>a<b>c</b></string>"), NO("<string>a<!-- c --></string>"), NO("<string>a<?p?></string>"),
        NO("<string><![CDATA[a]]</string>"), NO("<string><![cdata[a]]></string>"), NO("<string>a & b</string>"),
        NO("<string>\xff</string>"), NO("<string>\xc0\x80</string>"), NO("<string>\xed\xa0\xbd\xed\xb8\x80</string>"),
        NO("<string>\xf4\x90\x80\x80</string>"), NO("<string>\xe2\x82</string>"),
        NO("<dict><key>a</key></dict>"), NO("<dict><string>a</string><true/></dict>"),
        NO("<dict><key>a</key><true/><true/></dict>"), NO("<dict>x<key>a</key><true/></dict>"),
        NO("<dict><key>a</key>x<true/></dict>"), NO("<dict><key>a</key><true/>"),
        NO("<dict><key>a</key><true/></array>"), NO("<array><true/>,<true/></array>"), NO("<array><true/></dict>"),
        NO("<array><true/>"), NO("<true>x</true>"), NO("<true> </true>"), NO("<true>"), NO("<True/>"), NO("<yes/>"),
        NO("<null/>"), NO("<int>1</int>"), NO("<float>1</float>"), NO("<set/>"), NO("<integer/>"), NO("<real/>"),
        NO("<date/>"), NO("<data/>"),
        /* The one lone byte that every reader takes, as U+FFFD. */
        OK("<string>ab\xa9</string>"), OK("<string>\xa9 2026</string>"), OK("<dict><key>\xa9</key><true/></dict>"),
        NO("<string>\xa8</string>"), NO("<string>\xaa</string>"), NO("<string>\xa9\xff</string>"),
        /* Between elements the search for the end of an instruction starts at its question mark. */
        OK("<array><?></array>"), OK("<array><?a?></array>"), OK("<array><?" "?></array>"), NO("<array><?>pi x?></array>"),
    };
    static const Row encodings[] = {
        OK("UTF-8"), OK("utf-8"), OK("UTF/8"), OK("UTF-8."), OK("utf_8"), OK("us-ascii"), OK("latin1"), OK("iso-8859-1"),
        OK("windows-1252"), OK("windows-1252-8"), OK("Windows- 01252x"), OK("cp1252_1"), OK("windows-28591"), OK("cp1361"),
        OK("cp1208"), OK("windows 28592"), NO("cp_1252x"), NO("cp"), NO("windows-"), NO("windows-1200"), NO("windows-28590"),
        NO("windows 1361"), NO("windows-12528"), NO("iso-8859-99"), NO("utf-80"), NO("bogus"),
    };
    static const Row entities[] = {
        OK("&lt;&gt;&amp;&quot;&apos;"), OK("&#65;&#x41;&#x1F600;&#128512;"), OK("&#0;"), OK("&#x0;"), OK("&#1;"),
        OK("&#;"), OK("&#x;"), OK("&#xFFFE;&#xFFFF;&#x10FFFF;"), OK("&#00000065;"), OK("&#x00000041;"),
        OK("&amp;amp;"), OK("&#38;lt;"), OK("&#13;&#10;"),
        NO("&nbsp;"), NO("&LT;"), NO("&#X41;"), NO("&#xD83D;"), NO("&#xD83D;&#xDE00;"), NO("&#xDFFF;"),
        NO("&#x110000;"), NO("&#xFFFFFFFF;"), NO("&#x100000041;"), NO("&#4294967361;"), NO("&#000000065;"),
        NO("&#6 5;"), NO("&#65"), NO("&amp"), NO("&;"), NO("&"), NO("&#6a;"), NO("&#x4g;"), NO("&#-65;"), NO("&amp ;"),
    };
    static const Row integers[] = {
        OK("0"), OK("1"), OK("127"), OK("128"), OK("255"), OK("256"), OK("65535"), OK("65536"), OK("2147483648"),
        OK("4294967295"), OK("4294967296"), OK("9223372036854775807"), OK("9223372036854775808"),
        OK("18446744073709551615"), OK("-1"), OK("-128"), OK("-32769"), OK("-2147483649"),
        OK("-9223372036854775808"), OK("+1"), OK("- 1"), OK("-0"), OK("\t5"), OK("\n 5"), OK("0005"), OK("010"),
        OK("0x10"), OK("0XfF"), OK("-0x10"), OK("0xFFFFFFFFFFFFFFFF"), OK("-0x8000000000000000"),
        OK("\xe2\x80\x83" "5"),
        NO("18446744073709551616"), NO("-9223372036854775809"), NO("0x10000000000000000"),
        NO("-0x8000000000000001"), NO("170141183460469231731687303715884105728"), NO(""), NO(" "), NO("+"), NO("-"),
        NO("--1"), NO("+-1"), NO("5 "), NO("5\n"), NO("5 5"), NO("0x"), NO("0xg"), NO("1.0"), NO("1e3"), NO("1a"),
        OK("\x80" "5"), OK("\x85" "5"), OK("\xa0" "5"), NO("\xa1" "5"), NO("5\x85"), NO("1,000"), NO("1\0"), NO("&#53;"), NO("<![CDATA[5]]>"), NO("5<!-- c -->"), NO("\xc2\xa0" "5"),
    };
    static const Row reals[] = {
        OK("0"), OK("1"), OK("1.5"), OK("-1.5"), OK("+1.5"), OK("-0"), OK("-0.0"), OK(".5"), OK("5."), OK("1.e5"),
        OK("1e3"), OK("1E+3"), OK("1e-3"), OK("0.1"), OK("0.30000000000000004"), OK("1.5e400"), OK("-1e400"),
        OK("1e-400"), OK("4.9e-324"), OK("2.2250738585072011e-308"), OK("1.7976931348623157e308"),
        OK("1.7976931348623159e308"), OK("9007199254740993"), OK("123456789012345678901234567890"),
        OK("inf"), OK("-inf"), OK("+Infinity"), OK("INFINITY"), OK("nan"), OK("NaN"), OK(" 1.5"), OK("\xc2\xa0" "1.5"),
        OK("1&#46;5"), OK("1<![CDATA[.5]]>"), OK("36028797018963967"), OK("36028797018963968"),
        NO(""), NO(" "), NO("."), NO("1e"), NO("e5"), NO("1.5 "), NO("1.5x"), NO("1,5"), NO("1..5"), NO("0x10"),
        NO("0x1p3"), NO("--1"), NO("- 1.5"), NO("+nan"), NO("-nan"), NO("nan(1)"), NO(" inf"), NO("inf "), NO("infinit"),
    };
    static const Row dates[] = {
        OK("2020-01-01T00:00:00Z"), OK("2001-01-01T00:00:00Z"), OK("1970-01-01T00:00:00Z"),
        OK("2020-02-29T00:00:00Z"), OK("2019-02-29T00:00:00Z"), OK("2020-02-30T00:00:00Z"),
        OK("2020-13-01T00:00:00Z"), OK("2020-00-01T00:00:00Z"), OK("2020-01-00T00:00:00Z"),
        OK("2020-99-01T00:00:00Z"), OK("2020-01-01T24:00:00Z"), OK("2020-01-01T99:99:99Z"),
        OK("1900-02-29T00:00:00Z"), OK("2000-02-29T00:00:00Z"), OK("1582-10-10T00:00:00Z"),
        OK("0000-01-01T00:00:00Z"), OK("0001-01-01T00:00:00Z"), OK("-2020-01-01T00:00:00Z"),
        OK("-1-01-01T00:00:00Z"), OK("99999-12-31T23:59:59Z"), OK("1999-12-31T23:59:59Z"),
        NO(""), NO("x"), NO("2020-01-01"), NO("2020-1-1T0:0:0Z"), NO("2020-01-01T00:00:00"),
        NO("2020-01-01 00:00:00Z"), NO("2020-01-01T00:00:00z"), NO("2020-01-01T00:00:00.5Z"),
        NO("2020-01-01T00:00:00+00:00"), NO(" 2020-01-01T00:00:00Z"), NO("2020-01-01T00:00:00Z\n"),
        NO("+2020-01-01T00:00:00Z"), NO("2020-001-01T00:00:00Z"), NO("2020-1a-01T00:00:00Z"),
    };
    static const Row datas[] = {
        OK(""), OK("AAAA"), OK("AAEC"), OK("AAE="), OK("AA=="), OK("AA"), OK("AAE"), OK("AAAAA"), OK("AA="),
        OK("AA==="), OK("===="), OK("A==="), OK("AA==AAAA"), OK("A A\nA\tA"), OK("AA*A"), OK("AA-_"), OK("!!!!"),
        OK("AAEC junk"), OK("/+/+"), OK("AA\0AA"), OK("AAAA===="), OK("=AAAA"), OK("AA= ="), OK("AA=*="),
        OK("Zm9vYmFyZm9vYmFyZm9vYmFy"), OK("AA&#65;A"),
        NO("AA\xc3\xa9" "AA"), NO("AA<b/>AA"), NO("<![CDATA[AAAA]]>"), NO("AAAA<!-- x -->"),
    };
    differ(__LINE__, "Info.plist", info_plist, sizeof(info_plist) - 1, AC_INPUT_XML, ACCEPT);
    for (size_t i = 0; i < COUNT(documents); ++i) {
        const Row *r = &documents[i];
        differ(r->line, "xml document", r->text, r->size, AC_INPUT_XML, r->expect);
    }
    RUN("xml encoding", encodings, AC_INPUT_XML, "<?xml version=\"1.0\" encoding=\"", "\"?><true/>");
    RUN("xml value", values, AC_INPUT_XML, "<plist>", "</plist>");
    RUN("xml bare value", values, AC_INPUT_XML, XML_HEAD "<array>\n<true/>", "\n</array>\n</plist>\n");
    RUN("xml entity", entities, AC_INPUT_XML, "<string>[", "]</string>");
    RUN("xml entity in key", entities, AC_INPUT_XML, "<dict><key>", "</key><true/></dict>");
    RUN("xml integer", integers, AC_INPUT_XML, "<integer>", "</integer>");
    RUN("xml real", reals, AC_INPUT_XML, "<array><real>", "</real></array>");
    RUN("xml date", dates, AC_INPUT_XML, "<date>", "</date>");
    RUN("xml data", datas, AC_INPUT_XML, "<data>", "</data>");
}

/* ---- old-style text and .strings --------------------------------------- */

static const char strings_table[] =
    "/* Greeting */\n\"hello\" = \"Hello, \\\"%@\\\"\\n\";\n"
    "// line comment\n\"caf\\U00e9\" = \"\xe6\x97\xa5\xe6\x9c\xac \\UD83D\\UDE00\";\n"
    "bare_key.1 = bare/value-2;\n'single' = 'it\\'s';\n\"shorthand\";\n"
    "\"octal\" = \"\\101\\200\";\n\"nested\" = {a = (b, \"c d\", <00ff>); e = {};};\n\"last\" = \"\";\n";

static void check_text(void) {
    static const Row rows[] = {
        OK("  \n"), OK("// c"), OK("/* c"), OK("/**/"), OK("/***/"), OK("/"), OK("{}"), OK("()"), OK("<>"), OK("a"),
        OK("\"x\" // c"), OK("\"a\"=\"b\";"), OK("\"a\"=\"b\";/* c"), OK("\"a\"/*x*/=/*y*/\"b\"/*z*/;"), OK("a;"),
        OK("a; b = c;"), OK("\"a\"=\"b\";#c"), OK("\"a\"=\"b\"; }"), OK("\"a\"=\"b\";;\"c\"=\"d\";"),
        OK("\"a\"=\"b\"; + c = d;"), OK("\"a\"=\"b\";\"unterminated"), OK("\"a\"=\"b\";\xc2\xa0\"c\"=\"d\";"),
        OK("\"a\"=\"b\"; // c\r\"c\"=\"d\";"), OK("\"a\"=\"b\"; // c\xe2\x80\xa8\"c\"=\"d\";"),
        OK("\"a\"=\"b\";\xe2\x80\xa9\"c\"=\"d\";"), OK("a//b = c;"), OK("a = x//y;"), OK("a = http://x;"), OK("(')//"), OK("(')//\\a"), OK("(')//\\\\"), NO("(')//\\"), NO("(b,\")/*\\"),
        OK("com.a.b-c_d/e:f$g = h.i-j;"), OK("- = -;"), OK("a = 1; b = 1.5; c = YES; d = -1;"), OK("a = {b = c;};"),
        OK("{a = b; c = d;}// c"), OK("{a;}"), OK("a = (b,c,);"), OK("( a , \"b c\" , (d) , {e=f;} , <00> )"),
        OK("a = <0F BD\n77>;"), OK("a = < >;"), OK("\"\"=\"\";"), OK("\"a\"=\"1\";\"a\"=\"2\";"), OK("a=1;b=2;a=3;"),
        OK("a=2;a;"), OK("{a=1;a=(2);}"), OK("\"\xc3\xa9\"=1;\"e\xcc\x81\"=2;"), OK("'a\"b'='c';"),
        OK("\"a\r\nb\"=\"c\td\";"), OK("\"a\0b\"=c;"), OK("\"\xef\xbb\xbf" "a\"=b;"), OK("\xef\xbb\xbf\"a\"=\"b\";"),
        OK("\xff\xfe\"\0a\0\"\0=\0\"\0\xe9\0\"\0;\0"), OK("\xfe\xff\0\"\0a\0\"\0=\0\"\0b\0\"\0;"),
        OK("\xff\xfe\"\0a\0\"\0=\0\"\0\x3d\xd8\"\0;\0"), OK("\xff\xfe\0\0a\0\0\0;\0\0\0"), OK("bplist00"),
        OK("bplist00 = a;"), OK("\"x\""), OK("5"), OK("true"), OK("null"), OK("(1)"),
        NO(""), NO(";"), NO("{"), NO("("), NO("<"), NO("}"), NO(")"), NO("\"a\"=\"b\""), NO("\"a\"=\"b\";\"c\"=\"d\""),
        NO("\"a\"=\"b\"/*"), NO("\"a\" \"b\""), NO("a b"), NO("a = ;"), NO("= b;"), NO("a = b"), NO("a b;"),
        NO("\"a\"=\"b\"; junk"), NO("\"a\"=\"b\" \"c\"=\"d\";"), NO("/* a /* b */ */"), NO("# c\n\"a\"=\"b\";"),
        NO("{a = b}"), NO("{a = b; c = d}"), NO("{a}"), NO("{;}"), NO("{a = b;"), NO("{a = b;};"), NO("{a = b;} x"),
        NO("(a) x"), NO("a = (b c);"), NO("a = (,);"), NO("a = (b,,c);"), NO("a = (b;c);"), NO("(a"), NO("a = <0>;"),
        NO("a = <0 f>;"), NO("a = <0g>;"), NO("a = <00;"), NO("<*I1>"), NO("(<*BY>)"), NO("(@\"a\")"),
        NO("${X} = y;"), NO("a=1 2;"), NO("a\\ = b;"), NO("a=\"b\"c;"), NO("\"a\"=\"b\"\"c\";"), NO("\"a"), NO("'a\"=c;"),
        NO("\"a\"=\"b\\\";"), NO("\"a\"=\"\\"), NO("\"\xe9\"=\"b\";"), NO("/* \xff */ \"a\"=\"b\";"), NO("\xef\xbb\xbf"),
        OK("\"a\"=\"\xa9 2026\";"), OK("\"\xa9\"=\"\xc3\xa9\xa9\";"), NO("\"a\"=\"\xa8\";"), NO("{\xc3\xa9=1;}"), NO("a = b,"), NO("\"a\":\"b\""),
    };
    static const Row escapes[] = {
        OK("\\a\\b\\f\\n\\r\\t\\v"), OK("\\\"\\'\\\\\\/\\?"), OK("\\e\\x41\\z\\N\\ "), OK("\\\n"), OK("\\u0041"),
        OK("\\U0041"), OK("\\U00e9\\U00E9"), OK("\\U41"), OK("\\U00411"), OK("\\U0001F600"), OK("\\UD83D\\UDE00"),
        OK("\\Ud83d"), OK("\\Ude00x"), OK("\\U0000"), OK("\\Uffff"), OK("\\U4g"), OK("\\0"), OK("\\1"), OK("\\8"),
        OK("\\012"), OK("\\101\\1411"), OK("\\400"), OK("\\477"), OK("\\18"), OK("\\\xc3\xa9"), OK("\\\xf0\x9f\x98\x80"),
        OK("/* x */ // y"), OK("%@ %1$@ %%"),
        NO("\\U"), NO("\\Ug"), NO("\\376"), NO("\\377"), NO("\\777"),
    };
    differ(__LINE__, "strings table", strings_table, sizeof(strings_table) - 1, AC_INPUT_TEXT, ACCEPT);
    RUN("text", rows, AC_INPUT_AUTO, "", "");
    RUN("text escape in key", escapes, AC_INPUT_TEXT, "\"[", "]\" = v;");
    RUN("text escape in value", escapes, AC_INPUT_TEXT, "k = '", "';\n");
    /* The upper half of the octal range goes through a legacy table. */
    Str doc = {0};
    for (int c = 0200; c <= 0375; ++c) putf(&doc, "k%d = \"\\%03o\";\n", c, (unsigned)c);
    differ(__LINE__, "octal table", doc.p, doc.n, AC_INPUT_TEXT, ACCEPT);
    drop(&doc);
}

/* ---- JSON -------------------------------------------------------------- */

static const char info_json[] =
    "{\n  \"CFBundleIdentifier\": \"com.example.demo\",\n  \"CFBundleName\": \"Caf\\u00e9 \xf0\x9f\x8d\xb0\",\n"
    "  \"flags\": [true, false, true],\n  \"n\": [0, 1, 1, 255, 256, -1, 65536, 4294967296, 1.5, 1.0, 1e3, 0.1],\n"
    "  \"empty\": [{}, [], \"\", {}],\n  \"nested\": {\"a\": {\"b\": {\"c\": \"\\ud83d\\ude00\\n\"}}}\n}\n";

static void check_json(void) {
    static const Row documents[] = {
        OK("[]"), OK("{}"), OK("[] "), OK("{\"a\":1}"), OK("[1,]"), OK("{b:1,}"), OK("[[[],],]"), OK("{/*c*/}"),
        OK("{//c\n}"), OK("{\"a\":1} // x\n"), OK("//x\n{\"a\":1}"), OK("/*x*/ /*y*/ [1]"), OK("[1]//\n//"),
        OK("[1 /*x*/ , //y\n 2]"), OK("{'a b':1}"), OK("{_a:1,$b:2,c1:3}"), OK("{a-b:1}"), OK("{a.b:1}"),
        OK("{\xc3\xa9:1}"), OK("{\xe6\x97\xa5\xe6\x9c\xac:1}"), OK("{\\u0061b:1}"), OK("{true:1,null:2}"),
        OK("{a :1}"), OK("{a/**/:1}"), OK("{\"\":1}"), OK("{'a':1,\"a\":2,a:3}"), OK("{\"a\":1,\"b\":2,\"c\":3,\"a\":4}"),
        OK("{a:null,a:1}"), OK("{\"a\":{\"x\":1},\"a\":{\"y\":2}}"), OK("{\"a\":1,\"\\u0061\":2}"), OK("[1,\r\n2]"),
        OK("{\"CF$UID\":5}"), OK("\xef\xbb\xbf{a:1}"), OK("\xff\xfe{\0a\0:\0001\0}\0"), OK("{\0a\0:\0001\0}\0"),
        OK("\0{\0a\0:\0001\0}"), OK("\xfe\xff\0[\0001\0]"), OK("[1 /*\xff*/]"),
        /* A raw 0xA0 byte is white space, even inside a letter of an unquoted key. */
        OK("{\"a\"\xa0:1}"), OK("[\xa0" "1\xa0,\xa0" "2\xa0]"), OK("[1]\xa0"), OK("{\"\xc3\xa0\":1}"), OK("[\"\xe4\xb8\xa0\"]"),
        NO("{\xc3\xa0:1}"), NO("{a\xe4\xb8\xa0:1}"), NO("{x\xc3\xa0:1}"),
        /* UTF-16 with a stray byte at the end. */
        OK("\xff\xfe{\0\"\0a\0\"\0:\0001\0}\0\n"), OK("{\0\"\0a\0\"\0:\0001\0}\0\n"), OK("\xfe\xff\0{\0\"\0a\0\"\0:\0001\0}\n"),
        NO("["), NO("[1"), NO("[1,"), NO("[,]"), NO("[,1]"), NO("[1,,]"), NO("[1 2]"), NO("[1}"), NO("[1]]"), NO("[a]"),
        NO("[}"), NO("{]"), NO("{,}"), NO("{:1}"), NO("{a}"), NO("{a,}"), NO("{a:1,,}"), NO("{a:1 b:2}"), NO("{a b:1}"),
        NO("{1a:1}"), NO("{+a:1}"), NO("{\"a\"}"), NO("{\"a\":}"), NO("{\"a\":1;}"), NO("{\"a\":1}/"), NO("{\"a\":1}/*"),
        NO("{/*}"), NO("{#x\n}"), NO("{\"a\":1}\0"), NO("[1]\xef\xbb\xbf"), NO("[1]\xff"), NO("{\xe9:1}"),
        NO("[null]"), NO("{\"a\":null}"), NO("{a:1,a:null}"), NO("{\xf0\x9f\x98\x80:1}"),
    };
    static const Row numbers[] = {
        OK("0"), OK("1"), OK("255"), OK("256"), OK("65535"), OK("65536"), OK("4294967295"), OK("4294967296"),
        OK("9223372036854775807"), OK("9223372036854775808"), OK("18446744073709551615"), OK("-1"),
        OK("-9223372036854775808"), OK("+1"), OK("+-1"), OK("-0"), OK("5."), OK("-5."), OK("-0."), OK(".5"), OK("-.0"),
        OK("0.0"), OK("-0.0"), OK("1.0"), OK("1e3"), OK("1E+5"), OK("5.e3"), OK("100.00"), OK("1e05"), OK("1e0001"),
        OK("0x10"), OK("0XfF"), OK("-0x10"), OK("0xffffffffffffffff"), OK("-0x8000000000000000"), OK("0x1e3"),
        OK("Infinity"), OK("-Infinity"), OK("NaN"), OK("-NaN"), OK("-1e400"), OK("1e-300"), OK("0.1"),
        OK("3.14159265358979"), OK("0.12345678901234567"), OK("1.7976931348623157e308"),
        /* From 18 digits on, the reference goes through a decimal type that rounds differently. */
        OK("0.123456789012345678"), OK("0.1234567890123456789"), OK("12345678901234567890.5"),
        OK("18446744073709551616"), OK("-9223372036854775809"), OK("1.00000000000000000000"),
        OK("0.00000000000000000000"), OK("-0.00000000000000000000"), OK("123456789012345678901234567890"),
        OK("340282366920938463463374607431768211455"), OK("340282366920938463463374607431768211456"),
        OK("3402823669209384634633746074317682114561234.5"), OK("1234567890.1234567890123e50"),
        OK("1234567890.1234567890123e-50"),
        NO("."), NO("-"), NO("- 1"), NO("--1"), NO("-+1"), NO("+-0x1"), NO("01"), NO("-01"), NO("00"), NO("1e"),
        NO("1e+"), NO(".e3"), NO("0x"), NO("0x1.8"), NO("0x10000000000000000"), NO("-0x8000000000000001"),
        NO("infinity"), NO("Infinit"), NO("nan"), NO("1e400"), NO("1e00001"), NO("1_000"), NO("1n"), NO("1.5.2"), NO("1a"),
        NO("True"), NO("undefined"), NO("null"), NO("tru"), NO("123456789012345678901e200"),
    };
    static const Row strings[] = {
        OK("\"\""), OK("'a\"b'"), OK("\"a'b\""), OK("\"\\\"\\'\\\\\\/\\b\\f\\n\\r\\t\""), OK("\"\\u0041\\u00e9\\u65E5\""),
        OK("\"\\ud83d\\ude00\""), OK("\"\\x41\""), OK("\"\\xc3\\xa9\""), OK("\"a\\\nb\""), OK("\"a\\\r\nb\""),
        OK("\"a\\\r\n\""), OK("\"\\\r\n\""), OK("\"a\\\n\""), OK("\"a\\\r\""), OK("\"a\\\r\n\\\r\n\""),
        OK("\"\xa9 2026\""), OK("\"\xc3\xa9\xa9\""), NO("\"\xa8\""),
        OK("\"\x7f\""), OK("\"\xe2\x80\xa8\""), OK("\"\xc3\xa9\xf0\x9f\x98\x80\""), OK("\"\\ufeffa\""),
        OK("\"\xef\xbb\xbf" "a\""), OK("\"a\\ufeff\""), OK("\"\\uffff\""),
        NO("\"a"), NO("'a\""), NO("\"\\"), NO("\"\\v\""), NO("\"\\0\""), NO("\"\\a\""), NO("\"\\U0041\""), NO("\"\\1\""),
        NO("\"\\ \""), NO("\"\\\t\""), NO("\"\\u{41}\""), NO("\"\\u004\""), NO("\"\\u0000\""), NO("\"\\x00\""),
        NO("\"\\xe9\""), NO("\"\\ud83d\""), NO("\"\\ude00\""), NO("\"\\ud83dx\""), NO("\"\\ud83d\\u0041\""),
        NO("\"a\nb\""), NO("\"\x1f\""), NO("\"\0\""), NO("\"\xff\""), NO("\"\xc0\x80\""), NO("\"\xed\xa0\xbd\""),
    };
    differ(__LINE__, "Info.json", info_json, sizeof(info_json) - 1, AC_INPUT_JSON, ACCEPT);
    for (size_t i = 0; i < COUNT(documents); ++i) {
        const Row *r = &documents[i];
        differ(r->line, "json document", r->text, r->size, AC_INPUT_JSON, r->expect);
    }
    RUN("json number", numbers, AC_INPUT_JSON, "{\"a\":", "}");
    RUN("json number twice", numbers, AC_INPUT_JSON, "[1,", " ]");
    RUN("json string", strings, AC_INPUT_JSON, "{\"a\":", "}");
    RUN("json key", strings, AC_INPUT_JSON, "[{", ":[]}]");
}

/* ---- formats named explicitly ------------------------------------------ */

static void check_formats(void) {
    static const struct {
        int line;
        AcInputFormat format;
        const char *text;
    } wrong[] = {
        {__LINE__, AC_INPUT_JSON, "<plist><true/></plist>"}, {__LINE__, AC_INPUT_JSON, "\"a\" = \"b\";"},
        {__LINE__, AC_INPUT_TEXT, "{\"a\":1}"},              {__LINE__, AC_INPUT_TEXT, "[1]"},
        {__LINE__, AC_INPUT_XML, "{\"a\":1}"},               {__LINE__, AC_INPUT_XML, "\"a\" = \"b\";"},
        {__LINE__, AC_INPUT_BINARY, "<plist><true/></plist>"}, {__LINE__, AC_INPUT_BINARY, "bplist00"},
        {__LINE__, AC_INPUT_BINARY, "{\"a\":1}"},            {__LINE__, AC_INPUT_TEXT, "<plist><true/></plist>"},
        {__LINE__, AC_INPUT_JSON, "5"},                      {__LINE__, AC_INPUT_JSON, "\"x\""},
    };
    AcBuffer out;
    AcError err;
    for (size_t i = 0; i < COUNT(wrong); ++i) {
        bool ok = compile(wrong[i].line, "wrong format", wrong[i].text, strlen(wrong[i].text), wrong[i].format, &out, &err);
        if (!CHECK_ROW(wrong[i].line, !ok, "format %d took %s", (int)wrong[i].format, wrong[i].text)) ac_buffer_free(&out);
    }
}

/* ---- sharing, ordering and size boundaries ------------------------------ */

static void repeat(Str *s, const char *text, size_t n) {
    size_t length = strlen(text);
    for (size_t i = 0; i < n; ++i) put(s, text, length);
}

/* Compiles, checks the two width bytes in the trailer, and queues the bytes. */
static void check_widths(int line, const char *name, const Str *doc, AcInputFormat format,
                         unsigned offset_width, unsigned ref_width, uint64_t objects) {
    AcBuffer out;
    AcError err;
    if (!CHECK_ROW(line, compile(line, name, doc->p, doc->n, format, &out, &err), "%s: %s", name, err.message)) return;
    const uint8_t *trailer = out.data + out.size - 32;
    uint64_t count = 0;
    for (int i = 0; i < 8; ++i) count = count << 8 | trailer[8 + i];
    CHECK_ROW(line, trailer[6] == offset_width, "%s: offset width %u, not %u", name, trailer[6], offset_width);
    CHECK_ROW(line, trailer[7] == ref_width, "%s: reference width %u, not %u", name, trailer[7], ref_width);
    CHECK_ROW(line, count == objects, "%s: %llu objects", name, (unsigned long long)count);
    void *pool = ref.pool_push();
    char why[900] = "";
    CHECK_ROW(line, same(ref_plist(out.data, out.size), ref_any(doc->p, doc->n), why, sizeof(why)), "%s%s", name, why);
    ref.pool_pop(pool);
    batch_add(line, name, doc->p, doc->n, &out);
    ac_buffer_free(&out);
}

static void check_boundaries(void) {
    Str doc = {0};
    char name[80];
    static const struct { uint32_t objects; unsigned ref_width; unsigned offset_width; } counts[] = {
        {14, 1, 1}, {15, 1, 1}, {16, 1, 1}, {17, 1, 1}, {255, 1, 2}, {256, 2, 2}, {257, 2, 2},
        {65535, 2, 4}, {65536, 4, 4}, {65537, 4, 4},
    };
    for (size_t i = 0; i < COUNT(counts); ++i) {
        /* Each boolean occurrence is an object of its own, referenced or not. */
        snprintf(name, sizeof(name), "%u objects from xml", counts[i].objects);
        reset(&doc);
        puts_(&doc, "<array>");
        repeat(&doc, "<true/>", counts[i].objects - 1);
        puts_(&doc, "</array>");
        check_widths(__LINE__, name, &doc, AC_INPUT_XML, counts[i].offset_width, counts[i].ref_width, counts[i].objects);
        snprintf(name, sizeof(name), "%u objects from json", counts[i].objects);
        reset(&doc);
        putc_(&doc, '[');
        for (uint32_t k = 1; k < counts[i].objects; ++k) putf(&doc, "%s%u.5", k > 1 ? "," : "", k);
        putc_(&doc, ']');
        check_widths(__LINE__, name, &doc, AC_INPUT_JSON,
                     8 + 9ull * counts[i].objects > 65535 ? 4 : counts[i].objects < 25 ? 1 : 2,
                     counts[i].ref_width, counts[i].objects);
    }
    /* A lone string moves the offset table byte by byte. */
    static const struct { uint32_t units; unsigned offset_width; } offsets[] = {
        {0, 1}, {1, 1}, {14, 1}, {15, 1}, {244, 1}, {245, 2}, {255, 2}, {256, 2}, {65523, 2}, {65524, 4},
        {65535, 4}, {65536, 4},
    };
    for (size_t i = 0; i < COUNT(offsets); ++i) {
        snprintf(name, sizeof(name), "string of %u", offsets[i].units);
        reset(&doc);
        puts_(&doc, "<string>");
        repeat(&doc, "x", offsets[i].units);
        puts_(&doc, "</string>");
        check_widths(__LINE__, name, &doc, AC_INPUT_XML, offsets[i].offset_width, 1, 1);
        reset(&doc);
        puts_(&doc, "k = \"");
        repeat(&doc, "\xc3\xa9", offsets[i].units);
        puts_(&doc, "\";");
        snprintf(name, sizeof(name), "wide string of %u", offsets[i].units);
        differ(__LINE__, name, doc.p, doc.n, AC_INPUT_TEXT, ACCEPT);
        reset(&doc);
        puts_(&doc, "<array><data>");
        repeat(&doc, "AAAA", offsets[i].units / 3);
        puts_(&doc, offsets[i].units % 3 == 2 ? "AAE=" : offsets[i].units % 3 ? "AA==" : "");
        puts_(&doc, "</data></array>");
        snprintf(name, sizeof(name), "data of %u", offsets[i].units);
        differ(__LINE__, name, doc.p, doc.n, AC_INPUT_XML, ACCEPT);
    }
    /* Table sizes behind dictionary order, one step around each growth point. */
    static const unsigned sizes[] = {1, 2, 3, 4, 6, 7, 11, 12, 14, 15, 16, 19, 20, 32, 33, 52, 53, 85, 86, 118, 119,
                                     155, 156, 237, 238, 254, 255, 256, 390, 391, 672, 673, 1065, 1066, 4000};
    for (size_t i = 0; i < COUNT(sizes); ++i) {
        for (int form = 0; form < 3; ++form) {
            reset(&doc);
            puts_(&doc, form == 0 ? "<dict>" : form == 1 ? "{\n" : "");
            for (unsigned k = 0; k < sizes[i]; ++k)
                putf(&doc, form == 0 ? "<key>key_%u</key><integer>%u</integer>" :
                           form == 1 ? "\"key_%u\": %u,\n" : "\"key_%u\" = \"%u\";\n", k * 7919u % 10007u, k);
            puts_(&doc, form == 0 ? "</dict>" : form == 1 ? "}" : "");
            snprintf(name, sizeof(name), "%u keys, form %d", sizes[i], form);
            differ(__LINE__, name, doc.p, doc.n, AC_INPUT_AUTO, ACCEPT);
        }
    }
    /* Long keys are hashed from three windows once they pass 96 units. */
    reset(&doc);
    puts_(&doc, "<dict>");
    static const unsigned lengths[] = {3, 4, 5, 31, 32, 33, 64, 95, 96, 97, 98, 128, 129, 200, 1000, 1023, 1024, 3000};
    for (size_t i = 0; i < COUNT(lengths); ++i) {
        for (int wide = 0; wide < 2; ++wide) {
            puts_(&doc, "<key>");
            for (unsigned k = 0; k < lengths[i]; ++k) {
                if (wide && k % 5 == 0) putf(&doc, "&#x%X;", 0x4e00 + k);
                else putc_(&doc, 'a' + (int)((k * k + lengths[i]) % 26));
            }
            putf(&doc, "</key><integer>%u</integer>", lengths[i]);
        }
    }
    puts_(&doc, "</dict>");
    differ(__LINE__, "long keys", doc.p, doc.n, AC_INPUT_XML, ACCEPT);
    /* Strings stop being shared at 1024 UTF-8 bytes in XML only. */
    for (unsigned bytes = 1022; bytes <= 1026; bytes += 2) {
        static const char *const frames[][3] = {
            {"<array><string>", "</string><string>", "</string></array>"}, {"(\"", "\",\"", "\")"}, {"[\"", "\",\"", "\"]"},
        };
        for (size_t f = 0; f < COUNT(frames); ++f) {
            for (int wide = 0; wide < 2; ++wide) {
                reset(&doc);
                puts_(&doc, frames[f][0]);
                repeat(&doc, wide ? "\xc3\xa9" : "x", (bytes - 1) / (wide ? 2 : 1));
                puts_(&doc, frames[f][1]);
                repeat(&doc, wide ? "\xc3\xa9" : "x", (bytes - 1) / (wide ? 2 : 1));
                puts_(&doc, frames[f][1]);
                repeat(&doc, wide ? "\xc3\xa9" : "x", bytes / (wide ? 2 : 1));
                puts_(&doc, frames[f][1]);
                repeat(&doc, wide ? "\xc3\xa9" : "x", bytes / (wide ? 2 : 1));
                puts_(&doc, frames[f][2]);
                differ(__LINE__, "repeated long string", doc.p, doc.n, AC_INPUT_AUTO, ACCEPT);
            }
        }
    }
    static const Row sharing[] = {
        OK("<integer>1</integer><integer>1</integer><real>1</real><real>1</real><true/><true/><false/><true/>"),
        OK("<integer>36028797018963967</integer><integer>36028797018963967</integer>"),
        OK("<integer>36028797018963968</integer><integer>36028797018963968</integer>"),
        OK("<integer>-36028797018963967</integer><integer>-36028797018963967</integer>"),
        OK("<integer>-36028797018963968</integer><integer>-36028797018963968</integer>"),
        OK("<real>36028797018963967</real><real>36028797018963967</real><real>3e16</real><real>3e16</real>"),
        OK("<real>0.5</real><real>0.5</real><real>-0.0</real><real>-0.0</real><real>0</real><real>0</real>"),
        OK("<real>nan</real><real>nan</real><real>inf</real><real>inf</real><real>-inf</real><real>-inf</real>"),
        OK("<date>2020-01-01T00:00:00Z</date><date>2020-01-01T00:00:00Z</date><real>599529600</real>"),
        OK("<data>AAAA</data><data>AAAA</data><data></data><data></data>"),
        OK("<array/><array/><dict/><dict/><string/><string/><dict><key/><string/></dict>"),
        OK("<array/><array></array><array/><array> </array><dict><key>a</key><array/><key>b</key><array/></dict>"),
        OK("<string>k</string><dict><key>k</key><string>k</string></dict><dict><key>k</key><string>v</string></dict>"),
        OK("<dict><key>CF$UID</key><integer>1</integer></dict><dict><key>CF$UID</key><integer>1</integer></dict>"),
        /* A byte-order mark is dropped, but only after strings were matched with it; short ones still meet. */
        OK("<string>&#xFEFF;hello world, twelve</string><string>hello world, twelve</string>"),
        OK("<string>&#xFEFF;hello world, twelve</string><string>&#xFEFF;hello world, twelve</string>"),
        OK("<string/><string>&#xFEFF;</string>"), OK("<string>&#xFEFF;ab</string><string>ab</string>"),
        OK("<dict><key>&#xFEFF;hello world, twelve</key><string>hello world, twelve</string></dict>"),
    };
    RUN("sharing", sharing, AC_INPUT_XML, "<array>", "</array>");
    static const Row json_sharing[] = {
        OK("\"v\",\"v\""), OK("'v','v'"), OK("\"v\",'v'"), OK("'v','v','v',\"v\",\"v\""), OK("{v:1},\"v\",\"v\""),
        OK("{'v':1},\"v\",'v'"), OK("{\"v\":1},'v','v'"), OK("{v :1},\"v\",{v:1},'v'"), OK("\"v\",\"v\",{\"v\":1}"), OK("{\"v\":\"v\"},{\"v\":\"v\"}"), OK("\"\",\"\",{\"\":\"\"},{\"\":1}"),
        OK("\"abcdefg\",{\"abcdefg\":1},{\"abcdefg\":2}"), OK("{\"abcdefgh\":1},{\"abcdefgh\":2},\"abcdefgh\""),
        OK("{\"Qq~Zz!!!\":1},{\"Qq~Zz!!!\":2}"), OK("{\"eilotrm.ap\":1},{\"eilotrm.ap\":2},{\"eilotrm.apd\":1},{\"eilotrm.apd\":1}"),
        OK("{\"eilotrm.apdn\":1},{\"eilotrm.apdn\":2}"), OK("{\"eilotrm.aZ\":1},{\"eilotrm.aZ\":2}"),
        OK("\"a\\n\",\"a\\n\",{\"a\\n\":1},{\"a\\n\":1}"), OK("\"\xc3\xa9\",\"\xc3\xa9\",{\"\xc3\xa9\":1},{\"\xc3\xa9\":1}"),
        OK("true,true,false,true"), OK("1,1,1.0,1.0,1e0,0.5,0.5"), OK("1.00000000000000000000,1.00000000000000000000"),
        OK("36028797018963967,36028797018963967,36028797018963968,36028797018963968"), OK("{},{},[],[]"),
        OK("NaN,NaN,Infinity,Infinity,-Infinity,-Infinity"),
        OK("{\"\xef\xbb\xbf\":1},{\"\":2},\"\""), OK("{\"\xef\xbb\xbf\":1},{\"\xef\xbb\xbf\":2}"), OK("{\"\\ufeff\":1},\"\",{\"\":2}"),
        OK("{\"\xef\xbb\xbf\":1},{\"\xef\xbb\xbf\":1},{\"\xef\xbb\xbf\":2},{\"\":2}"), OK("{\"\xef\xbb\xbf\":1},{'\xef\xbb\xbf':2}"),
        OK("\"\xef\xbb\xbf\",'\xef\xbb\xbf',\"\xef\xbb\xbf\",\"\""), OK("\"\xef\xbb\xbf\",{'\xef\xbb\xbf':1},{\"\":2}"),
        OK("{\"\xef\xbb\xbf\":1,\"\":2},{'\xef\xbb\xbf':3},{\"\":3}"),
    };
    RUN("json sharing", json_sharing, AC_INPUT_JSON, "[", "]");
    /* Longer keys share only when the platform has them as constants. */
    static const char known[] = "[{\"CFBundleTypeName\":\"a\",\"CFBundleTypeRole\":\"b\"},{\"CFBundleTypeName\":\"c\",\"CFBundleTypeRole\":\"d\"}]";
    differ(__LINE__, "constant keys", known, sizeof(known) - 1, AC_INPUT_JSON, ACCEPT);
    static const char *const constants[] = {
        "displayName", "DisplayName", "backgroundColor", "attributes", "NSAllowsArbitraryLoads", "ContentType",
        "NSStringFormatValueTypeKey", "public.pls-playlist", "UIApplicationSceneManifest", "UISceneConfigurationName",
        "NSLocationWhenInUseUsageDescription", "kCFStreamPropertySocketSecurityLevel", "not a constant at all", "displayNamf",
    };
    for (size_t i = 0; i < COUNT(constants); ++i) {
        const char *k = constants[i];
        reset(&doc);
        putf(&doc, "[{\"%s\":1},{\"%s\":2},\"%s\",{\"x\":\"%s\"}]", k, k, k, k);
        differ(__LINE__, k, doc.p, doc.n, AC_INPUT_JSON, ACCEPT);
    }
    /* Keys whose hash needs the carry out of the first three units. */
    static const char *const carries[] = {"\xe4\xaf\x86\xe5\x91\xae\xeb\x88\xaf\xeb\xbf\x96", "\xef\xbf\xbb\xef\xbc\x8e\xef\xbf\x85\xef\xbf\x91"};
    for (size_t i = 0; i < COUNT(carries); ++i) {
        reset(&doc);
        putf(&doc, "\"%s\"=\"1\";\"a\"=\"1\";\"b\"=\"1\";", carries[i]);
        differ(__LINE__, "hash carry in text", doc.p, doc.n, AC_INPUT_TEXT, ACCEPT);
        reset(&doc);
        putf(&doc, "<dict><key>%s</key><true/><key>a</key><true/><key>b</key><true/></dict>", carries[i]);
        differ(__LINE__, "hash carry in xml", doc.p, doc.n, AC_INPUT_XML, ACCEPT);
    }
    /* Enough short values to evict entries from the reader's 256-slot string cache. */
    reset(&doc);
    putc_(&doc, '[');
    for (unsigned k = 0; k < 1500; ++k) putf(&doc, k % 3 ? "%s\"s%u\"" : "%s's%u'", k ? "," : "", k * k % 401);
    for (unsigned k = 0; k < 600; ++k) putf(&doc, k % 2 ? ",{\"s%u\":\"s%u\"}" : ",{s%u:'s%u'}", k, k * 3 % 401);
    putc_(&doc, ']');
    differ(__LINE__, "json string cache", doc.p, doc.n, AC_INPUT_JSON, ACCEPT);
    /* The character behind a string has a say in its slot. 676 of them compete for the one of "B". */
    static const char *const ends[][2] = {
        {"", ""}, {"", "\n"}, {"", "\r"}, {"", " "}, {"", "\r\n"}, {"", "/**/"}, {"\"", "\""}, {"'", "'"}, {"\\\"", ""},
        {"\\\r\n", ""}, {"\"\\\r\n", "\""}, {"\"\\\n", "\""}, {"\"\\\r", "\""}, {"\"\\x41", "\""}, {"\"\\u0041", "\""},
    };
    for (size_t i = 0; i < COUNT(ends); ++i) {
        reset(&doc);
        for (int k = 0; k < 676; ++k)
            putf(&doc, "%s{x:{\"B\":1},%s%c%c%s:\"B\"}", k ? "," : "[", ends[i][0], 'a' + k / 26, 'a' + k % 26, ends[i][1]);
        putc_(&doc, ']');
        differ(__LINE__, "json string cache slots", doc.p, doc.n, AC_INPUT_JSON, ACCEPT);
    }
    /* The cache works on the source text, where escapes have three lengths. */
    reset(&doc);
    putc_(&doc, '[');
    for (unsigned k = 0; k < 3000; ++k) {
        static const char *const escapes[] = {"\\x41", "\\x7e", "\\u0041", "\\n", "\\\"", "z"};
        putf(&doc, "%s\"%s%s%u\"", k ? "," : "", escapes[k * 7 % 6], escapes[k / 6 % 6], k * k % 71);
    }
    putc_(&doc, ']');
    differ(__LINE__, "json string cache with escapes", doc.p, doc.n, AC_INPUT_JSON, ACCEPT);
    drop(&doc);
}

/* ---- nesting limits ----------------------------------------------------- */

static void nested(Str *doc, const char *open, const char *middle, const char *close, size_t depth) {
    reset(doc);
    repeat(doc, open, depth);
    puts_(doc, middle);
    repeat(doc, close, depth);
}

static void check_depth(void) {
    static const struct { int line; AcInputFormat format; const char *open, *middle, *close; } forms[] = {
        {__LINE__, AC_INPUT_XML, "<array>", "", "</array>"},
        {__LINE__, AC_INPUT_XML, "<array>", "<array/>", "</array>"},
        {__LINE__, AC_INPUT_XML, "<dict><key>k</key>", "<true/>", "</dict>"},
        {__LINE__, AC_INPUT_TEXT, "(", "", ")"},
        {__LINE__, AC_INPUT_TEXT, "(", "a", ")"},
        {__LINE__, AC_INPUT_TEXT, "{k=", "v", ";}"},
        {__LINE__, AC_INPUT_JSON, "[", "", "]"},
        {__LINE__, AC_INPUT_JSON, "{\"k\":", "1", "}"},
        /* Empty containers are one level cheaper than ones with something in them. */
        {__LINE__, AC_INPUT_JSON, "[", "1", "]"},
        {__LINE__, AC_INPUT_JSON, "[", "{}", "]"},
        {__LINE__, AC_INPUT_JSON, "{\"k\":", "{}", "}"},
        {__LINE__, AC_INPUT_JSON, "{\"k\":", "[]", "}"},
        {__LINE__, AC_INPUT_JSON, "{\"k\":", "[1]", "}"},
    };
    Str doc = {0};
    AcBuffer out;
    AcError err;
    char name[80];
    for (size_t i = 0; i < COUNT(forms); ++i) {
        int accepted = 0;
        for (size_t depth = 508; depth <= 516; ++depth) {
            nested(&doc, forms[i].open, forms[i].middle, forms[i].close, depth);
            snprintf(name, sizeof(name), "%zu x %s%s", depth, forms[i].open, forms[i].middle);
            accepted += differ(forms[i].line, name, doc.p, doc.n, forms[i].format, ANY | NO_BYTES);
        }
        CHECK_ROW(forms[i].line, accepted > 0 && accepted < 9, "limit of %s not inside 508..516", forms[i].open);
        for (int closed = 0; closed < 2; ++closed) {
            nested(&doc, forms[i].open, forms[i].middle, closed ? forms[i].close : "", 200000);
            snprintf(name, sizeof(name), "200000 x %s", forms[i].open);
            bool ok = compile(forms[i].line, name, doc.p, doc.n, forms[i].format, &out, &err);
            if (!CHECK_ROW(forms[i].line, !ok, "%s accepted", name)) ac_buffer_free(&out);
            else CHECK_ROW(forms[i].line, err.status == AC_ERR_LIMIT, "%s: status %d, %s", name, (int)err.status, err.message);
        }
    }
    drop(&doc);
}

/* ---- truncation and error positions ------------------------------------ */

static void check_truncation(void) {
    Str wide = {0};
    puts_(&wide, "\xff\xfe");
    for (const char *p = "\"key\" = \"v\";\n/* c */ list = (a, <00>);\n"; *p; ++p) put(&wide, (char[]){*p, 0}, 2);
    const struct { int line; const char *name; const void *data; size_t n; AcInputFormat format; } documents[] = {
        {__LINE__, "truncated xml", info_plist, sizeof(info_plist) - 1, AC_INPUT_XML},
        {__LINE__, "truncated strings", strings_table, sizeof(strings_table) - 1, AC_INPUT_AUTO},
        {__LINE__, "truncated utf-16 strings", wide.p, wide.n, AC_INPUT_AUTO},
        {__LINE__, "truncated json", info_json, sizeof(info_json) - 1, AC_INPUT_AUTO},
    };
    for (size_t i = 0; i < COUNT(documents); ++i) {
        size_t accepted = 0;
        for (size_t n = 0; n <= documents[i].n; ++n)
            accepted += differ(documents[i].line, documents[i].name, documents[i].data, n, AC_INPUT_AUTO, ANY | NO_BYTES);
        CHECK_ROW(documents[i].line, accepted >= 1 && accepted < documents[i].n, "%s: %zu prefixes accepted",
                  documents[i].name, accepted);
    }
    drop(&wide);

    AcBuffer whole, out;
    AcError err;
    if (!CHECK(compile(__LINE__, "Info.plist", info_plist, sizeof(info_plist) - 1, AC_INPUT_XML, &whole, &err))) return;
    for (size_t n = 0; n < whole.size; ++n) {
        bool ok = compile(__LINE__, "truncated binary", whole.data, n, AC_INPUT_BINARY, &out, &err);
        if (!CHECKF(!ok, "a binary cut to %zu of %zu bytes was accepted", n, whole.size)) ac_buffer_free(&out);
        differ(__LINE__, "truncated binary", whole.data, n, AC_INPUT_AUTO, ANY | NO_BYTES);
    }
    ac_buffer_free(&whole);
}

static void check_positions(void) {
    /* A column range covers the choices a reader has: start of the token, or the byte that ended it. */
    static const struct { int line; AcInputFormat format; const char *text; uint32_t at, from, to; } rows[] = {
        {__LINE__, AC_INPUT_JSON, "{\n  \"a\": @\n}", 2, 8, 8},
        {__LINE__, AC_INPUT_JSON, "[1,\r\n2,\r\n}", 3, 1, 1},
        {__LINE__, AC_INPUT_JSON, "[1,\r2,\r}", 3, 1, 1},
        {__LINE__, AC_INPUT_JSON, "{\"a\":1 \"b\":2}", 1, 8, 8},
        {__LINE__, AC_INPUT_JSON, "{\"\xc3\xa9\" 1}", 1, 7, 7},
        {__LINE__, AC_INPUT_JSON, "[\n\n\"abc", 3, 1, 5},
        {__LINE__, AC_INPUT_JSON, "[\n\"ab\\qcd\"]", 2, 1, 5},
        {__LINE__, AC_INPUT_JSON, "[1]\n\n x", 3, 2, 2},
        {__LINE__, AC_INPUT_XML, "<plist>\n<dict>\n  <foo/>\n</dict>\n</plist>", 3, 3, 9},
        {__LINE__, AC_INPUT_XML, "<plist>\n<integer>12x</integer></plist>", 2, 1, 12},
        {__LINE__, AC_INPUT_XML, "<plist>\n<string>&bad;</string></plist>", 2, 1, 13},
        {__LINE__, AC_INPUT_XML, "<plist>\n<dict>\n<string>a</string></dict></plist>", 3, 1, 18},
        {__LINE__, AC_INPUT_XML, "<plist>\n\n<array>@</array></plist>", 3, 8, 8},
        {__LINE__, AC_INPUT_TEXT, "a = b;\nc = ;\n", 2, 5, 5},
        {__LINE__, AC_INPUT_TEXT, "{\n a = (b, c;\n}", 2, 11, 11},
        {__LINE__, AC_INPUT_TEXT, "\"a\" = \"b\";\n\n\"c\" = \"\\Ug\";", 3, 7, 10},
        {__LINE__, AC_INPUT_TEXT, "\"a\" = \"b\";\r\n\"c\" @ d;", 2, 5, 5},
    };
    AcBuffer out;
    AcError err;
    for (size_t i = 0; i < COUNT(rows); ++i) {
        size_t n = strlen(rows[i].text);
        if (!CHECK_ROW(rows[i].line, !compile(rows[i].line, "position", rows[i].text, n, rows[i].format, &out, &err),
                       "accepted %s", show(rows[i].text, n))) continue;
        CHECK_ROW(rows[i].line, err.status == AC_ERR_SYNTAX, "status %d for %s", (int)err.status, show(rows[i].text, n));
        CHECK_ROW(rows[i].line, err.line == rows[i].at && err.column >= rows[i].from && err.column <= rows[i].to,
                  "reported %u:%u (%s), expected %u:%u-%u in %s", err.line, err.column, err.message, rows[i].at,
                  rows[i].from, rows[i].to, show(rows[i].text, n));
    }
    static const char null_value[] = "{\"b\": 1,\n\"a\": null}";
    CHECK(!compile(__LINE__, "null", null_value, sizeof(null_value) - 1, AC_INPUT_JSON, &out, &err));
    CHECKF(err.status == AC_ERR_TYPE, "null gives status %d", (int)err.status);
}

/* ---- binary input ------------------------------------------------------- */

static void put_be(Str *s, uint64_t v, unsigned width) {
    while (width--) putc_(s, width < 8 ? (int)(v >> (8 * width) & 0xff) : 0);
}

typedef struct {
    int line;
    int expect;             /* REJECT, ACCEPT (reference agrees, bytes too), ANY */
    const char *objects;    /* hex objects separated by spaces */
    unsigned ref_width;     /* 0: 1 */
    uint64_t count, top, table;     /* 0: the real value */
    unsigned offset_width;          /* 0: 1; 99: written as 0 */
    int bad_offset;                 /* 1 + index of an object whose offset is wrong */
} Binary;

static void build_binary(Str *doc, const Binary *b) {
    size_t offsets[64], n = 0;
    reset(doc);
    puts_(doc, "bplist00");
    for (const char *p = b->objects; *p;) {
        offsets[n++] = doc->n;
        for (; *p && *p != ' '; p += 2) putc_(doc, (int)strtol((char[]){p[0], p[1], 0}, NULL, 16));
        while (*p == ' ') ++p;
    }
    size_t table = doc->n;
    for (size_t i = 0; i < n; ++i)
        put_be(doc, b->bad_offset == (int)i + 1 ? 0xfe : offsets[i], b->offset_width && b->offset_width < 99 ? b->offset_width : 1);
    put_be(doc, 0, 6);
    putc_(doc, b->offset_width == 99 ? 0 : b->offset_width ? (int)b->offset_width : 1);
    putc_(doc, b->ref_width ? (int)b->ref_width : 1);
    put_be(doc, b->count ? b->count : n, 8);
    put_be(doc, b->top, 8);
    put_be(doc, b->table ? b->table : table, 8);
}

static void check_binary(void) {
    static const Binary rows[] = {
        {.line = __LINE__, ACCEPT, "09"},
        {.line = __LINE__, ACCEPT, "A3010203 1005 09 5161"},
        {.line = __LINE__, ACCEPT, "D10102 5161 A0"},
        {.line = __LINE__, ACCEPT, "A200010002 1005 5162", .ref_width = 2},
        {.line = __LINE__, ACCEPT, "A101 130000000000000005"},
        {.line = __LINE__, ACCEPT, "A101 13FFFFFFFFFFFFFFFF"},
        {.line = __LINE__, ACCEPT, "A101 1400000000000000008000000000000000"},
        {.line = __LINE__, ACCEPT, "A101 233FF8000000000000"},
        {.line = __LINE__, ACCEPT, "A101 3341C1DE0000000000"},
        {.line = __LINE__, ACCEPT, "A101 62004100E9"},
        {.line = __LINE__, ACCEPT, "A101 620041D83D"},
        {.line = __LINE__, ACCEPT, "A101 8105AB"},
        {.line = __LINE__, ACCEPT, "A101 5F100F616263646566676869606162636465"},
        {.line = __LINE__, ACCEPT, "A20102 1005 1006", .offset_width = 3},
        {.line = __LINE__, ACCEPT, "5161 A100", .top = 1},
        /* A UID is written once for every reference to it. */
        {.line = __LINE__, ACCEPT, "A3010101 8005"},
        {.line = __LINE__, ACCEPT, "A20102 8005 8005"},
        /* 32-bit numbers: whole ones are merged, infinity and NaN become 64-bit. */
        {.line = __LINE__, ACCEPT, "A20102 223F800000 223F800000"},
        {.line = __LINE__, ACCEPT, "A20102 223FC00000 223FC00000"},
        {.line = __LINE__, ACCEPT, "A20102 227F800000 227F800000"},
        {.line = __LINE__, ACCEPT, "A20102 227F800000 237FF0000000000000"},
        {.line = __LINE__, ACCEPT, "A20102 227FC00000 237FF8000000000000"},
        {.line = __LINE__, ACCEPT, "A101 22FF800000"},
        /* Equal strings meet only when the platform has them as constants. */
        {.line = __LINE__, ACCEPT, "A20102 5B646973706C61794E616D65 5B646973706C61794E616D65"},
        {.line = __LINE__, ACCEPT, "A20102 5B646973706C61794E616D66 5B646973706C61794E616D66"},
        {.line = __LINE__, REJECT, "A100"},
        {.line = __LINE__, REJECT, "A101 A100"},
        {.line = __LINE__, REJECT, "D10100 5161"},
        {.line = __LINE__, REJECT, "A102 09"},
        {.line = __LINE__, REJECT, "A1FF 09"},
        {.line = __LINE__, REJECT, "D10101 1005"},
        {.line = __LINE__, REJECT, "09 09", .top = 2},
        {.line = __LINE__, REJECT, "09", .top = 1ull << 63},
        {.line = __LINE__, REJECT, "09", .count = 1ull << 61},
        {.line = __LINE__, REJECT, "09", .count = ~0ull},
        {.line = __LINE__, REJECT, "09", .table = ~0ull},
        {.line = __LINE__, REJECT, "09", .table = 1},
        {.line = __LINE__, REJECT, "09", .offset_width = 99},
        {.line = __LINE__, REJECT, "A101 09", .bad_offset = 2},
        {.line = __LINE__, REJECT, "5F13FFFFFFFFFFFFFFFF61"},
        {.line = __LINE__, REJECT, "5F137FFFFFFFFFFFFFFF61"},
        {.line = __LINE__, REJECT, "6F137FFFFFFFFFFFFFFF0061"},
        {.line = __LINE__, REJECT, "4F138000000000000000"},
        {.line = __LINE__, REJECT, "AF137FFFFFFFFFFFFFFF"},
        {.line = __LINE__, REJECT, "DF134000000000000000"},
        {.line = __LINE__, REJECT, "5F5161"},
        {.line = __LINE__, REJECT, "70"},
        {.line = __LINE__, REJECT, "F0"},
        {.line = __LINE__, REJECT, "A101 00"},
    };
    Str doc = {0};
    AcBuffer out;
    AcError err;
    for (size_t i = 0; i < COUNT(rows); ++i) {
        build_binary(&doc, &rows[i]);
        if (rows[i].expect == ACCEPT) {
            differ(rows[i].line, rows[i].objects, doc.p, doc.n, AC_INPUT_BINARY, ACCEPT);
            continue;
        }
        bool ok = compile(rows[i].line, rows[i].objects, doc.p, doc.n, AC_INPUT_BINARY, &out, &err);
        if (rows[i].expect == REJECT) CHECK_ROW(rows[i].line, !ok, "malformed binary accepted: %s", rows[i].objects);
        if (ok) ac_buffer_free(&out);
    }
    /* Re-emission of a real document, then every byte of it damaged in turn. */
    AcBuffer whole;
    if (!CHECK(compile(__LINE__, "Info.plist", info_plist, sizeof(info_plist) - 1, AC_INPUT_XML, &whole, &err))) return;
    differ(__LINE__, "binary input", whole.data, whole.size, AC_INPUT_BINARY, ACCEPT);
    static const uint8_t flips[] = {0x01, 0x10, 0x80, 0xff};
    for (size_t i = 0; i < whole.size; ++i) {
        for (size_t f = 0; f < COUNT(flips); ++f) {
            whole.data[i] ^= flips[f];
            void *pool = ref.pool_push();
            if (compile(__LINE__, "damaged binary", whole.data, whole.size, AC_INPUT_BINARY, &out, &err)) {
                CFTypeRef want = ref_any(whole.data, whole.size);
                char why[900] = "";
                if (CHECKF(want != NULL, "byte %zu ^ %02x: the reference rejects this, we accept", i, flips[f]))
                    CHECKF(same(ref_plist(out.data, out.size), want, why, sizeof(why)), "byte %zu ^ %02x%s", i, flips[f], why);
                ac_buffer_free(&out);
            }
            ref.pool_pop(pool);
            whole.data[i] ^= flips[f];
        }
    }
    ac_buffer_free(&whole);
    /* 40 arrays, each holding the next one twice: 2^40 leaves if expanded. */
    size_t offsets[41];
    reset(&doc);
    puts_(&doc, "bplist00");
    for (int i = 0; i < 40; ++i) {
        offsets[i] = doc.n;
        put(&doc, (uint8_t[]){0xa2, (uint8_t)(i + 1), (uint8_t)(i + 1)}, 3);
    }
    offsets[40] = doc.n;
    putc_(&doc, 9);
    size_t table = doc.n;
    for (int i = 0; i <= 40; ++i) put_be(&doc, offsets[i], 1);
    put_be(&doc, 0, 6);
    put(&doc, "\1\1", 2);
    put_be(&doc, 41, 8);
    put_be(&doc, 0, 8);
    put_be(&doc, table, 8);
    if (compile(__LINE__, "shared arrays", doc.p, doc.n, AC_INPUT_BINARY, &out, &err)) {
        CHECKF(out.size < 1 << 20, "shared arrays expanded to %zu bytes", out.size);
        ac_buffer_free(&out);
    }
    /* 3000 references to one array of 3000: a small file that would be written as 18 MB. */
    enum { WIDTH = 3000 };
    reset(&doc);
    puts_(&doc, "bplist00");
    for (int i = 1; i <= 2; ++i) {
        put(&doc, "\xaf\x11", 2);
        put_be(&doc, WIDTH, 2);
        for (int k = 0; k < WIDTH; ++k) putc_(&doc, i);
    }
    putc_(&doc, 9);
    table = doc.n;
    put_be(&doc, 8, 2);
    put_be(&doc, 12 + WIDTH, 2);
    put_be(&doc, 16 + 2 * WIDTH, 2);
    put_be(&doc, 0, 6);
    put(&doc, "\2\1", 2);
    put_be(&doc, 3, 8);
    put_be(&doc, 0, 8);
    put_be(&doc, table, 8);
    if (CHECK(!compile(__LINE__, "wide references", doc.p, doc.n, AC_INPUT_BINARY, &out, &err)))
        CHECKF(err.status == AC_ERR_LIMIT, "wide references: status %d, %s", (int)err.status, err.message);
    else ac_buffer_free(&out);
    /* A chain far deeper than any stack. */
    enum { CHAIN = 100000 };
    reset(&doc);
    puts_(&doc, "bplist00");
    for (uint32_t i = 0; i < CHAIN; ++i) { putc_(&doc, 0xa1); put_be(&doc, i + 1, 4); }
    putc_(&doc, 9);
    table = doc.n;
    for (uint32_t i = 0; i <= CHAIN; ++i) put_be(&doc, 8 + 5ull * i, 4);
    put_be(&doc, 0, 6);
    put(&doc, "\4\4", 2);
    put_be(&doc, CHAIN + 1, 8);
    put_be(&doc, 0, 8);
    put_be(&doc, table, 8);
    if (!CHECK(!compile(__LINE__, "deep binary", doc.p, doc.n, AC_INPUT_BINARY, &out, &err))) ac_buffer_free(&out);
    drop(&doc);
}

/* ---- random documents ---------------------------------------------------- */

static uint64_t rng = 1;
static uint32_t rnd(uint32_t n) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return (uint32_t)((rng * 0x2545f4914f6cdd1dull >> 32) % n);
}

typedef struct {
    uint32_t cp[32];
    unsigned n;
    bool plain;     /* letters and digits only */
} Word;

/* Two words in three come from a pool of 50, so keys and values repeat. */
static Word make_word(void) {
    Word w = {.plain = true};
    uint64_t saved = rng;
    bool pooled = rnd(3) != 0;
    if (pooled) {
        uint32_t index = rnd(50);
        saved = rng;
        rng = 0x9e3779b97f4a7c15ull * (index + 1);
        rnd(2);
    }
    w.n = rnd(4) ? rnd(9) : rnd(32);
    unsigned flavour = rnd(6);
    for (unsigned i = 0; i < w.n; ++i) {
        static const char marks[] = " \"'\\&<>/;={}(),.%@\t\n\r-_$";
        unsigned kind = flavour < 3 ? 0 : rnd(8);
        if (kind < 4) {
            w.cp[i] = (uint32_t)("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"[rnd(62)]);
            continue;
        }
        w.plain = false;
        w.cp[i] = kind < 6 ? (uint32_t)marks[rnd(sizeof(marks) - 1)] :
                  kind == 6 ? 0xa1 + rnd(0x500) : rnd(2) ? 0x4e00 + rnd(0x5000) : 0x1f300 + rnd(0x300);
    }
    if (pooled) rng = saved;
    return w;
}

static void put_utf8(Str *s, uint32_t c) {
    if (c < 0x80) putc_(s, (int)c);
    else if (c < 0x800) { putc_(s, (int)(0xc0 | c >> 6)); putc_(s, (int)(0x80 | (c & 63))); }
    else if (c < 0x10000) {
        putc_(s, (int)(0xe0 | c >> 12)); putc_(s, (int)(0x80 | (c >> 6 & 63))); putc_(s, (int)(0x80 | (c & 63)));
    } else {
        putc_(s, (int)(0xf0 | c >> 18)); putc_(s, (int)(0x80 | (c >> 12 & 63)));
        putc_(s, (int)(0x80 | (c >> 6 & 63))); putc_(s, (int)(0x80 | (c & 63)));
    }
}
static void put_units(Str *s, uint32_t c, char escape) {
    if (c < 0x10000) putf(s, "\\%c%04x", escape, c);
    else putf(s, "\\%c%04X\\%c%04X", escape, 0xd7c0 + (c >> 10), escape, 0xdc00 + (c & 0x3ff));
}

static void word_xml(Str *s) {
    Word w = make_word();
    for (unsigned i = 0; i < w.n; ++i) {
        uint32_t c = w.cp[i];
        if (c == '&') puts_(s, "&amp;");
        else if (c == '<') puts_(s, rnd(2) ? "&lt;" : "<![CDATA[<]]>");
        else if (rnd(12) == 0) putf(s, rnd(2) ? "&#x%x;" : "&#%u;", c);
        else put_utf8(s, c);
    }
}
static void word_text(Str *s) {
    Word w = make_word();
    bool bare = w.plain && w.n && rnd(2);
    char quote = rnd(4) ? '"' : '\'';
    if (!bare) putc_(s, quote);
    for (unsigned i = 0; i < w.n; ++i) {
        uint32_t c = w.cp[i];
        if (!bare && (c == (uint32_t)quote || c == '\\')) { putc_(s, '\\'); putc_(s, (int)c); }
        else if (!bare && rnd(12) == 0) put_units(s, c, 'U');
        else if (!bare && c < 0x80 && rnd(20) == 0) putf(s, "\\%03o", c);
        else put_utf8(s, c);
    }
    if (!bare) putc_(s, quote);
}
static void word_json(Str *s) {
    Word w = make_word();
    char quote = rnd(6) ? '"' : '\'';
    putc_(s, quote);
    for (unsigned i = 0; i < w.n; ++i) {
        uint32_t c = w.cp[i];
        if (c == (uint32_t)quote || c == '\\') { putc_(s, '\\'); putc_(s, (int)c); }
        else if (c < 0x20 || rnd(16) == 0) put_units(s, c, 'u');
        else put_utf8(s, c);
    }
    putc_(s, quote);
}

static int64_t random_integer(void) {
    if (rnd(2)) return rnd(5);
    uint64_t v = 1ull << rnd(63);
    v += rnd(3);
    --v;
    return rnd(3) ? (int64_t)v : -(int64_t)v;
}
static double random_real(void) {
    static const double fixed[] = {0, 1, -1, 0.5, 0.1, 3.25, 1e10, 1e300, 5e-324, 36028797018963968.0, 2};
    if (rnd(2)) return fixed[rnd(COUNT(fixed))];
    double d = (double)rnd(1u << 31) / (1 + rnd(1000));
    return rnd(2) ? d : -d * 1e-7;
}
static void space(Str *s) {
    static const char *const gaps[] = {" ", "\n", "\n\t", "\r\n "};
    if (rnd(3) == 0) puts_(s, gaps[rnd(COUNT(gaps))]);
}

static void random_xml(Str *s, int depth) {
    space(s);
    if (rnd(25) == 0) puts_(s, "<!-- note -->");
    switch (depth > 0 ? rnd(12) : 4 + rnd(8)) {
    case 0: case 1: case 2:
        puts_(s, "<dict>");
        for (uint32_t n = rnd(depth > 3 ? 40 : 7); n; --n) {
            puts_(s, "<key>"); word_xml(s); puts_(s, "</key>");
            random_xml(s, depth - 1);
        }
        puts_(s, "</dict>");
        break;
    case 3:
        puts_(s, "<array>");
        for (uint32_t n = rnd(8); n; --n) random_xml(s, depth - 1);
        puts_(s, "</array>");
        break;
    case 4: putf(s, "<integer>%lld</integer>", (long long)random_integer()); break;
    case 5: putf(s, "<real>%.17g</real>", random_real()); break;
    case 6: puts_(s, rnd(2) ? "<true/>" : "<false/>"); break;
    case 7:
        putf(s, "<date>%u-%02u-%02uT%02u:%02u:%02uZ</date>", 1900 + rnd(200), 1 + rnd(12), 1 + rnd(31), rnd(24), rnd(60), rnd(60));
        break;
    case 8:
        puts_(s, "<data>");
        for (uint32_t n = rnd(30); n; --n) { putf(s, "%c%c%c%c", 'A' + rnd(26), 'a' + rnd(26), '0' + rnd(10), 'A' + rnd(26)); space(s); }
        puts_(s, "</data>");
        break;
    case 9: puts_(s, rnd(2) ? "<array/>" : "<dict/>"); break;
    default: puts_(s, "<string>"); word_xml(s); puts_(s, "</string>");
    }
    space(s);
}

static void random_text(Str *s, int depth) {
    switch (depth > 0 ? rnd(8) : 3 + rnd(5)) {
    case 0: case 1:
        putc_(s, '{');
        for (uint32_t n = rnd(depth > 3 ? 40 : 6); n; --n) {
            space(s);
            word_text(s);
            if (rnd(10)) { puts_(s, " ="); space(s); random_text(s, depth - 1); }
            space(s);
            putc_(s, ';');
        }
        putc_(s, '}');
        break;
    case 2:
        putc_(s, '(');
        for (uint32_t n = rnd(6); n; --n) { random_text(s, depth - 1); if (n > 1 || rnd(2)) putc_(s, ','); space(s); }
        putc_(s, ')');
        break;
    case 3:
        putc_(s, '<');
        for (uint32_t n = rnd(20); n; --n) { putf(s, "%02x", rnd(256)); space(s); }
        putc_(s, '>');
        break;
    default: word_text(s);
    }
}

static void random_table(Str *s) {
    for (uint32_t n = 1 + rnd(20); n; --n) {
        if (rnd(4) == 0) puts_(s, rnd(2) ? "/* note */\n" : "// note\n");
        word_text(s);
        puts_(s, " = ");
        word_text(s);
        puts_(s, ";\n");
    }
}

static void random_json(Str *s, int depth) {
    space(s);
    if (rnd(30) == 0) puts_(s, "/* c */");
    switch (depth > 3 ? rnd(4) : depth > 0 ? rnd(12) : 4 + rnd(8)) {
    case 0: case 1: case 2:
        putc_(s, '{');
        for (uint32_t n = rnd(depth > 3 ? 40 : 7); n; --n) {
            word_json(s); space(s); putc_(s, ':');
            random_json(s, depth - 1);
            if (n > 1 || rnd(4) == 0) putc_(s, ',');
            space(s);
        }
        putc_(s, '}');
        break;
    case 3:
        putc_(s, '[');
        for (uint32_t n = rnd(8); n; --n) { random_json(s, depth - 1); if (n > 1 || rnd(4) == 0) putc_(s, ','); }
        putc_(s, ']');
        break;
    case 4: putf(s, "%lld", (long long)random_integer()); break;
    case 5: putf(s, "%.17g", random_real()); break;
    case 6: puts_(s, rnd(2) ? "true" : "false"); break;
    case 7:
        if (rnd(3) == 0) {
            for (uint32_t n = 1 + rnd(24); n; --n) putc_(s, '1' + (int)rnd(9));
            putc_(s, '.');
            for (uint32_t n = 1 + rnd(24); n; --n) putc_(s, '0' + (int)rnd(10));
            if (rnd(2)) putf(s, "e%d", (int)rnd(60) - 30);
        } else {
            /* Hundreds of digits would overflow the reference's decimal type. */
            double d = random_real();
            putf(s, "%.*f", (int)(1 + rnd(8)), d > 1e30 ? 0.25 : d / 3);
        }
        break;
    default: word_json(s);
    }
    space(s);
}

static bool verify;

static void check_random(void) {
    enum { MUTATIONS = 5 };
    const int rounds = verify ? 3000 : 300, compared = verify ? 1000 : 120;
    Str doc = {0};
    char name[64];
    for (int form = 0; form < 4; ++form) {
        static const char *const names[] = {"xml", "text", "strings", "json"};
        static const AcInputFormat formats[] = {AC_INPUT_XML, AC_INPUT_TEXT, AC_INPUT_TEXT, AC_INPUT_JSON};
        size_t mutants_accepted = 0;
        for (int round = 0; round < rounds; ++round) {
            rng = 0xa0761d6478bd642full ^ ((uint64_t)form << 32 | (uint32_t)(round + 1)) * 0xe7037ed1a0b428dbull;
            reset(&doc);
            int depth = 1 + round % 5;
            if (form == 0) { puts_(&doc, XML_HEAD); random_xml(&doc, depth); puts_(&doc, "</plist>"); }
            else if (form == 1) random_text(&doc, depth);
            else if (form == 2) random_table(&doc);
            else random_json(&doc, 4 + round % 2);
            snprintf(name, sizeof(name), "random %s %d", names[form], round);
            differ(__LINE__, name, doc.p, doc.n, formats[form], ACCEPT | (round < compared ? 0 : NO_BYTES));
            if (round < compared / 2) {
                /* The compiled form is valid input too, and gets reordered like any other. */
                AcBuffer binary;
                AcError err;
                if (compile(__LINE__, name, doc.p, doc.n, formats[form], &binary, &err)) {
                    differ(__LINE__, name, binary.data, binary.size, AC_INPUT_BINARY, ACCEPT);
                    ac_buffer_free(&binary);
                }
            }
            /* Damage it. */
            if (!doc.n || doc.n > 4000) continue;
            snprintf(name, sizeof(name), "damaged %s %d", names[form], round);
            for (int m = 0; m < MUTATIONS; ++m) {
                static const char bytes[] = "\"'\\/<>&;={}()[],:*-+.eE0x \n!\0\xff\xc3\xa9\xa0";
                size_t i = form ? rnd((uint32_t)doc.n) : sizeof(XML_HEAD) - 1 + rnd((uint32_t)(doc.n - sizeof(XML_HEAD) + 1));
                char old = doc.p[i];
                doc.p[i] = bytes[rnd(sizeof(bytes) - 1)];
                /* The reference refuses a document that is one quoted NUL and not a byte more; no use copying that. */
                if (doc.n != 3 || doc.p[1])
                    mutants_accepted += differ(__LINE__, name, doc.p, doc.n, AC_INPUT_AUTO, ANY | NO_BYTES);
                doc.p[i] = old;
            }
        }
        CHECKF(mutants_accepted > 50, "only %zu damaged %s documents accepted", mutants_accepted, names[form]);
    }
    drop(&doc);
}

/* ---- string catalogs ------------------------------------------------------ */

typedef struct {
    int line;
    const char *name;
    const char *json;   /* with ' for " */
} Catalog;

/* Catalogs whose compiled bytes were taken from a normal application build. */
static const Catalog fixtures[] = {
    {__LINE__, "01_basic",
     "{'sourceLanguage':'en','strings':{'hi':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'Hi'}},'fr':{'stringUnit':{'state':'translated','value':'Salut'}}}},"
     "'bye':{'localizations':{'en':{'stringUnit':{'state':'translated','value':'Bye'}}}},'none':{},"
     "'commented':{'comment':'c'}},'version':'1.0'}"},
    {__LINE__, "02_states",
     "{'sourceLanguage':'en','strings':{'a':{'localizations':{'en':{'stringUnit':{'state':'new',"
     "'value':'A1'}},'fr':{'stringUnit':{'state':'new','value':'A2'}}}},"
     "'b':{'localizations':{'en':{'stringUnit':{'state':'needs_review','value':'B1'}},"
     "'fr':{'stringUnit':{'state':'stale','value':'B2'}}}},'c':{'shouldTranslate':false},"
     "'d':{'shouldTranslate':false,'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'D'}}}}},'version':'1.0'}"},
    {__LINE__, "03_extraction",
     "{'sourceLanguage':'en','strings':{'manual':{'extractionState':'manual'},"
     "'migrated':{'extractionState':'migrated'},'stale':{'extractionState':'stale'},"
     "'ewv':{'extractionState':'extracted_with_value','localizations':{'en':{'stringUnit':{'state':'new',"
     "'value':'X'}}}},'manualnew':{'extractionState':'manual',"
     "'localizations':{'en':{'stringUnit':{'state':'new','value':'MN'}}}},"
     "'other':{'localizations':{'fr':{'stringUnit':{'state':'translated','value':'F'}}}}},'version':'1.0'}"},
    {__LINE__, "04_manual_args",
     "{'sourceLanguage':'en','strings':{'Hi %(name)@':{'extractionState':'manual'},"
     "'title':{'extractionState':'manual','localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'Hello %@'}}}},'off':{'extractionState':'manual','generatesSymbol':false,"
     "'localizations':{'en':{'stringUnit':{'state':'translated','value':'Hello %@'}}}},"
     "'plain':{'extractionState':'manual','localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'Plain'}}}},'z':{'localizations':{'fr':{'stringUnit':{'state':'translated','value':'Z'}}}}},"
     "'version':'1.0'}"},
    {__LINE__, "05_plural",
     "{'sourceLanguage':'en',"
     "'strings':{'%lld items':{'localizations':{'en':{'variations':{'plural':{'zero':{'stringUnit':{'state':'translated',"
     "'value':'none'}},'one':{'stringUnit':{'state':'translated','value':'%lld item'}},"
     "'other':{'stringUnit':{'state':'translated','value':'%lld items'}}}}},"
     "'fr':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated','value':'%lld a'}},"
     "'many':{'stringUnit':{'state':'translated','value':'%lld m'}},"
     "'other':{'stringUnit':{'state':'translated','value':'%lld b'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "06_plural_pos",
     "{'sourceLanguage':'en',"
     "'strings':{'%@ has %lld':{'localizations':{'en':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%@ has %lld item'}},'other':{'stringUnit':{'state':'translated',"
     "'value':'%@ has %lld items'}}}}}}},"
     "'%2$lld of %1$@':{'localizations':{'en':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%2$lld by %1$@'}},'other':{'stringUnit':{'state':'translated',"
     "'value':'%2$lld s by %1$@'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "07_plural_mixed",
     "{'sourceLanguage':'en',"
     "'strings':{'%d x':{'localizations':{'en':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%d x'}},'other':{'stringUnit':{'state':'translated','value':'%d xs'}}}}},"
     "'fr':{'stringUnit':{'state':'translated','value':'%d plain'}}}},"
     "'p':{'localizations':{'en':{'stringUnit':{'state':'translated','value':'P'}},"
     "'fr':{'stringUnit':{'state':'translated','value':'PF'}}}}},'version':'1.0'}"},
    {__LINE__, "08_device",
     "{'sourceLanguage':'en',"
     "'strings':{'tap':{'localizations':{'en':{'variations':{'device':{'iphone':{'stringUnit':{'state':'translated',"
     "'value':'Tap'}},'ipad':{'stringUnit':{'state':'translated','value':'Tap or click'}},"
     "'mac':{'stringUnit':{'state':'translated','value':'Click'}},"
     "'other':{'stringUnit':{'state':'translated','value':'Press'}}}}},"
     "'fr':{'variations':{'device':{'iphone':{'stringUnit':{'state':'translated',"
     "'value':'Touchez'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "09_device_other_only",
     "{'sourceLanguage':'en',"
     "'strings':{'k':{'localizations':{'en':{'variations':{'device':{'other':{'stringUnit':{'state':'translated',"
     "'value':'x'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "10_device_plural",
     "{'sourceLanguage':'en',"
     "'strings':{'%d k':{'localizations':{'en':{'variations':{'device':{'iphone':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%d i1'}},'other':{'stringUnit':{'state':'translated','value':'%d i'}}}}},"
     "'mac':{'stringUnit':{'state':'translated','value':'%d m'}},"
     "'other':{'stringUnit':{'state':'translated','value':'%d o'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "11_subst",
     "{'sourceLanguage':'en',"
     "'strings':{'birds':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'%@ saw %#@birds@ and %#@nests@'},"
     "'substitutions':{'birds':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%arg bird'}},'other':{'stringUnit':{'state':'translated','value':'%arg birds'}}}},"
     "'argNum':2,'formatSpecifier':'lld'},"
     "'nests':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated','value':'%arg nest'}},"
     "'other':{'stringUnit':{'state':'translated','value':'%arg nests'}}}},'argNum':3,"
     "'formatSpecifier':'lld'}}}}}},'version':'1.0'}"},
    {__LINE__, "12_subst_noarg",
     "{'sourceLanguage':'en','strings':{'k':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'%#@a@'},"
     "'substitutions':{'a':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%arg one'}},'other':{'stringUnit':{'state':'translated','value':'%arg many'}}}},"
     "'formatSpecifier':'d'}}}}},'lit':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'%#@a@'},"
     "'substitutions':{'a':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%d one'}},'other':{'stringUnit':{'state':'translated','value':'%d many'}}}},"
     "'argNum':2}}}}}},'version':'1.0'}"},
    {__LINE__, "13_subst_nested",
     "{'sourceLanguage':'en','strings':{'k':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'%#@a@'},"
     "'substitutions':{'a':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%arg x %#@b@'}},'other':{'stringUnit':{'state':'translated','value':'%arg xs %#@b@'}}}},"
     "'argNum':1,'formatSpecifier':'lld'},"
     "'b':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated','value':'%arg y'}},"
     "'other':{'stringUnit':{'state':'translated','value':'%arg ys'}}}},'argNum':2,"
     "'formatSpecifier':'lld'}}}}}},'version':'1.0'}"},
    {__LINE__, "14_subst_plain",
     "{'sourceLanguage':'en','strings':{'k':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'pre %#@s@ post'},'substitutions':{'s':{'stringUnit':{'state':'translated',"
     "'value':'mid'}}}}}},'unused':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'nothing'},"
     "'substitutions':{'u':{'variations':{'plural':{'other':{'stringUnit':{'state':'translated',"
     "'value':'%arg'}}}},'argNum':1,'formatSpecifier':'d'}}}}}},'version':'1.0'}"},
    {__LINE__, "15_subst_names",
     "{'sourceLanguage':'en','strings':{'k':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'%#@a b@ %#@a_b@ %#@caf\xc3\xa9-x.y@ %#@\xe6\x97\xa5@'},"
     "'substitutions':{'a b':{'variations':{'plural':{'other':{'stringUnit':{'state':'translated',"
     "'value':'%arg 1'}}}},'argNum':1,'formatSpecifier':'d'},"
     "'a_b':{'variations':{'plural':{'other':{'stringUnit':{'state':'translated','value':'%arg 2'}}}},"
     "'argNum':2,'formatSpecifier':'d'},"
     "'caf\xc3\xa9-x.y':{'variations':{'plural':{'other':{'stringUnit':{'state':'translated',"
     "'value':'%arg 3'}}}},'argNum':3,'formatSpecifier':'d'},"
     "'\xe6\x97\xa5':{'variations':{'plural':{'other':{'stringUnit':{'state':'translated','value':'%arg 4'}}}},"
     "'argNum':4,'formatSpecifier':'d'}}}}}},'version':'1.0'}"},
    {__LINE__, "16_stringset",
     "{'sourceLanguage':'en',"
     "'strings':{'Go ${applicationName}':{'localizations':{'en':{'stringSet':{'state':'translated',"
     "'values':['Go ${applicationName}','Open ${applicationName}']}},'fr':{'stringSet':{'state':'new',"
     "'values':['Va ${applicationName}']}}}}},'version':'1.0'}"},
    {__LINE__, "17_width",
     "{'sourceLanguage':'en',"
     "'strings':{'k':{'localizations':{'en':{'variations':{'width':{'20':{'stringUnit':{'state':'translated',"
     "'value':'short'}},'50':{'stringUnit':{'state':'translated','value':'long'}}}}}}},"
     "'%d w':{'localizations':{'en':{'variations':{'width':{'20':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%d a'}},'other':{'stringUnit':{'state':'translated','value':'%d b'}}}}},"
     "'40':{'stringUnit':{'state':'translated','value':'w %d'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "18_langs",
     "{'sourceLanguage':'en','strings':{'k':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'E'}},'zh-Hans':{'stringUnit':{'state':'translated','value':'\xe7\xae\x80'}},"
     "'zh-hant':{'stringUnit':{'state':'translated','value':'\xe7\xb9\x81'}},"
     "'pt-BR':{'stringUnit':{'state':'translated','value':'P'}},"
     "'pt_PT':{'stringUnit':{'state':'translated','value':'Q'}},"
     "'es-419':{'stringUnit':{'state':'translated','value':'S'}},'iw':{'stringUnit':{'state':'translated',"
     "'value':'H'}}}}},'version':'1.0'}"},
    {__LINE__, "19_escapes",
     "{'sourceLanguage':'en',"
     "'strings':{'q\\'\\\\\\n':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'a\\'b\\\\\\n\\t\xc3\xa9\xf0\x9f\x98\x80%%'}}}},'':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':''}}}},'\xe6\x97\xa5\xe6\x9c\xac':{'localizations':{'en':{'stringUnit':{'state':'translated','value':'\xe8\xaa\x9e'}}}}},"
     "'version':'1.0'}"},
    {__LINE__, "20_empty",
     "{'sourceLanguage':'en','strings':{},'version':'1.0'}"},
    {__LINE__, "21_named",
     "{'sourceLanguage':'en','strings':{'k':{'localizations':{'en':{'stringUnit':{'state':'translated',"
     "'value':'%(name)@ %1$(n)lld %%(a)@'}}}},"
     "'%(c)lld p':{'localizations':{'en':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%(who)@ %(c)lld a'}},'other':{'stringUnit':{'state':'translated',"
     "'value':'%(who)@ %(c)lld b'}}}}}}}},'version':'1.0'}"},
    {__LINE__, "22_flags",
     "{'sourceLanguage':'en',"
     "'strings':{'k':{'localizations':{'en':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%.2f km'}},'other':{'stringUnit':{'state':'translated','value':'%.2f kms'}}}}}}},"
     "'j':{'localizations':{'en':{'stringUnit':{'state':'translated','value':'%#@d@'},"
     "'substitutions':{'d':{'variations':{'plural':{'one':{'stringUnit':{'state':'translated',"
     "'value':'%arg km'}},'other':{'stringUnit':{'state':'translated','value':'%arg kms'}}}},'argNum':1,"
     "'formatSpecifier':'.1f'}}}}}},'version':'1.0'}"},
    {__LINE__, "23_source_other",
     "{'sourceLanguage':'de','strings':{'K':{'extractionState':'manual',"
     "'localizations':{'en':{'stringUnit':{'state':'translated','value':'E'}}}},"
     "'n':{'localizations':{'de':{'stringUnit':{'state':'new','value':'N'}},"
     "'en':{'stringUnit':{'state':'new','value':'M'}}}}},'version':'1.0'}"},
    {__LINE__, "24_partial_new",
     "{'sourceLanguage':'en',"
     "'strings':{'%d':{'localizations':{'en':{'variations':{'plural':{'one':{'stringUnit':{'state':'new',"
     "'value':'%d a'}},'other':{'stringUnit':{'state':'new','value':'%d b'}}}}}}}},'version':'1.0'}"},
    /* A string that is both key and value is one object, unless it is not ASCII and was a value first. */
    {__LINE__, "25_sharing",
     "{'sourceLanguage':'en','version':'1.0','strings':{'a':{'localizations':{'en':{'stringUnit':{'state':'x','value':'\xc3\xa9'}}}},"
     "'b':{'localizations':{'en':{'stringUnit':{'state':'x','value':'a'}}}},"
     "'\xc3\xa9':{'localizations':{'en':{'stringUnit':{'state':'x','value':'b'}}}},"
     "'\xd0\xb6':{'localizations':{'en':{'stringUnit':{'state':'x','value':'\xd0\xb6'}}}},"
     "'\xd1\x8f':{'localizations':{'en':{'stringUnit':{'state':'x','value':'\xd0\xb6'}}}}}}"},
    /* Keys are sorted by their composed form. */
    {__LINE__, "26_spelling",
     "{'sourceLanguage':'en','version':'1.0','strings':{'x e\xcc\x81" "52':{'localizations':{'en':{'stringUnit':{'state':'x','value':'1'}}}},"
     "'x f':{'localizations':{'en':{'stringUnit':{'state':'x','value':'2'}}}},"
     "'x it\xe2\x80\x99s133':{'localizations':{'en':{'stringUnit':{'state':'x','value':'3'}}}},"
     "'x ez':{'localizations':{'en':{'stringUnit':{'state':'x','value':'4'}}}}}}"},
};

/* Size and FNV-1a hash of every file that build produced: sorted keys, shared strings. */
static const struct { const char *path; size_t size; uint64_t hash; } built[] = {
    {"en.lproj/25_sharing.strings", 74, 0xf2c67eb4916fdf36u},
    {"en.lproj/26_spelling.strings", 107, 0xb0f139bd3d4bd3cbu},
    {"de.lproj/23_source_other.strings", 47, 0xeeecb6cb8fe05c92u},
    {"en.lproj/01_basic.strings", 64, 0x1cf16abb3062cae3u},
    {"en.lproj/02_states.strings", 59, 0x8178a7d101cb4229u},
    {"en.lproj/03_extraction.strings", 81, 0x6fc170bfe0348a5eu},
    {"en.lproj/04_manual_args.strings", 106, 0x597fcdbbbe95520bu},
    {"en.lproj/05_plural.stringsdict", 247, 0x3b8bd7d7c173b4cdu},
    {"en.lproj/06_plural_pos.stringsdict", 364, 0xe37c98d72f8fc658u},
    {"en.lproj/07_plural_mixed.strings", 50, 0x42ec572fe9d1f615u},
    {"en.lproj/07_plural_mixed.stringsdict", 221, 0x7bae1e01b191d962u},
    {"en.lproj/08_device.strings", 56, 0xee79b37fb36ebdfdu},
    {"en.lproj/08_device.stringsdict", 140, 0x14b53187a1a57a30u},
    {"en.lproj/09_device_other_only.strings", 50, 0xba76e81f0c2e45deu},
    {"en.lproj/09_device_other_only.stringsdict", 87, 0xd82b501affaa9458u},
    {"en.lproj/10_device_plural.strings", 56, 0x694f2d2abf1cb394u},
    {"en.lproj/10_device_plural.stringsdict", 290, 0x1173ca9121d3eaafu},
    {"en.lproj/11_subst.stringsdict", 328, 0xfee38d6047b09013u},
    {"en.lproj/12_subst_noarg.stringsdict", 252, 0x49c4dceb9e0f07e7u},
    {"en.lproj/13_subst_nested.stringsdict", 284, 0x05b3c2d9b06d4fe8u},
    {"en.lproj/14_subst_plain.stringsdict", 80, 0x1466827b0982c96du},
    {"en.lproj/15_subst_names.stringsdict", 347, 0xfd5c755517f57cc9u},
    {"en.lproj/16_stringset.strings", 170, 0xb2e2fb71054a5a7du},
    {"en.lproj/17_width.stringsdict", 365, 0xa649fc50ca160fa0u},
    {"en.lproj/18_langs.strings", 50, 0x7053e8a50e654df3u},
    {"en.lproj/19_escapes.strings", 90, 0x8213b12368c73b03u},
    {"en.lproj/21_named.strings", 67, 0xd514a8bb315397c0u},
    {"en.lproj/21_named.stringsdict", 253, 0x75ec8a42ca8121e6u},
    {"en.lproj/22_flags.stringsdict", 286, 0xe626e7da47e01016u},
    {"en.lproj/23_source_other.strings", 58, 0xf906b51630ddb70au},
    {"en.lproj/24_partial_new.stringsdict", 224, 0xf20a6093956bca0eu},
    {"es-419.lproj/18_langs.strings", 50, 0xdd498931323970d5u},
    {"fr.lproj/01_basic.strings", 55, 0xe38573bb8db11838u},
    {"fr.lproj/02_states.strings", 60, 0x1a6eca917aa156a8u},
    {"fr.lproj/03_extraction.strings", 54, 0xed1cc027df0d9c95u},
    {"fr.lproj/04_manual_args.strings", 81, 0xfc9e08d28bd3a3a6u},
    {"fr.lproj/05_plural.stringsdict", 254, 0xb7078965de3a1249u},
    {"fr.lproj/07_plural_mixed.strings", 69, 0xd08b32102cc5b4abu},
    {"fr.lproj/08_device.stringsdict", 108, 0x55461eb98feb93cau},
    {"fr.lproj/16_stringset.strings", 105, 0x974e3b3599def35cu},
    {"he.lproj/18_langs.strings", 50, 0x2c7497fc651296eeu},
    {"pt-BR.lproj/18_langs.strings", 50, 0xdba2f4afdd6ce066u},
    {"pt_PT.lproj/18_langs.strings", 50, 0x7d0addfd5f527c0fu},
    {"zh-Hans.lproj/18_langs.strings", 51, 0x079f8c61090c179eu},
    {"zh-Hant.lproj/18_langs.strings", 51, 0x39f729f7386725a0u},
};
#define UNIT(state, text) "{'stringUnit':{'state':'" state "','value':'" text "'}}"
#define U(text) UNIT("translated", text)
#define VARY(kind, cases) "{'variations':{'" kind "':{" cases "}}}"
#define PLURAL(one, other) VARY("plural", "'one':" U(one) ",'other':" U(other))
#define EN(body) "{'localizations':{'en':" body "}}"
#define ENTRY(key, body) "'" key "':" EN(body)
#define SUBS(text, list) "{'stringUnit':{'state':'translated','value':'" text "'},'substitutions':{" list "}}"
#define SUB(name, extra, one, other) "'" name "':{" extra "'variations':{'plural':{'one':" U(one) ",'other':" U(other) "}}}"
#define CATALOG(source, entries) "{'sourceLanguage':'" source "','version':'1.0','strings':{" entries "}}"

/* One rule per entry; all of them compile together in one reference run. */
static const char *const rules[] = {
    ENTRY("plain", U("Hello")), ENTRY("percent", U("100%% of %d%%")), ENTRY("empty value", U("")),
    ENTRY("new", UNIT("new", "skipped")), ENTRY("review", UNIT("needs_review", "kept")),
    ENTRY("odd state", UNIT("whatever", "kept")),
    "'fr new':{'localizations':{'fr':" UNIT("new", "kept") "}}", "'nothing':{}", "'comment only':{'comment':'c'}",
    "'stale':{'extractionState':'stale','localizations':{'en':" U("s") "}}", "'stale bare':{'extractionState':'stale'}",
    "'manual':{'extractionState':'manual'}", "'migrated %(n)@':{'extractionState':'migrated'}",
    "'manual new':{'extractionState':'manual','localizations':{'en':" UNIT("new", "m") "}}",
    "'extracted':{'extractionState':'extracted_with_value','localizations':{'en':" UNIT("new", "x") "}}",
    "'args':{'extractionState':'manual','localizations':{'en':" U("Hi %@, %2$lld") "}}",
    "'args off':{'extractionState':'manual','generatesSymbol':false,'localizations':{'en':" U("Hi %@") "}}",
    "'args migrated':{'extractionState':'migrated','localizations':{'en':" U("Hi %@") "}}",
    "'args gap':{'extractionState':'manual','localizations':{'en':" U("Hi %2$@") "}}",
    "'args odd type':{'extractionState':'manual','localizations':{'en':" U("Hi %i") "}}",
    "'args clash':{'extractionState':'manual','localizations':{'en':" U("%1$d %1$ld") "}}",
    "'args %lld key':{'extractionState':'manual'}",
    "'do not translate':{'shouldTranslate':false,'localizations':{'en':" U("a") ",'de':" U("b") "}}",
    "'unknown':{'zzz':[1,{}],'localizations':{'en':{'stringUnit':{'state':'translated','value':'u','x':null},'y':1}}}",
    ENTRY("labels", U("%(a)@ %2$(b c)5.2f %-(x)@ %()@ %(n)arg %%(p)@ %(a) x")),
    ENTRY("p simple", PLURAL("%lld item", "%lld items")), ENTRY("p one side", PLURAL("a thing", "%d things")),
    ENTRY("p second", PLURAL("%@ has %d", "%@ has %d of")), ENTRY("p explicit", PLURAL("%2$d for %1$@", "%2$d by %1$@")),
    ENTRY("p flags", PLURAL("%05.1f", "%05.1f z")), ENTRY("p twice", PLURAL("%d or %d", "%d of %d")),
    ENTRY("p not specs", PLURAL("% d %#x %d", "%*d %d")), ENTRY("p text", PLURAL("%% %d %s", "%c %d")),
    ENTRY("p hex", PLURAL("%hhx", "%hhx b")),
    /* A number that is mentioned at several places counts the first of them, unless the source language decides. */
    ENTRY("p places", PLURAL("%1$@: %2$lld of %3$lld photo", "%1$@: %2$lld of %3$lld photos")),
    ENTRY("p implicit places", PLURAL("%@: %lld of %lld photo", "%@: %lld of %lld photos")),
    ENTRY("p uneven places", PLURAL("%@ %i", "%@ %@ %i")), ENTRY("p uneven places 2", PLURAL("%@ %@ %i", "%@ %i")),
    ENTRY("d places", VARY("device", "'mac':" PLURAL("%@ %d of %d", "%@ %d of %ds"))),
    ENTRY("w places", VARY("width", "'20':" PLURAL("%@ %d of %d", "%@ %d of %ds"))),
    "'p source place':{'localizations':{'en':" U("%@ %@ %d") ",'fr':" PLURAL("%@ %d", "%@ %@ %d") "}}",
    "'p source place 2':{'localizations':{'en':" PLURAL("%@ %d", "%@ %d of") ",'fr':" PLURAL("%d", "%@ %d") "}}",
    ENTRY("p arg", VARY("plural", "'other':" U("%d %2$arg"))), ENTRY("p arg label", VARY("plural", "'other':" U("%d %2$(a)arg %(b)arg"))),
    ENTRY("p other only", VARY("plural", "'other':" U("%u"))),
    ENTRY("p all", VARY("plural", "'zero':" U("none") ",'one':" U("%d") ",'two':" U("%d") ",'few':" U("%d")
                                  ",'many':" U("%d") ",'other':" U("%d"))),
    ENTRY("p new", VARY("plural", "'one':" UNIT("new", "%d a") ",'other':" UNIT("new", "%d b"))),
    ENTRY("p empty", VARY("plural", "")),
    /* Variations in which every case is empty leave nothing behind. */
    ENTRY("w none", VARY("width", "'5':{'variations':{}}")), ENTRY("d none", VARY("device", "'mac':{'variations':{'plural':{}}}")),
    ENTRY("d none other", VARY("device", "'other':{'variations':{}}")),
    ENTRY("d w none", VARY("device", "'mac':" VARY("width", "'5':{'variations':{}}"))),
    ENTRY("w d none", VARY("width", "'5':" VARY("device", "'mac':{'variations':{}}"))),
    "'p mixed':{'localizations':{'en':" PLURAL("%d x", "%d xs") ",'fr':" U("%d plain") "}}",
    ENTRY("d", VARY("device", "'iphone':" U("Tap") ",'mac':" U("Click") ",'other':" U("Press"))),
    ENTRY("d no other", VARY("device", "'ipad':" U("Tap") ",'zork':" U("Z"))),
    ENTRY("d other", VARY("device", "'other':" U("only"))),
    ENTRY("d plural", VARY("device", "'iphone':" PLURAL("%d i", "%d is") ",'other':" U("%d o"))),
    ENTRY("d width", VARY("device", "'iphone':" VARY("width", "'20':" U("s") ",'50':" U("l")) ",'other':" U("o"))),
    ENTRY("w", VARY("width", "'20':" U("short") ",'50':" U("long") ",'007':" U("odd"))),
    ENTRY("w plural", VARY("width", "'20':" PLURAL("%d a", "%d b") ",'40':" U("w %d"))),
    ENTRY("d w plural", VARY("device", "'mac':" VARY("width", "'20':" PLURAL("%d a", "%d b") ",'40':" U("x %d")))),
    ENTRY("w d", VARY("width", "'20':" VARY("device", "'mac':" U("a") ",'ipad':" U("b")) ",'40':" U("c"))),
    ENTRY("set", "{'stringSet':{'state':'translated','values':['a %(x)@','b','']}}"),
    ENTRY("set new", "{'stringSet':{'state':'new','values':['a']}}"),
    ENTRY("beats", "{'stringUnit':{'state':'translated','value':'u'},'stringSet':{'state':'translated','values':['s']},"
                   "'variations':{'plural':{'other':" U("%d v") "}}}"),
    ENTRY("s two", SUBS("%@ saw %#@birds@ and %#@nests@", SUB("birds", "'argNum':2,'formatSpecifier':'lld',", "%arg bird", "%arg birds")
                        "," SUB("nests", "'argNum':3,'formatSpecifier':'.2f',", "%arg nest", "%arg nests %d"))),
    ENTRY("s explicit", SUBS("%4$#@a@", SUB("a", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg x"))),
    ENTRY("s no number", SUBS("%#@a@", SUB("a", "'formatSpecifier':'d',", "%arg", "%arg x"))),
    ENTRY("s inferred", SUBS("%#@a@", SUB("a", "'argNum':1,", "%5d one", "%5d many"))),
    ENTRY("s textual arg", SUBS("%#@a@", SUB("a", "'argNum':1,'formatSpecifier':'d',", "%argx %%arg %5arg %ARG", "%arg"))),
    ENTRY("s plain", SUBS("pre %#@s@ post", "'s':" U("mid"))),
    ENTRY("s plain chain", SUBS("%#@s@", "'s':" U("<%#@t@>") ",'t':" U("deep"))),
    ENTRY("s unused", SUBS("nothing", SUB("u", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg"))),
    ENTRY("s none", SUBS("%#@free@ text", "")),
    ENTRY("s nested", SUBS("%#@a@", SUB("a", "'argNum':1,'formatSpecifier':'lld',", "%arg %#@b@", "%arg s %#@b@")
                           "," SUB("b", "'argNum':2,'formatSpecifier':'lld',", "%arg y", "%arg ys"))),
    ENTRY("s names", SUBS("%#@a-b@ %#@x.y@ %#@caf\xc3\xa9@", SUB("a-b", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg")
                          "," SUB("x.y", "'argNum':2,'formatSpecifier':'d',", "%arg", "%arg")
                          "," SUB("caf\xc3\xa9", "'argNum':3,'formatSpecifier':'d',", "%arg", "%arg"))),
    ENTRY("s text to plural", SUBS("x %#@t@", "'t':" U("<%#@p@>") "," SUB("p", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg s"))),
    ENTRY("s dropped", SUBS("%1$#@x\xe2\x80\x93y@ %2$#@x\xc2\xb0z@ %3$#@x\xe2\x80\x89w@ %4$#@x\\u0001y@",
        SUB("x\xe2\x80\x93y", "'formatSpecifier':'d',", "%arg", "%arg") "," SUB("x\xc2\xb0z", "'formatSpecifier':'d',", "%arg", "%arg")
        "," SUB("x\xe2\x80\x89w", "'formatSpecifier':'d',", "%arg", "%arg") "," SUB("x\\u0001y", "'formatSpecifier':'d',", "%arg", "%arg"))),
    ENTRY("s letters", SUBS("%1$#@ti\xe1\xba\xbfng Vi\xe1\xbb\x87t@ %2$#@\xe1\xbb\xa8ng@ %3$#@\xc4\x90\xc3\xb8\xc3\x9f@",
        SUB("ti\xe1\xba\xbfng Vi\xe1\xbb\x87t", "'formatSpecifier':'d',", "%arg", "%arg")
        "," SUB("\xe1\xbb\xa8ng", "'formatSpecifier':'d',", "%arg", "%arg")
        "," SUB("\xc4\x90\xc3\xb8\xc3\x9f", "'formatSpecifier':'d',", "%arg", "%arg"))),
    ENTRY("s suffixes", SUBS("%#@a_b@ %#@a b@ %#@a b1@", SUB("a_b", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg")
        "," SUB("a b", "'argNum':2,'formatSpecifier':'d',", "%arg", "%arg")
        "," SUB("a b1", "'argNum':3,'formatSpecifier':'d',", "%arg", "%arg"))),
    /* Without its own number a substitution takes the one of the source language, or of the key. */
    "'%d s from key':{'localizations':{'en':" U("%d") ",'de':" SUBS("%#@x@", "'x':" VARY("plural", "'other':" U("z"))) "}}",
    "'s from source':{'localizations':{'en':" SUBS("%#@x@", "'x':" VARY("plural", "'other':" U("%lld z")))
        ",'de':" SUBS("%#@x@", "'x':" VARY("plural", "'other':" U("z"))) "}}",
    ENTRY("s no cases", SUBS("%#@x@", "'x':{'variations':{'plural':{}}}")),
    /* Two spellings of one letter: one key, the first value; references find either. */
    ENTRY("\\u00f4", U("first")), ENTRY("o\\u0302", U("second")), ENTRY("u\\u0302", U("first")), ENTRY("\\u00fb", U("second")),
    ENTRY("s spelling", SUBS("%#@\\u00e9@ %#@o\\u0302@", SUB("e\\u0301", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg")
        "," SUB("\\u00f4", "'argNum':2,'formatSpecifier':'d',", "%arg", "%arg"))),
    /* Manual strings go to every language unless their arguments are in doubt. */
    "'migrated new':{'extractionState':'migrated','localizations':{'en':" UNIT("new", "m") "}}",
    "'%d %1$@':{'extractionState':'manual'}", "'%1$@ %d':{'extractionState':'manual'}", "'%1$d %1$ld':{'extractionState':'manual'}",
    "'%i %1$@':{'extractionState':'manual'}", "'%(aB)u %2$(a_b)u':{'extractionState':'manual'}",
    "'%(a)d %(a)d':{'extractionState':'manual'}", "'%(a)d %(b)d':{'extractionState':'manual'}",
    "'m same label':{'extractionState':'manual','localizations':{'en':" U("%(a)d %(a)d") "}}",
    "'m same symbol':{'extractionState':'manual','localizations':{'en':" U("%(a b)d %(a_b)d") "}}",
    "'m labels':{'extractionState':'manual','localizations':{'en':" U("%(a)d %(b)d") "}}",
    "'m arg':{'extractionState':'manual','localizations':{'en':" U("%1$(a)arg") "}}",
    ENTRY("\\u00e9\\n\\\"q\\\" \\\\", U("\\ud83d\\ude00\\t\xe6\x97\xa5\\/")), ENTRY("", U("empty key")),
    "'twice':" EN(U("first")) ",'twice':" EN(U("second")),
};

/* Directory names follow the platform's canonical locale identifiers. */
static const char languages_json[] = CATALOG("en", "'k':{'localizations':{'en':" U("1") ",'zh-hans':" U("2") ",'zh_Hant':" U("3")
    ",'PT-br':" U("4") ",'pt_PT':" U("5") ",'es-419':" U("6") ",'iw':" U("7") ",'no':" U("8") ",'in':" U("9") ",'deu':" U("10")
    ",'French':" U("11") ",'sr-Latn':" U("12") ",'sr-Cyrl':" U("13") ",'zh_Hant_HK':" U("14") ",'en-GB':" U("15")
    ",'mul':" U("16") ",'tw':" U("17") ",'ji':" U("18") "}}") ;

/* One key per language, so that names which mean the same can meet. */
static const char *const odd_languages[] = {
    "no", "no-SJ", "no-US", "no-Latn", "nb-SJ", "nn-NO", "sh-RS", "sh", "zh-yue", "yue-Hant_HK", "i-klingon", "en-US-POSIX",
    "ca-ES-VALENCIA", "Croatian", "Persian", "Catalan", "Slovak", "Tamil", "Urdu", "Latvian", "jpn", "chi", "zho", "zh-Hans-CN",
    "uz-Latn", "uz-Latn-UZ", "uz-Cyrl", "en-UK", "fr-CA", "zh-TW", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "\xc3\xa9", "en-\xc3\xa9",
    "Fran\303\247ais", "en\xc2\xa0", "en-Latn-Latn",
};

static const Catalog bad_catalogs[] = {
    {__LINE__, "version is a truth value", "{'sourceLanguage':'en','version':true,'strings':{}}"},
    {__LINE__, "version is a list", "{'sourceLanguage':'en','version':[],'strings':{}}"},
    {__LINE__, "version is an object", "{'sourceLanguage':'en','version':{},'strings':{}}"},
    {__LINE__, "undefined in plural", CATALOG("en", ENTRY("k", VARY("plural", "'other':" U("%d %#@c@"))))},
    {__LINE__, "undefined in device", CATALOG("en", ENTRY("k", VARY("device", "'mac':" U("%#@c@"))))},
    {__LINE__, "undefined in fallback", CATALOG("en", ENTRY("k", VARY("device", "'other':" U("%#@c@"))))},
    {__LINE__, "undefined in width", CATALOG("en", ENTRY("k", VARY("width", "'5':" U("%#@c@"))))},
    {__LINE__, "undefined beside null", CATALOG("en", "'k':" EN("{'substitutions':null,'variations':{'width':{'5':" U("%#@c@") "}}}"))},
    {__LINE__, "plural of a literal", CATALOG("en", ENTRY("k", VARY("plural", "'other':" U("%2$arg"))))},
    {__LINE__, "empty plural with a type", CATALOG("en", "'%d':" EN(SUBS("%#@x@ t", "'x':{'formatSpecifier':'d','variations':{'plural':{}}}")))},
    {__LINE__, "no number, second one partial", CATALOG("en", "'%d':{'localizations':{'en':" U("%d") ",'de':"
        SUBS("%#@x@", "'x':" VARY("plural", "'other':" U("z")) ",'y':" VARY("plural", "'few':" U("z"))) "}}")},
    {__LINE__, "two fallbacks", CATALOG("en", ENTRY("k", VARY("width", "'5':" VARY("device", "'mac':" U("a") ",'other':" U("b"))
        ",'9':" VARY("device", "'mac':" U("a") ",'other':" U("c")))))},
    {__LINE__, "empty", ""}, {__LINE__, "space", " \n"}, {__LINE__, "root array", "[]"}, {__LINE__, "root string", "'x'"},
    {__LINE__, "no source", "{'version':'1.0','strings':{}}"}, {__LINE__, "no version", "{'sourceLanguage':'en','strings':{}}"},
    {__LINE__, "no strings", "{'sourceLanguage':'en','version':'1.0'}"},
    {__LINE__, "null version", "{'sourceLanguage':'en','version':null,'strings':{}}"},
    {__LINE__, "source type", "{'sourceLanguage':1,'version':'1.0','strings':{}}"},
    {__LINE__, "strings type", "{'sourceLanguage':'en','version':'1.0','strings':[]}"},
    {__LINE__, "entry type", CATALOG("en", "'k':1")},
    {__LINE__, "localizations type", CATALOG("en", "'k':{'localizations':[]}")},
    {__LINE__, "language type", CATALOG("en", "'k':{'localizations':{'en':'x'}}")},
    {__LINE__, "null localizations", CATALOG("en", "'k':{'localizations':null}")},
    {__LINE__, "null unit", CATALOG("en", "'k':" EN("{'stringUnit':null}"))},
    {__LINE__, "null variations", CATALOG("en", "'k':" EN("{'variations':null,'stringUnit':{'state':'new','value':'v'}}"))},
    {__LINE__, "comment type", CATALOG("en", "'k':{'comment':1}")},
    {__LINE__, "extraction type", CATALOG("en", "'k':{'extractionState':1}")},
    {__LINE__, "translate type", CATALOG("en", "'k':{'shouldTranslate':1}")},
    {__LINE__, "no body", CATALOG("en", "'k':" EN("{}"))},
    {__LINE__, "no value", CATALOG("en", "'k':" EN("{'stringUnit':{'state':'new'}}"))},
    {__LINE__, "no state", CATALOG("en", "'k':" EN("{'stringUnit':{'value':'v'}}"))},
    {__LINE__, "value type", CATALOG("en", "'k':" EN("{'stringUnit':{'state':'new','value':1}}"))},
    {__LINE__, "set type", CATALOG("en", "'k':" EN("{'stringSet':{'state':'new','values':[1]}}"))},
    {__LINE__, "variation type", CATALOG("en", ENTRY("k", VARY("gender", "'other':" U("x"))))},
    {__LINE__, "width key", CATALOG("en", ENTRY("k", VARY("width", "'a':" U("x"))))},
    {__LINE__, "plural no number", CATALOG("en", ENTRY("k", PLURAL("one", "many")))},
    {__LINE__, "plural two numbers", CATALOG("en", ENTRY("k", PLURAL("%d %lld", "%d %lld")))},
    {__LINE__, "plural two flags", CATALOG("en", ENTRY("k", PLURAL("%d", "%5d")))},
    {__LINE__, "plural in plural", CATALOG("en", ENTRY("k", VARY("plural", "'other':" PLURAL("%d", "%d"))))},
    {__LINE__, "device in device", CATALOG("en", ENTRY("k", VARY("device", "'mac':" VARY("device", "'mac':" U("x")))))},
    {__LINE__, "varied fallback", CATALOG("en", ENTRY("k", VARY("device", "'mac':" U("a") ",'other':" PLURAL("%d", "%d"))))},
    {__LINE__, "undefined reference", CATALOG("en", ENTRY("k", SUBS("%#@x@", SUB("y", "'argNum':1,'formatSpecifier':'d',", "%arg", "%arg"))))},
    {__LINE__, "cycle", CATALOG("en", ENTRY("k", SUBS("%#@a@", SUB("a", "'argNum':1,'formatSpecifier':'d',", "%arg %#@a@", "%arg"))))},
    {__LINE__, "long cycle", CATALOG("en", ENTRY("k", SUBS("%#@a@", "'a':" U("%#@b@") ",'b':" U("%#@a@"))))},
    {__LINE__, "argument type", CATALOG("en", ENTRY("k", SUBS("%#@a@", SUB("a", "'argNum':'1','formatSpecifier':'d',", "%arg", "%arg"))))},
    {__LINE__, "comments", "{/**/'sourceLanguage':'en','version':'1.0','strings':{}}"},
    {__LINE__, "trailing junk", CATALOG("en", "") "x"}, {__LINE__, "two commas", "{'sourceLanguage':'en','version':'1.0','strings':{},,}"},
    {__LINE__, "lone surrogate", CATALOG("en", ENTRY("k", U("\\ud800")))},
    {__LINE__, "control character", CATALOG("en", ENTRY("k", U("a\nb")))},
    {__LINE__, "bad utf-8", CATALOG("en", ENTRY("k", U("\xff")))},
    {__LINE__, "bad escape", CATALOG("en", ENTRY("k", U("\\q")))},
};

/* The reference tool writes these outside its output folder, or picks at random; they must fail here. */
static const Catalog refused_catalogs[] = {
    {__LINE__, "language climbs", CATALOG("en", "'k':{'localizations':{'../../evil':" U("x") "}}")},
    {__LINE__, "language is a path", CATALOG("en", "'k':{'localizations':{'a/b':" U("x") "}}")},
    {__LINE__, "language is absolute", CATALOG("en", "'k':{'localizations':{'/tmp/evil':" U("x") "}}")},
    {__LINE__, "language is empty", CATALOG("en", "'k':{'localizations':{'':" U("x") "}}")},
    {__LINE__, "language has a NUL", CATALOG("en", "'k':{'localizations':{'e\\u0000n':" U("x") "}}")},
    {__LINE__, "source climbs", CATALOG("../evil", ENTRY("k", U("x")) ",'m':{'extractionState':'manual'}")},
    {__LINE__, "plural beside device", CATALOG("en", ENTRY("k", "{'variations':{'plural':{'other':" U("%d") "},'device':{'mac':" U("x") "}}}"))},
};

static char tool[1024];

static bool compile_catalog(int line, const char *name, const Str *json, AcOutputs *out, AcError *err) {
    uint8_t *exact = malloc(json->n ? json->n : 1);
    if (!exact) die("out of memory");
    if (json->n) memcpy(exact, json->p, json->n);
    memset(out, JUNK, sizeof(*out));
    memset(err, JUNK, sizeof(*err));
    bool ok = ac_xcstrings_compile(exact, json->n, name, out, err);
    free(exact);
    if (!ok) {
        check_error(line, name, err);
        CHECK_ROW(line, zeroed(out, sizeof(*out)), "%s: outputs not zeroed on failure", name);
        return false;
    }
    Str base = {0};
    for (size_t i = 0; i < out->count; ++i) {
        const AcOutput *item = &out->items[i];
        CHECK_ROW(line, i == 0 || strcmp(out->items[i - 1].path, item->path) < 0, "%s: outputs not sorted at %s", name, item->path);
        reset(&base);
        const char *slash = strchr(item->path, '/');
        if (slash) puts_(&base, slash + 1);
        char strings[256], dict[256];
        snprintf(strings, sizeof(strings), "%s.strings", name);
        snprintf(dict, sizeof(dict), "%s.stringsdict", name);
        CHECK_ROW(line, slash && slash - item->path > 6 && !memcmp(slash - 6, ".lproj", 6) &&
                  (!strcmp(base.p, strings) || !strcmp(base.p, dict)), "%s: unexpected path %s", name, item->path);
        batch_add(line, item->path, NULL, 0, &item->contents);
    }
    drop(&base);
    return true;
}

/* Runs the reference tool and compares file set and decoded contents. */
static void compare_catalog(int line, const char *name, const Str *json) {
    AcOutputs out;
    AcError err;
    bool ok = compile_catalog(line, name, json, &out, &err);
    CHECK_ROW(line, ok, "%s: rejected at %u:%u: %s", name, err.line, err.column, err.message);
    write_file(at("catalogs/%s.xcstrings", name), json->p, json->n);
    make_dir(at("catalogs/%s", name));
    int status = shell("'%s' compile '%s/catalogs/%s.xcstrings' -o '%s/catalogs/%s' --serialization-format binary >'%s/tool.log' 2>&1",
                       tool, root, name, root, name, root);
    if (!CHECK_ROW(line, status == 0, "%s: xcstringstool exits %d", name, status)) shell("grep error: '%s/tool.log' >&2", root);
    Paths want = list_files(at("catalogs/%s", name));
    Str bytes = {0};
    size_t used = 0;
    void *pool = ref.pool_push();
    for (size_t i = 0; ok && i < want.count; ++i) {
        const AcOutput *item = NULL;
        for (size_t k = 0; k < out.count && !item; ++k) if (!strcmp(out.items[k].path, want.items[i])) item = &out.items[k];
        if (!CHECK_ROW(line, item != NULL, "%s: %s is missing", name, want.items[i])) continue;
        ++used;
        char why[900] = "";
        read_file(at("catalogs/%s/%s", name, want.items[i]), &bytes);
        CHECK_ROW(line, same(ref_plist(item->contents.data, item->contents.size), ref_plist(bytes.p, bytes.n), why, sizeof(why)),
                  "%s: %s%s", name, want.items[i], why);
    }
    if (ok) {
        for (size_t k = 0; k < out.count; ++k) {
            bool known = false;
            for (size_t i = 0; i < want.count; ++i) known |= !strcmp(out.items[k].path, want.items[i]);
            CHECK_ROW(line, known, "%s: %s should not exist", name, out.items[k].path);
        }
        CHECK_ROW(line, used == out.count, "%s: %zu of %zu files match", name, used, out.count);
        /* Same input, same bytes. */
        AcOutputs again;
        if (CHECK_ROW(line, compile_catalog(line, name, json, &again, &err), "%s: second run failed", name)) {
            bool equal = again.count == out.count;
            for (size_t k = 0; equal && k < out.count; ++k)
                equal = out.items[k].contents.size == again.items[k].contents.size &&
                        !memcmp(out.items[k].contents.data, again.items[k].contents.data, out.items[k].contents.size);
            CHECK_ROW(line, equal, "%s: two runs differ", name);
            ac_outputs_free(&again);
        }
        ac_outputs_free(&out);
    }
    ref.pool_pop(pool);
    drop(&bytes);
    free_paths(&want);
}

static void random_catalog(Str *s) {
    static const char *const languages[] = {"en", "fr", "de", "ja", "pt-BR"};
    static const char *const states[] = {"translated", "new", "needs_review"};
    static const char *const specs[] = {"d", "lld", ".2f", "u", "05d", "@"};
    puts_(s, "{'sourceLanguage':'en','version':'1.0','strings':{");
    for (unsigned k = 0; k < 60; ++k) {
        putf(s, "%s'key %u':{", k ? "," : "", k);
        if (rnd(5) == 0) puts_(s, "'extractionState':'manual',");
        puts_(s, "'localizations':{");
        unsigned kind = rnd(6), emitted = 0;
        const char *spec = specs[rnd(5)];
        for (unsigned l = 0; l < COUNT(languages); ++l) {
            if (rnd(3) == 0) continue;
            const char *state = states[rnd(COUNT(states))];
            putf(s, "%s'%s':{", emitted++ ? "," : "", languages[l]);
#define RANDOM_UNIT "'stringUnit':{'state':'%s','value':'"
            switch (kind) {
            case 0: putf(s, RANDOM_UNIT "v%u'}", state, rnd(9)); break;
            case 1: putf(s, RANDOM_UNIT "%%@ v%u %%%s'}", state, rnd(9), specs[rnd(6)]); break;
            case 2: {
                static const char *const forms[] = {"zero", "one", "two", "few", "many"};
                bool positional = rnd(2);
                puts_(s, "'variations':{'plural':{");
                for (unsigned f = 0; f < COUNT(forms); ++f)
                    if (rnd(2)) putf(s, "'%s':{" RANDOM_UNIT "%s%%%s x%u'}},", forms[f], state, positional ? "%@ " : "", spec, f);
                putf(s, "'other':{" RANDOM_UNIT "%s%%%s'}}}}", state, positional ? "%@ " : "", spec);
                break;
            }
            case 3:
                puts_(s, "'variations':{'device':{");
                putf(s, "'mac':{" RANDOM_UNIT "m%u'}}", state, rnd(9));
                if (rnd(2)) putf(s, ",'iphone':{'variations':{'plural':{'other':{" RANDOM_UNIT "%%%s'}}}}}", state, spec);
                if (rnd(2)) putf(s, ",'other':{" RANDOM_UNIT "o%u'}}", state, rnd(9));
                puts_(s, "}}");
                break;
            case 4:
                putf(s, "'stringSet':{'state':'%s','values':[", rnd(3) ? "translated" : "needs_review");
                for (uint32_t n = rnd(4); n; --n) putf(s, "'s%u'%s", rnd(9), n > 1 ? "," : "");
                puts_(s, "]}");
                break;
            default:
                putf(s, RANDOM_UNIT "%%@ %%#@first@ %%#@second@'},'substitutions':{", state);
                for (unsigned n = 0; n < 2; ++n)
                    putf(s, "%s'%s':{'argNum':%u,'formatSpecifier':'%s','variations':{'plural':{'one':{" RANDOM_UNIT "%%arg a'}},"
                            "'other':{" RANDOM_UNIT "%%arg b%u'}}}}}", n ? "," : "", n ? "second" : "first", n + 2, spec, state, state, rnd(9));
                putc_(s, '}');
            }
            putc_(s, '}');
        }
        puts_(s, "}}");
    }
    puts_(s, "}}");
    for (size_t i = 0; i < s->n; ++i) if (s->p[i] == '\'') s->p[i] = '"';
}

static void check_catalogs(void) {
    Str json = {0};
    AcOutputs out;
    AcError err;
    make_dir(at("catalogs"));

    size_t matched = 0;
    for (size_t i = 0; i < COUNT(fixtures); ++i) {
        reset(&json);
        put_quoted(&json, fixtures[i].json);
        if (verify) compare_catalog(fixtures[i].line, fixtures[i].name, &json);
        if (!CHECK_ROW(fixtures[i].line, compile_catalog(fixtures[i].line, fixtures[i].name, &json, &out, &err),
                       "%s: rejected: %s", fixtures[i].name, err.message)) continue;
        size_t expected = 0;
        for (size_t b = 0; b < COUNT(built); ++b) {
            const char *file = strchr(built[b].path, '/') + 1;
            size_t length = strlen(fixtures[i].name);
            if (strncmp(file, fixtures[i].name, length) || file[length] != '.') continue;
            ++expected;
            const AcOutput *item = NULL;
            for (size_t k = 0; k < out.count && !item; ++k) if (!strcmp(out.items[k].path, built[b].path)) item = &out.items[k];
            if (!CHECK_ROW(fixtures[i].line, item != NULL, "%s is missing", built[b].path)) continue;
            uint64_t hash = 0xcbf29ce484222325u;
            for (size_t k = 0; k < item->contents.size; ++k) hash = (hash ^ item->contents.data[k]) * 0x100000001b3u;
            matched += CHECK_ROW(fixtures[i].line, item->contents.size == built[b].size && hash == built[b].hash,
                                 "%s: %zu bytes differ from the built file of %zu", built[b].path, item->contents.size, built[b].size);
        }
        CHECK_ROW(fixtures[i].line, out.count == expected, "%s: %zu files, not %zu", fixtures[i].name, out.count, expected);
        /* A catalog is one JSON object, so no proper prefix of it is valid. */
        AcOutputs part;
        Str prefix = json;
        for (prefix.n = 0; i < 6 && prefix.n < json.n; ++prefix.n)
            if (!CHECK_ROW(fixtures[i].line, !compile_catalog(fixtures[i].line, "prefix", &prefix, &part, &err),
                           "%s: first %zu bytes accepted", fixtures[i].name, prefix.n)) ac_outputs_free(&part);
        ac_outputs_free(&out);
    }
    CHECKF(matched == COUNT(built), "%zu of %zu built files match", matched, COUNT(built));

    reset(&json);
    puts_(&json, "{'sourceLanguage':'en','version':'1.0','strings':{");
    for (size_t i = 0; i < COUNT(rules); ++i) { if (i) putc_(&json, ','); puts_(&json, rules[i]); }
    puts_(&json, "}}");
    Str rules_json = {0};
    put_quoted(&rules_json, json.p);
    compare_catalog(__LINE__, "rules", &rules_json);
    drop(&rules_json);
    reset(&json);
    /* The reference takes null as absent for optional keys, though not for bodies. */
    put_quoted(&json, CATALOG("en", "'a':{'comment':null,'localizations':{'en':" U("v") "}},'b':{'extractionState':null,"
        "'shouldTranslate':null,'generatesSymbol':null},'c':{'localizations':{'en':null,'fr':" U("w") "}},"
        "'d':{'localizations':{'en':{'substitutions':null,'stringUnit':{'state':'translated','value':'x'}}}}"));
    compare_catalog(__LINE__, "nulls", &json);
    reset(&json);
    put_quoted(&json, languages_json);
    compare_catalog(__LINE__, "languages", &json);
    reset(&json);
    puts_(&json, "{\"sourceLanguage\":\"en\",\"version\":\"1.0\",\"strings\":{");
    for (size_t i = 0; i < COUNT(odd_languages); ++i)
        putf(&json, "%s\"%s\":{\"localizations\":{\"%s\":{\"stringUnit\":{\"state\":\"translated\",\"value\":\"v\"}}}}",
             i ? "," : "", odd_languages[i], odd_languages[i]);
    puts_(&json, "}}");
    compare_catalog(__LINE__, "odd_languages", &json);
    /* The source language is also written under the name it was given. */
    static const Catalog sources[] = {
        {__LINE__, "source_iw", CATALOG("iw", "'k':{'localizations':{'iw':" U("a") ",'fr':" U("b") "}},'m':{'extractionState':'manual'}")},
        {__LINE__, "source_hans", CATALOG("zh_hans", "'k':{'localizations':{'zh_hans':" U("a") "}},'m':{'extractionState':'manual'}")},
        {__LINE__, "source_wide", CATALOG("\xe6\x97\xa5\xe6\x9c\xac", "'k':{'localizations':{'\xe6\x97\xa5\xe6\x9c\xac':" U("a") "}}")},
    };
    for (size_t i = 0; i < COUNT(sources); ++i) {
        reset(&json);
        put_quoted(&json, sources[i].json);
        compare_catalog(sources[i].line, sources[i].name, &json);
    }
    for (int i = 0; i < (verify ? 40 : 4); ++i) {
        char name[32];
        snprintf(name, sizeof(name), "random%d", i);
        rng = 0x1234567890abcdefull * (uint64_t)(i + 1);
        reset(&json);
        random_catalog(&json);
        compare_catalog(__LINE__, name, &json);
    }

    for (int set = 0; set < 2; ++set) {
        const Catalog *list = set ? refused_catalogs : bad_catalogs;
        for (size_t i = 0; i < (set ? COUNT(refused_catalogs) : COUNT(bad_catalogs)); ++i) {
            reset(&json);
            put_quoted(&json, list[i].json);
            if (!CHECK_ROW(list[i].line, !compile_catalog(list[i].line, "Bad", &json, &out, &err), "%s: accepted", list[i].name))
                ac_outputs_free(&out);
            if (!strcmp(list[i].name, "two fallbacks")) CHECKF(strstr(err.message, "fallback"), "two fallbacks: %s", err.message);
            CHECK_ROW(list[i].line, !ac_xcstrings_compile(json.p, json.n, "Bad", &out, NULL), "%s: accepted without err", list[i].name);
            if (!verify || set) continue;
            write_file(at("catalogs/Bad.xcstrings"), json.p, json.n);
            CHECK_ROW(list[i].line, shell("'%s' compile '%s/catalogs/Bad.xcstrings' -o '%s/catalogs' >/dev/null 2>&1", tool, root, root) != 0,
                      "%s: xcstringstool accepts this", list[i].name);
        }
    }
    static const char broken[] = "{\"sourceLanguage\": \"en\",\n\"version\": \"1.0\",\n \"strings\": @}";
    CHECK(!ac_xcstrings_compile(broken, sizeof(broken) - 1, "T", &out, &err));
    CHECKF(err.status == AC_ERR_SYNTAX && err.line == 3 && err.column == 13, "catalog error at %u:%u", err.line, err.column);
    drop(&json);
}

/* ---- inputs built to cost far more than their size -------------------------- */

static void open_text(Str *s, const char *text) { puts_(s, "{\"stringUnit\":{\"state\":\"x\",\"value\":\""); puts_(s, text); }

static void check_limited(int line, const char *name, const Str *json, bool accepted) {
    AcOutputs out;
    AcError err;
    clock_t start = clock();
    bool ok = ac_xcstrings_compile(json->p, json->n, "T", &out, &err);
    double spent = (double)(clock() - start) / CLOCKS_PER_SEC;
    CHECK_ROW(line, ok == accepted, "%s: %s", name, ok ? "accepted" : err.message);
    if (!ok) CHECK_ROW(line, err.status == AC_ERR_LIMIT, "%s: status %d, %s", name, (int)err.status, err.message);
    /* Generous: these take hundredths of a second, and minutes when the work is quadratic. */
    CHECK_ROW(line, spent < 2.5, "%s: %.1f seconds for %zu bytes", name, spent, json->n);
    if (ok) ac_outputs_free(&out);
}

static void put_chain(Str *s, unsigned length, bool leaf_first) {
    reset(s);
    puts_(s, "{\"sourceLanguage\":\"en\",\"version\":\"1.0\",\"strings\":{\"k\":{\"localizations\":{\"en\":");
    open_text(s, "");
    putf(s, "%%#@s%06u@\"},\"substitutions\":{", length - 1);
    for (unsigned k = 0; k < length; ++k) {
        unsigned i = leaf_first ? k : length - 1 - k;
        putf(s, "%s\"s%06u\":", k ? "," : "", i);
        open_text(s, i ? "x " : "leaf");
        if (i) putf(s, "%%#@s%06u@", i - 1);
        puts_(s, "\"}}");
    }
    puts_(s, "}}}}}}");
}

/* Runs on a thread with the default half megabyte of stack. */
static void *check_chains(void *unused) {
    (void)unused;
    Str json = {0};
    for (int leaf_first = 0; leaf_first < 2; ++leaf_first) {
        put_chain(&json, 100, leaf_first);
        check_limited(__LINE__, "short chain", &json, true);
        put_chain(&json, 20000, leaf_first);
        check_limited(__LINE__, leaf_first ? "long chain, leaf first" : "long chain, leaf last", &json, false);
    }
    drop(&json);
    return NULL;
}

static void check_limits(void) {
    static const char head[] = "{\"sourceLanguage\":\"en\",\"version\":\"1.0\",\"strings\":{\"";
    Str json = {0};
    pthread_t thread;
    if (pthread_create(&thread, NULL, check_chains, NULL)) die("pthread_create");
    pthread_join(thread, NULL);

    /* Every "%(" shares one ")" and the digits behind it. */
    for (int numbered = 0; numbered < 2; ++numbered) {
        reset(&json);
        puts_(&json, head);
        puts_(&json, "k\":{\"localizations\":{\"en\":");
        open_text(&json, "");
        repeat(&json, numbered ? "%1$(" : "%(", 200000);
        putc_(&json, ')');
        repeat(&json, "1", 200000);
        puts_(&json, "\"}}}}}}");
        check_limited(__LINE__, "labels without an end", &json, true);
    }

    /* Plurals without a number make the key be read again, once for each. */
    enum { PLURALS = 8000 };
    reset(&json);
    puts_(&json, head);
    puts_(&json, "%lld");
    repeat(&json, "%%", 200000);
    puts_(&json, "\":{\"localizations\":{\"en\":");
    open_text(&json, "x\"}},\"fr\":");
    open_text(&json, "");
    for (int i = 0; i < PLURALS; ++i) putf(&json, "%%%d$#@s%d@", i + 1, i);
    puts_(&json, "\"},\"substitutions\":{");
    for (int i = 0; i < PLURALS; ++i) {
        putf(&json, "%s\"s%d\":{\"variations\":{\"plural\":{\"other\":", i ? "," : "", i);
        open_text(&json, "\"}}}}}");
    }
    puts_(&json, "}}}}}}");
    check_limited(__LINE__, "one long key, many plurals", &json, false);

    /* Every %arg asks for a member that sits behind many others. */
    enum { MEMBERS = 80000 };
    reset(&json);
    puts_(&json, head);
    puts_(&json, "k\":{\"extractionState\":\"manual\",\"localizations\":{\"en\":");
    open_text(&json, "%#@a@\"},\"substitutions\":{\"a\":{");
    for (int i = 0; i < MEMBERS; ++i) putf(&json, "\"x%d\":0,", i);
    puts_(&json, "\"argNum\":1,\"formatSpecifier\":\"lld\",\"variations\":{\"plural\":{\"other\":");
    open_text(&json, "");
    repeat(&json, "%arg", MEMBERS);
    puts_(&json, "\"}}}}}}}}},\"q\":{\"localizations\":{\"fr\":");
    open_text(&json, "q\"}}}}}}");
    check_limited(__LINE__, "many arguments, many members", &json, true);

    /* One long key goes into the table of every language. */
    reset(&json);
    puts_(&json, head);
    repeat(&json, "k", 100000);
    puts_(&json, "\":{\"localizations\":{");
    for (int i = 0; i < 2000; ++i) {
        putf(&json, "%s\"q%c%c-%c%c\":", i ? "," : "", 'a' + i % 20, 'a' + i / 20 % 20, 'A' + i / 400, 'A');
        open_text(&json, "\"}}");
    }
    puts_(&json, "}}}}");
    check_limited(__LINE__, "one long key, many languages", &json, false);
    drop(&json);
}

/* ---- .strings entry point ------------------------------------------------- */

static bool compile_strings(int line, const char *name, const void *data, size_t n, AcBuffer *out, AcError *err) {
    uint8_t *exact = malloc(n ? n : 1);
    if (!exact) die("out of memory");
    if (n) memcpy(exact, data, n);
    memset(out, JUNK, sizeof(*out));
    memset(err, JUNK, sizeof(*err));
    bool ok = ac_strings_compile(exact, n, out, err);
    free(exact);
    if (!ok) {
        check_error(line, name, err);
        CHECK_ROW(line, zeroed(out, sizeof(*out)), "%s: output not zeroed on failure", name);
    }
    return ok;
}

static void check_strings(void) {
    static const Row rows[] = {
        OK(strings_table), OK("/* only a comment */\n"), OK(" "), OK("\"a\" = \"b\";"), OK("{a = b;}"),
        OK("\xff\xfe\"\0a\0\"\0=\0\"\0\xe9\0\"\0;\0"), OK("<plist><dict><key>a</key><string>b</string></dict></plist>"),
        NO("(a, b)"), NO("\"just a string\""), NO("<00>"), NO("<plist><array/></plist>"), NO("<plist><true/></plist>"),
        NO("\"a\" = \"b\""), NO("\"a\" = ;"), NO("\"a\" = \"\xff\";"), NO("<plist><dict>"),
    };
    AcBuffer out;
    AcError err;
    for (size_t i = 0; i < COUNT(rows); ++i) {
        const Row *r = &rows[i];
        bool ok = compile_strings(r->line, "strings", r->text, r->size, &out, &err);
        CHECK_ROW(r->line, ok == (r->expect == ACCEPT), "%s %s", ok ? "accepted" : err.message, show(r->text, r->size));
        if (!ok) continue;
        void *pool = ref.pool_push();
        char why[900] = "";
        CHECK_ROW(r->line, same(ref_plist(out.data, out.size), ref_any(r->text, r->size), why, sizeof(why)), "strings%s", why);
        ref.pool_pop(pool);
        batch_add(r->line, "strings", r->text, r->size, &out);
        /* An already compiled table is accepted again. */
        AcBuffer again;
        if (CHECK_ROW(r->line, compile_strings(r->line, "strings", out.data, out.size, &again, &err), "binary table: %s", err.message))
            ac_buffer_free(&again);
        ac_buffer_free(&out);
    }
    static const char broken[] = "\"a\" = \"b\";\n\"c\" = @;";
    CHECK(!compile_strings(__LINE__, "strings", broken, sizeof(broken) - 1, &out, &err));
    CHECKF(err.status == AC_ERR_SYNTAX && err.line == 2 && err.column == 7, "strings error at %u:%u", err.line, err.column);
    CHECK(!compile_strings(__LINE__, "strings", "(a)", 3, &out, &err) && err.status == AC_ERR_TYPE);
}

/* ---- arguments, NULL err, files -------------------------------------------- */

static bool file_is(const char *path, const char *text) {
    Str s = {0};
    bool equal = read_file(path, &s) && s.n == strlen(text) && !memcmp(s.p, text, s.n);
    drop(&s);
    return equal;
}

static void check_arguments(void) {
    static const char text[] = "{\"a\":1}", bad[] = "[1", catalog[] = "{\"sourceLanguage\":\"en\",\"version\":\"1\",\"strings\":{}}";
    AcBuffer out;
    AcOutputs outputs;
    AcError err;
#define REFUSES(call) do { \
        memset(&err, JUNK, sizeof(err)); \
        CHECK(!(call)); \
        CHECKF(err.status == AC_ERR_ARGUMENT, "status %d from %s", (int)err.status, #call); \
        CHECK(memchr(err.message, 0, sizeof(err.message)) && err.line == 0); \
    } while (0)
    memset(&out, JUNK, sizeof(out));
    memset(&outputs, JUNK, sizeof(outputs));
    REFUSES(ac_plist_compile(NULL, 5, AC_INPUT_AUTO, &out, &err));
    CHECK(zeroed(&out, sizeof(out)));
    REFUSES(ac_plist_compile(text, 7, AC_INPUT_AUTO, NULL, &err));
    REFUSES(ac_plist_compile(text, 7, (AcInputFormat)99, &out, &err));
    REFUSES(ac_strings_compile(NULL, 5, &out, &err));
    REFUSES(ac_strings_compile(text, 7, NULL, &err));
    REFUSES(ac_xcstrings_compile(NULL, 5, "T", &outputs, &err));
    CHECK(zeroed(&outputs, sizeof(outputs)));
    REFUSES(ac_xcstrings_compile(catalog, sizeof(catalog) - 1, NULL, &outputs, &err));
    REFUSES(ac_xcstrings_compile(catalog, sizeof(catalog) - 1, "T", NULL, &err));
    REFUSES(ac_plist_compile_file(NULL, at("x"), AC_INPUT_AUTO, &err));
    REFUSES(ac_plist_compile_file(at("x"), NULL, AC_INPUT_AUTO, &err));
    REFUSES(ac_strings_compile_file(NULL, at("x"), &err));
    REFUSES(ac_strings_compile_file(at("x"), NULL, &err));
    REFUSES(ac_stage_lproj(NULL, at("x"), NULL, &err));
    REFUSES(ac_stage_lproj(at("x"), NULL, NULL, &err));

    memset(&out, JUNK, sizeof(out));
    CHECK(!ac_plist_compile(bad, 2, AC_INPUT_AUTO, &out, NULL) && zeroed(&out, sizeof(out)));
    memset(&out, JUNK, sizeof(out));
    CHECK(!ac_plist_compile(bad, 2, AC_INPUT_JSON, &out, NULL) && zeroed(&out, sizeof(out)));
    memset(&out, JUNK, sizeof(out));
    CHECK(!ac_plist_compile("<a", 2, AC_INPUT_XML, &out, NULL) && zeroed(&out, sizeof(out)));
    memset(&out, JUNK, sizeof(out));
    CHECK(!ac_plist_compile("bplist00", 8, AC_INPUT_BINARY, &out, NULL) && zeroed(&out, sizeof(out)));
    memset(&out, JUNK, sizeof(out));
    CHECK(!ac_strings_compile("a = ", 4, &out, NULL) && zeroed(&out, sizeof(out)));
    CHECK(!ac_strings_compile_file(at("missing"), at("x"), NULL) && !ac_stage_lproj(at("missing"), at("x"), NULL, NULL));
    CHECK(ac_plist_compile(text, 7, AC_INPUT_AUTO, &out, NULL));
    ac_buffer_free(&out);
    memset(&out, 0, sizeof(out));
    ac_buffer_free(&out);
    CHECK(ac_xcstrings_compile(catalog, sizeof(catalog) - 1, "T", &outputs, NULL) && outputs.count == 0);
    ac_outputs_free(&outputs);
    memset(&outputs, 0, sizeof(outputs));
    ac_outputs_free(&outputs);
}

static void check_files(void) {
    AcBuffer memory;
    AcError err;
    Str bytes = {0};
    make_dir(at("files"));
    write_file(at("files/Info.plist"), info_plist, sizeof(info_plist) - 1);
    CHECK(ac_plist_compile(info_plist, sizeof(info_plist) - 1, AC_INPUT_AUTO, &memory, &err));
#define SAME_AS_MEMORY(path) CHECKF(read_file(path, &bytes) && bytes.n == memory.size && \
        !memcmp(bytes.p, memory.data, memory.size), "%s differs from the in-memory result", path)
    CHECK(ac_plist_compile_file(at("files/Info.plist"), at("files/out.plist"), AC_INPUT_AUTO, &err));
    SAME_AS_MEMORY(at("files/out.plist"));
    CHECK(ac_plist_compile_file(at("files/Info.plist"), at("files/out.plist"), AC_INPUT_XML, NULL));
    SAME_AS_MEMORY(at("files/out.plist"));
    struct stat st;
    CHECK(!stat(at("files/out.plist"), &st) && (st.st_mode & 0444) == 0444);

    /* A reader holding the old file, or a second link to it, never sees the new bytes. */
    write_text(at("files/old"), "old contents");
    write_text(at("files/victim"), "victim");
    CHECK(!link(at("files/old"), at("files/linked")) && !symlink("victim", at("files/alias")));
    int fd = open(at("files/old"), O_RDONLY);
    CHECK(ac_plist_compile_file(at("files/Info.plist"), at("files/old"), AC_INPUT_AUTO, &err));
    char old[32] = "";
    CHECK(fd >= 0 && read(fd, old, sizeof(old) - 1) == 12 && !strcmp(old, "old contents"));
    close(fd);
    CHECK(file_is(at("files/linked"), "old contents"));
    SAME_AS_MEMORY(at("files/old"));
    CHECK(ac_plist_compile_file(at("files/Info.plist"), at("files/alias"), AC_INPUT_AUTO, &err));
    CHECK(file_is(at("files/victim"), "victim"));
    CHECK(!lstat(at("files/alias"), &st) && S_ISREG(st.st_mode));

    /* Failure leaves the output alone. */
    write_text(at("files/bad.plist"), "<plist>\n<dict>\n<nope/></dict></plist>");
    write_text(at("files/keep"), "keep");
    CHECK(!ac_plist_compile_file(at("files/bad.plist"), at("files/keep"), AC_INPUT_XML, &err));
    CHECKF(err.status == AC_ERR_SYNTAX && err.line == 3, "status %d line %u", (int)err.status, err.line);
    CHECK(file_is(at("files/keep"), "keep"));
    CHECK(!ac_plist_compile_file(at("files/missing"), at("files/keep"), AC_INPUT_AUTO, &err) && err.status == AC_ERR_IO);
    CHECK(!ac_strings_compile_file(at("files/missing"), at("files/keep"), &err) && err.status == AC_ERR_IO);
    CHECK(!ac_plist_compile_file(at("files"), at("files/keep"), AC_INPUT_AUTO, &err) && err.status == AC_ERR_IO);
    CHECK(!ac_plist_compile_file(at("files/Info.plist"), at("files/none/out"), AC_INPUT_AUTO, &err) && err.status == AC_ERR_IO);
    CHECK(file_is(at("files/keep"), "keep"));

    /* In place. */
    CHECK(ac_plist_compile_file(at("files/Info.plist"), at("files/Info.plist"), AC_INPUT_AUTO, &err));
    SAME_AS_MEMORY(at("files/Info.plist"));
    ac_buffer_free(&memory);

    write_file(at("files/L.strings"), strings_table, sizeof(strings_table) - 1);
    CHECK(ac_strings_compile(strings_table, sizeof(strings_table) - 1, &memory, &err));
    CHECK(ac_strings_compile_file(at("files/L.strings"), at("files/L.out"), &err));
    SAME_AS_MEMORY(at("files/L.out"));
    ac_buffer_free(&memory);
    write_text(at("files/L.strings"), "(array)");
    CHECK(!ac_strings_compile_file(at("files/L.strings"), at("files/L.out"), &err) && err.status == AC_ERR_TYPE);

    static const char *const left[] = {"Info.plist", "L.out", "L.strings", "alias", "bad.plist", "keep", "linked", "old", "out.plist", "victim"};
    Paths files = list_files(at("files"));
    CHECKF(files.count == COUNT(left), "%zu files left behind, expected %zu", files.count, COUNT(left));
    for (size_t i = 0; i < files.count && i < COUNT(left); ++i) CHECKF(!strcmp(files.items[i], left[i]), "unexpected file %s", files.items[i]);
    free_paths(&files);
    drop(&bytes);
}

/* ---- staging ---------------------------------------------------------------- */

static void check_tree(int line, const char *base, const char *const *want, size_t count) {
    Paths have = list_files(base);
    for (size_t i = 0, k = 0; i < count || k < have.count;) {
        int order = i == count ? 1 : k == have.count ? -1 : strcmp(want[i], have.items[k]);
        CHECK_ROW(line, order == 0, order < 0 ? "%s was not staged" : "%s should not be staged", order < 0 ? want[i] : have.items[k]);
        i += order <= 0;
        k += order >= 0;
    }
    free_paths(&have);
}

/* The staged file is a binary table that decodes like its source. */
static void check_staged(int line, const char *staged, const char *source, size_t n) {
    Str bytes = {0};
    struct stat st;
    void *pool = ref.pool_push();
    CHECK_ROW(line, !lstat(staged, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0444) == 0444, "%s is not a readable file", staged);
    if (CHECK_ROW(line, read_file(staged, &bytes) && bytes.n >= 42 && !memcmp(bytes.p, "bplist00", 8), "%s is not binary", staged)) {
        char why[900] = "";
        CHECK_ROW(line, same(ref_plist(bytes.p, bytes.n), ref_any(source, n), why, sizeof(why)), "%s%s", staged, why);
        batch_add(line, "staged table", NULL, 0, &(AcBuffer){(uint8_t *)bytes.p, bytes.n});
    }
    ref.pool_pop(pool);
    drop(&bytes);
}

typedef struct { const char *path; size_t size; uint64_t hash; } Built;

static uint64_t fnv(const void *data, size_t n) {
    uint64_t hash = 0xcbf29ce484222325u;
    for (size_t i = 0; i < n; ++i) hash = (hash ^ ((const uint8_t *)data)[i]) * 0x100000001b3u;
    return hash;
}

static void check_built(int line, const char *bundle, const Built *list, size_t count) {
    Str bytes = {0};
    for (size_t i = 0; i < count; ++i) {
        char path[1200];
        snprintf(path, sizeof(path), "%s/%s", bundle, list[i].path);
        CHECK_ROW(line, read_file(path, &bytes) && bytes.n == list[i].size && fnv(bytes.p, bytes.n) == list[i].hash,
                  "%s: %zu bytes differ from the built file of %zu", list[i].path, bytes.n, list[i].size);
    }
    drop(&bytes);
}

/* What an application build makes of the same source tree. */
static const Built staged_bytes[] = {
    {"Base.lproj/Comment.strings", 42, 0x92c8a40eed2c0081u},
    {"Base.lproj/Zero.strings", 42, 0x92c8a40eed2c0081u},
    {"en.lproj/Alias.strings", 51, 0x5fff2d12a7f40ad0u},
    {"en.lproj/Catalog.strings", 52, 0xe3da74e7c34ebb66u},
    {"en.lproj/Catalog.stringsdict", 223, 0x5453718ba282931cu},
    {"en.lproj/Empty.stringsdict", 42, 0x92c8a40eed2c0081u},
    {"en.lproj/Localizable.strings", 212, 0x369ce501b24dfa14u},
    {"en.lproj/Localizable.stringsdict", 95, 0x71c1f427d6c88300u},
    {"en.lproj/Order.strings", 103, 0x3dba8408e4b4de9au},
    {"en.lproj/Settings.plist", 123, 0xb6488f5055ad2a41u},
    {"fr.lproj/Catalog.strings", 51, 0x4fa12c7ff72cb8e9u},
    {"fr.lproj/Localizable.strings", 51, 0x5fff2d12a7f40ad0u},
    {"ja.lproj/Catalog.strings", 53, 0xe619f408abbb4515u},
    {"pt_BR.lproj/Name With Space.strings", 50, 0xf1305e65b2cba43au},
};

static const char stage_dict[] = "<plist><dict><key>%d items</key><dict><key>NSStringLocalizedFormatKey</key>"
    "<string>%#@n@</string></dict></dict></plist>";
/* Keys out of order, values that share objects, and a negative zero, which a build turns into zero. */
static const char stage_plist[] = "<plist><dict><key>q</key><string>w</string><key>w</key><integer>1</integer><key>\xc3\xa9</key>"
    "<string>\xc3\xa9</string><key>e</key><real>-0.0</real><key>r</key><array><string>w</string><true/><true/></array><key>t</key>"
    "<dict><key>z</key><false/><key>a</key><dict/></dict><key>y</key><array/><key>u</key><integer>1</integer></dict></plist>";
static const char stage_order[] = "\"b\" = \"\xc3\xa9\";\n\"\xc3\xa9\" = \"a\";\n\"a\" = \"b\";\n\"\xd0\xb6\" = \"\xd0\xb6\";\n\"Z\" = \"z\";\n"
    "\"e\xcc\x81x\" = \"1\";\n\"f\" = \"2\";\n\"ez\" = \"1\";\n";
static const char stage_wide[] = "\xff\xfe\"\0a\0\"\0=\0\"\0\xe9\0\"\0;\0";

static void check_staging(void) {
    Str json = {0}, bytes = {0};
    AcStageStats stats;
    AcError err = {0};
    make_dir(at("src"));
    static const char *const directories[] = {"en.lproj", "en.lproj/sub", "fr.lproj", "Base.lproj", "pt_BR.lproj", "outside"};
    for (size_t i = 0; i < COUNT(directories); ++i) make_dir(at("src/%s", directories[i]));
    write_file(at("src/en.lproj/Localizable.strings"), strings_table, sizeof(strings_table) - 1);
    write_text(at("src/en.lproj/Localizable.stringsdict"), stage_dict);
    write_text(at("src/en.lproj/notes.txt"), "not = compiled;\n");
    write_text(at("src/en.lproj/data.json"), "{\"a\": 1}");
    write_text(at("src/en.lproj/none.dat"), "");
    write_text(at("src/en.lproj/.DS_Store"), "junk");
    write_text(at("src/en.lproj/sub/Deep.strings"), "\"deep\" = \"yes\";");
    write_file(at("src/en.lproj/sub/raw.bin"), "\0\1\2\xff", 4);
    write_file(at("src/fr.lproj/Localizable.strings"), stage_wide, sizeof(stage_wide) - 1);
    write_text(at("src/Base.lproj/Comment.strings"), "/* nothing here */\n");
    write_text(at("src/Base.lproj/Zero.strings"), "");
    write_text(at("src/pt_BR.lproj/Name With Space.strings"), "a = b;");
    write_text(at("src/outside/linked.txt"), "through a link");
    write_text(at("src/en.lproj/Empty.stringsdict"), "");
    write_text(at("src/en.lproj/Upper.STRINGS"), "\"up\" = \"per\";");
    write_text(at("src/en.lproj/Settings.plist"), stage_plist);
    write_file(at("src/en.lproj/Order.strings"), stage_order, sizeof(stage_order) - 1);
    write_text(at("src/en.lproj/run.sh"), "#!/bin/sh\n");
    CHECK(!chmod(at("src/en.lproj/run.sh"), 0755));
    static const char *const ignored[] = {".git", ".svn", ".hg", "CVS"};
    for (size_t i = 0; i < COUNT(ignored); ++i) {
        make_dir(at("src/en.lproj/%s", ignored[i]));
        write_text(at("src/en.lproj/%s/file", ignored[i]), "not a resource");
        make_dir(at("src/%s", ignored[i]));
        make_dir(at("src/%s/xx.lproj", ignored[i]));
        write_text(at("src/%s/xx.lproj/file", ignored[i]), "not a resource");
    }
    CHECK(ac_strings_compile_file(at("src/fr.lproj/Localizable.strings"), at("src/fr.lproj/Binary.strings"), &err));
    CHECK(!symlink("notes.txt", at("src/en.lproj/alias.txt")) && !symlink("../fr.lproj/Localizable.strings", at("src/en.lproj/Alias.strings")));
    reset(&json);
    put_quoted(&json, CATALOG("en", "'k':{'localizations':{'en':" U("one") ",'fr':" U("un") ",'ja':" U("ichi") "}},"
                              ENTRY("n", PLURAL("%d a", "%d b"))));
    write_file(at("src/Catalog.xcstrings"), json.p, json.n);

    static const char *const staged[] = {
        "Base.lproj/Comment.strings", "Base.lproj/Zero.strings", "en.lproj/Alias.strings", "en.lproj/Catalog.strings",
        "en.lproj/Catalog.stringsdict", "en.lproj/Empty.stringsdict", "en.lproj/Localizable.strings",
        "en.lproj/Localizable.stringsdict", "en.lproj/Order.strings", "en.lproj/Settings.plist", "en.lproj/Upper.STRINGS", "en.lproj/alias.txt",
        "en.lproj/data.json", "en.lproj/none.dat", "en.lproj/notes.txt", "en.lproj/run.sh", "en.lproj/sub/Deep.strings",
        "en.lproj/sub/raw.bin", "fr.lproj/Binary.strings", "fr.lproj/Catalog.strings", "fr.lproj/Localizable.strings",
        "ja.lproj/Catalog.strings", "pt_BR.lproj/Name With Space.strings",
    };
    for (int round = 0; round < 3; ++round) {
        /* The second pass replaces every file, the third leaves unrelated ones alone. */
        ino_t before = 0;
        int fd = -1;
        struct stat st;
        if (round) {
            CHECK(!stat(at("app/en.lproj/notes.txt"), &st));
            before = st.st_ino;
            fd = open(at("app/en.lproj/Localizable.strings"), O_RDONLY);
        }
        if (round == 2) write_text(at("app/Keep.txt"), "keep");
        memset(&stats, JUNK, sizeof(stats));
        memset(&err, 0, sizeof(err));
        if (!CHECKF(ac_stage_lproj(at("src"), at("app"), round == 1 ? NULL : &stats, &err), "staging: %s", err.message)) break;
        if (round == 2) {
            CHECK(file_is(at("app/Keep.txt"), "keep"));
            unlink(at("app/Keep.txt"));
        }
        check_tree(__LINE__, at("app"), staged, COUNT(staged));
        check_staged(__LINE__, at("app/en.lproj/Localizable.strings"), strings_table, sizeof(strings_table) - 1);
        check_staged(__LINE__, at("app/en.lproj/Localizable.stringsdict"), stage_dict, sizeof(stage_dict) - 1);
        check_staged(__LINE__, at("app/en.lproj/sub/Deep.strings"), "deep = yes;", 11);
        check_staged(__LINE__, at("app/en.lproj/Alias.strings"), stage_wide, sizeof(stage_wide) - 1);
        check_staged(__LINE__, at("app/fr.lproj/Localizable.strings"), stage_wide, sizeof(stage_wide) - 1);
        check_staged(__LINE__, at("app/fr.lproj/Binary.strings"), stage_wide, sizeof(stage_wide) - 1);
        check_staged(__LINE__, at("app/Base.lproj/Comment.strings"), "{}", 2);
        check_staged(__LINE__, at("app/Base.lproj/Zero.strings"), "{}", 2);
        check_staged(__LINE__, at("app/pt_BR.lproj/Name With Space.strings"), "a = b;", 6);
        check_staged(__LINE__, at("app/en.lproj/Catalog.strings"), "k = one;", 8);
        check_staged(__LINE__, at("app/fr.lproj/Catalog.strings"), "k = un;", 7);
        check_staged(__LINE__, at("app/ja.lproj/Catalog.strings"), "k = ichi;", 9);
        check_staged(__LINE__, at("app/en.lproj/Empty.stringsdict"), "{}", 2);
        check_staged(__LINE__, at("app/en.lproj/Upper.STRINGS"), "up = per;", 9);
        check_staged(__LINE__, at("app/en.lproj/Order.strings"), stage_order, sizeof(stage_order) - 1);
        check_built(__LINE__, at("app"), staged_bytes, COUNT(staged_bytes));
        CHECK(!stat(at("app/en.lproj/run.sh"), &st) && (st.st_mode & 0777) == 0755 && file_is(at("app/en.lproj/run.sh"), "#!/bin/sh\n"));
        CHECK(!stat(at("app/en.lproj/notes.txt"), &st) && (st.st_mode & 0777) == 0644);
        CHECK(file_is(at("app/en.lproj/notes.txt"), "not = compiled;\n") && file_is(at("app/en.lproj/alias.txt"), "not = compiled;\n"));
        CHECK(!lstat(at("app/en.lproj/alias.txt"), &st) && S_ISREG(st.st_mode));
        CHECK(file_is(at("app/en.lproj/data.json"), "{\"a\": 1}") && file_is(at("app/en.lproj/none.dat"), ""));
        CHECK(read_file(at("app/en.lproj/sub/raw.bin"), &bytes) && bytes.n == 4 && !memcmp(bytes.p, "\0\1\2\xff", 4));
        if (round != 1) {
            CHECKF(stats.outputs == COUNT(staged), "stats.outputs %u", stats.outputs);
            CHECKF(stats.catalogs == 1, "stats.catalogs %u", stats.catalogs);
            CHECKF(stats.copied == 6, "stats.copied %u", stats.copied);
            CHECKF(stats.strings == 10, "stats.strings %u", stats.strings);
            CHECKF(stats.plists == 3, "stats.plists %u", stats.plists);
        }
        if (round) {
            CHECK(!stat(at("app/en.lproj/notes.txt"), &st) && st.st_ino != before);
            char head[9] = "";
            CHECK(fd >= 0 && read(fd, head, 8) == 8 && !strcmp(head, "bplist00"));
            close(fd);
        }
    }

    /* Links planted at the destination are replaced, never written through. */
    write_text(at("victim"), "victim");
    unlink(at("app/en.lproj/notes.txt"));
    unlink(at("app/en.lproj/Localizable.strings"));
    CHECK(!symlink(at("victim"), at("app/en.lproj/notes.txt")) && !link(at("victim"), at("app/en.lproj/Localizable.strings")));
    CHECKF(ac_stage_lproj(at("src"), at("app"), NULL, &err), "staging over links: %s", err.message);
    CHECK(file_is(at("victim"), "victim") && file_is(at("app/en.lproj/notes.txt"), "not = compiled;\n"));
    check_tree(__LINE__, at("app"), staged, COUNT(staged));

    /* Nor is a link in place of a directory; whatever it leads to stays as it was. */
    remove_tree(at("app/en.lproj"));
    make_dir(at("elsewhere"));
    CHECK(!symlink("../elsewhere", at("app/en.lproj")));
    CHECK(!ac_stage_lproj(at("src"), at("app"), &stats, &err) && err.status == AC_ERR_IO);
    check_tree(__LINE__, at("elsewhere"), NULL, 0);
    unlink(at("app/en.lproj"));
    /* A write that fails takes its temporary file along. */
    remove_tree(at("app"));
    make_dir(at("app"));
    make_dir(at("app/Base.lproj"));
    make_dir(at("app/Base.lproj/Comment.strings"));
    CHECK(!ac_stage_lproj(at("src"), at("app"), &stats, &err) && err.status == AC_ERR_IO);
    check_tree(__LINE__, at("app"), NULL, 0);
    CHECK(!ac_plist_compile_file(at("src/en.lproj/Settings.plist"), at("app/Base.lproj"), AC_INPUT_AUTO, &err));
    check_tree(__LINE__, at("app"), NULL, 0);
    /* One language is not a source tree. */
    CHECK(!ac_stage_lproj(at("src/en.lproj"), at("app"), &stats, &err) && err.status == AC_ERR_ARGUMENT);

    /* A bundle inside the source tree is not input, however often it is staged. */
    make_dir(at("inside"));
    make_dir(at("inside/en.lproj"));
    write_text(at("inside/en.lproj/a.txt"), "a");
    static const char *const inside[] = {"build/en.lproj/a.txt", "en.lproj/a.txt"};
    for (int round = 0; round < 3; ++round) {
        CHECKF(ac_stage_lproj(at("inside"), at("inside/build"), &stats, &err) && stats.outputs == 1, "bundle inside the source: %s", err.message);
        check_tree(__LINE__, at("inside"), inside, COUNT(inside));
    }

    /* Links that leave the source tree, and files that cannot be read, stop everything before the first write. */
    for (int unreadable = 0; unreadable < 2; ++unreadable) {
        CHECK(unreadable ? !unlink(at("inside/en.lproj/z.txt")) : !symlink(at("victim"), at("inside/en.lproj/z.txt")));
        if (unreadable) {
            write_text(at("inside/en.lproj/z.txt"), "z");
            CHECK(!chmod(at("inside/en.lproj/z.txt"), 0));
            if (!access(at("inside/en.lproj/z.txt"), R_OK)) break;      /* running as root */
        }
        CHECK(!ac_stage_lproj(at("inside"), at("untouched"), &stats, &err) && err.status == AC_ERR_IO);
        CHECKF(unreadable || strstr(err.message, "outside"), "link out of the tree: %s", err.message);
        CHECKF(access(at("untouched"), F_OK), "a bundle was begun with a bad source file (%d)", unreadable);
    }

    /* Source trees that must be refused, each built on its own. "../../evil" would land in the test's root. */
    static const struct { int line; const char *name, *directory, *file, *text; uint32_t at; AcStatus status; } broken[] = {
        {__LINE__, "syntax error", "en.lproj", "en.lproj/L.strings", "\"a\" = \"b\";\n\"c\" = @;", 2, AC_ERR_SYNTAX},
        {__LINE__, "dictionary syntax error", "en.lproj", "en.lproj/L.stringsdict", "<plist>\n<dict>\n<x/></dict></plist>", 3, AC_ERR_SYNTAX},
        {__LINE__, "bad catalog", "en.lproj", "C.xcstrings", "{\n\n@", 3, AC_ERR_SYNTAX},
        {__LINE__, "catalog inside a language", "en.lproj", "en.lproj/C.xcstrings", CATALOG("en", ""), 0, AC_OK},
        {__LINE__, "language that climbs", "en.lproj", "C.xcstrings", CATALOG("en", "'k':{'localizations':{'../../evil':" U("x") "}}"), 0, AC_OK},
        {__LINE__, "language that is a path", "en.lproj", "C.xcstrings", CATALOG("en", "'k':{'localizations':{'a/evil':" U("x") "}}"), 0, AC_OK},
        {__LINE__, "catalog and table of one name", "en.lproj", "L.xcstrings", CATALOG("en", ENTRY("k", U("x"))), 0, AC_OK},
        {__LINE__, "catalog and dictionary of one name", "en.lproj", "D.xcstrings", CATALOG("en", ENTRY("k", U("x"))), 0, AC_OK},
    };
    make_dir(at("esc"));
    for (size_t i = 0; i < COUNT(broken); ++i) {
        remove_tree(at("bad"));
        remove_tree(at("esc/badapp"));
        make_dir(at("bad"));
        make_dir(at("bad/%s", broken[i].directory));
        write_text(at("bad/en.lproj/L.strings"), "a = b;");
        write_text(at("bad/en.lproj/D.stringsdict"), "{}");
        write_text(at("bad/en.lproj/z.txt"), "z");
        reset(&json);
        if (strstr(broken[i].file, ".xcstrings")) put_quoted(&json, broken[i].text);
        else puts_(&json, broken[i].text);
        write_file(at("bad/%s", broken[i].file), json.p, json.n);
        memset(&err, JUNK, sizeof(err));
        if (!CHECK_ROW(broken[i].line, !ac_stage_lproj(at("bad"), at("esc/badapp"), &stats, &err), "%s was staged", broken[i].name)) continue;
        check_error(broken[i].line, broken[i].name, &err);
        CHECK_ROW(broken[i].line, zeroed(&stats, sizeof(stats)), "%s: stats not zeroed", broken[i].name);
        if (broken[i].at)
            CHECK_ROW(broken[i].line, err.line == broken[i].at && err.status == broken[i].status, "%s: status %d at line %u: %s",
                      broken[i].name, (int)err.status, err.line, err.message);
        /* Whatever was finished before the error is whole; no temporary files, nothing outside. */
        Paths files = list_files(at("esc/badapp"));
        for (size_t k = 0; k < files.count; ++k) {
            const char *f = files.items[k];
            CHECK_ROW(broken[i].line, !strcmp(f, "en.lproj/L.strings") || !strcmp(f, "en.lproj/D.stringsdict") || !strcmp(f, "en.lproj/z.txt") ||
                      !strcmp(f, "en.lproj/D.strings"), "%s: left %s behind", broken[i].name, f);
        }
        free_paths(&files);
        CHECK_ROW(broken[i].line, access(at("evil.lproj"), F_OK) && access(at("esc/evil.lproj"), F_OK), "%s: escaped the bundle", broken[i].name);
        CHECK_ROW(broken[i].line, !ac_stage_lproj(at("bad"), at("esc/badapp"), NULL, NULL), "%s was staged without err", broken[i].name);
    }

    /* Directory loops and dangling links end, one way or the other, without endless output. */
    remove_tree(at("bad"));
    remove_tree(at("esc/badapp"));
    make_dir(at("bad"));
    make_dir(at("bad/en.lproj"));
    write_text(at("bad/en.lproj/L.strings"), "a = b;");
    CHECK(!symlink(".", at("bad/en.lproj/loop")) && !symlink("..", at("bad/en.lproj/up")));
    ac_stage_lproj(at("bad"), at("esc/badapp"), NULL, &err);
    Paths files = list_files(at("esc/badapp"));
    CHECKF(files.count < 20, "%zu files from a directory loop", files.count);
    free_paths(&files);
    unlink(at("bad/en.lproj/loop"));
    unlink(at("bad/en.lproj/up"));
    CHECK(!symlink("nowhere", at("bad/en.lproj/gone.strings")));
    remove_tree(at("esc/badapp"));
    if (ac_stage_lproj(at("bad"), at("esc/badapp"), NULL, &err)) CHECK(access(at("esc/badapp/en.lproj/gone.strings"), F_OK));

    CHECK(!ac_stage_lproj(at("missing"), at("esc/badapp"), &stats, &err) && err.status == AC_ERR_IO);
    CHECK(!ac_stage_lproj(at("victim"), at("esc/badapp"), &stats, &err) && err.status == AC_ERR_IO);
    CHECK(!ac_stage_lproj(at("src"), at("victim"), &stats, &err) && err.status == AC_ERR_IO && file_is(at("victim"), "victim"));
    make_dir(at("nothing"));
    CHECK(ac_stage_lproj(at("nothing"), at("none"), &stats, &err) && zeroed(&stats, sizeof(stats)));
    drop(&json);
    drop(&bytes);
}

/* ---- concurrent calls ---------------------------------------------------------- */

typedef struct {
    pthread_t thread;
    uint64_t hash;
    bool ok;
} Worker;

static uint64_t hash_bytes(uint64_t hash, const AcBuffer *b) {
    for (size_t i = 0; i < b->size; ++i) hash = (hash ^ b->data[i]) * 0x100000001b3u;
    return hash;
}
static char *thread_catalog;

static void *work(void *context) {
    Worker *w = context;
    for (int i = 0; i < 40; ++i) {
        AcBuffer a = {0}, b = {0}, c = {0};
        AcOutputs d = {0};
        AcError err;
        w->ok &= ac_plist_compile(info_plist, sizeof(info_plist) - 1, AC_INPUT_AUTO, &a, NULL);
        w->ok &= ac_plist_compile(info_json, sizeof(info_json) - 1, AC_INPUT_AUTO, &b, NULL);
        w->ok &= ac_strings_compile(strings_table, sizeof(strings_table) - 1, &c, NULL);
        w->ok &= ac_xcstrings_compile(thread_catalog, strlen(thread_catalog), "T", &d, NULL);
        w->hash = hash_bytes(hash_bytes(hash_bytes(i ? w->hash : 1, &a), &b), &c);
        for (size_t k = 0; k < d.count; ++k) w->hash = hash_bytes(w->hash, &d.items[k].contents);
        ac_buffer_free(&a);
        ac_buffer_free(&b);
        ac_buffer_free(&c);
        ac_outputs_free(&d);
        w->ok &= !ac_plist_compile("[1", 2, AC_INPUT_AUTO, &a, &err) && err.line == 1;
    }
    return NULL;
}

static void check_threads(void) {
    Worker workers[4] = {0};
    Str json = {0};
    put_quoted(&json, fixtures[12].json);
    thread_catalog = json.p;
    for (size_t i = 0; i < COUNT(workers); ++i) {
        workers[i].ok = true;
        if (pthread_create(&workers[i].thread, NULL, work, &workers[i])) die("pthread_create");
    }
    for (size_t i = 0; i < COUNT(workers); ++i) pthread_join(workers[i].thread, NULL);
    for (size_t i = 0; i < COUNT(workers); ++i)
        CHECKF(workers[i].ok && workers[i].hash == workers[0].hash, "thread %zu disagrees", i);
    drop(&json);
}

/* ---- main ----------------------------------------------------------------------- */

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--judge")) return judge_serve();
    const char *flag = getenv("ASSET_TEST_VERIFY"), *base = getenv("TMPDIR");
    verify = flag && *flag == '1';
    bool timing = getenv("ASSET_TEST_TIMING") != NULL;
    /* Allocator diagnostics are for this process; the reference tools would print about them. */
    unsetenv("MallocStackLogging");
    unsetenv("MallocStackLoggingNoCompact");
    unsetenv("DYLD_INSERT_LIBRARIES");
    char template[900];
    snprintf(template, sizeof(template), "%s/asset_compile.XXXXXX", base && *base && strlen(base) < 800 ? base : "/tmp");
    if (!mkdtemp(template) || !realpath(template, root)) die("mkdtemp");
    umask(022);
    judge_start();
    ref_open();
    make_dir(at("batch"));
    if (shell("xcrun --find xcstringstool >'%s/tool' 2>/dev/null", root)) die("xcstringstool not found");
    Str path = {0};
    if (!read_file(at("tool"), &path) || path.n < 2 || path.n >= sizeof(tool)) die("xcstringstool not found");
    memcpy(tool, path.p, path.n - 1);
    drop(&path);

    static const struct { const char *name; void (*run)(void); } groups[] = {
        {"xml", check_xml}, {"text", check_text}, {"json", check_json}, {"formats", check_formats},
        {"boundaries", check_boundaries}, {"depth", check_depth}, {"truncation", check_truncation},
        {"positions", check_positions}, {"binary", check_binary}, {"random", check_random},
        {"strings", check_strings}, {"arguments", check_arguments}, {"files", check_files}, {"limits", check_limits},
        {"staging", check_staging}, {"threads", check_threads},
    };
    double last = seconds();
    for (size_t i = 0; i <= COUNT(groups) + 1; ++i) {
        unsigned before = checks, failed = failures;
        if (i < COUNT(groups)) groups[i].run();
        else if (i == COUNT(groups)) check_catalogs();
        else batch_run();
        double now = seconds();
        if (timing) fprintf(stderr, "%-11s %7u checks %5u failed %.3fs\n", i < COUNT(groups) ? groups[i].name :
                            i == COUNT(groups) ? "catalogs" : "plutil", checks - before, failures - failed, now - last);
        last = now;
    }
    judge_stop();
    if (!getenv("ASSET_TEST_KEEP")) remove_tree(root);
    else fprintf(stderr, "kept %s\n", root);
    if (failures) {
        fprintf(stderr, "asset_compile: %u of %u checks failed\n", failures, checks);
        return 1;
    }
    printf("asset_compile: %u checks passed\n", checks);
    return 0;
}
