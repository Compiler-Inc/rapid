#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "rapidc_build.h"
#include "macro_build.h"
#include "pkg_graph.h"
#include "build_cache.h"
#include "dsym_emit.h"
#include "app_bundle.h"
#include "asset_compile.h"
#include "car_compile.h"
#include "fs_gen.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct RbUnit {
    const PgTarget *target;
    const char *name, *object, *module;
    const char *host_object, *host_module, *macro_bin;
    PgStrings sources, objects;
    PgStrings host_sources, host_objects;
    size_t *macro_deps;
    size_t macro_dep_count;
    BCDigest key, host_key;
    bool selected, host_selected, is_macro, host_needed;
} RbUnit;

typedef struct RbResource {
    AbFile file;
    const char *source; /* the input that produced it, for diagnostics */
} RbResource;

typedef struct RbCtx {
    RbOptions o;
    RbResult *r;
    PgGraph *g;
    PgPlan plan;
    size_t *host_plan;
    size_t host_plan_count;
    RbUnit *units; /* indexed like g->targets */
    size_t entry;
    const char *root, *stage, *modules, *host_modules, *macro_dir, *name;
    const char *host_sdk, *host_sdk_version, *host_sdk_image, *host_minos;
    bool is_macos;
    BuildCache *cache;
    RbResource *resources;
    size_t resource_count;
    BCDigest manifest, config, host_config, product_key; /* config includes the manifest and the tools */
    bool have_product_key;
    const char *dylib_path;
    BCBytes dylib_bytes;
    struct RbAlloc *allocations;
} RbCtx;

static void rb_digest_hex(const uint8_t *d, size_t n, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = hex[d[i] >> 4];
        out[i * 2 + 1] = hex[d[i] & 15u];
    }
    out[n * 2] = '\0';
}

static bool rb_read_small(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0 || (size_t)n >= cap - 1) return false;
    buf[n] = '\0';
    return true;
}

static bool rb_write_atomic_text(const char *path, const char *text) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t len = strlen(text), off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}

static bool rb_stat_stamp(const char *path, char out[192]) {
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    snprintf(out, 192, "%ju/%ju/%jd/%jd/%ld", (uintmax_t)st.st_dev,
             (uintmax_t)st.st_ino, (intmax_t)st.st_size, (intmax_t)st.st_mtimespec.tv_sec,
             st.st_mtimespec.tv_nsec);
    return true;
}

static bool rb_remove(const char *path);
static bool rb_mkdir_tree(const char *path) {
    if (!path || !*path) return false;
    char buf[PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return false;
    memcpy(buf, path, len + 1);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    return mkdir(buf, 0755) == 0 || errno == EEXIST;
}

static bool rb_skel_lookup(const char *cache_dir, const char *prefix, const uint8_t key[32],
                           char skel_app[PATH_MAX], char skel_gen[PATH_MAX], bool *hit) {
    *hit = false;
    if (!cache_dir || !*cache_dir) return false;
    char h16[17];
    rb_digest_hex(key, 8, h16);
    char sdir[PATH_MAX];
    int n0 = snprintf(sdir, sizeof(sdir), "%s/skeletons", cache_dir);
    int n1 = snprintf(skel_app, PATH_MAX, "%s/skeletons/%s.%s.app", cache_dir, prefix, h16);
    int n2 = snprintf(skel_gen, PATH_MAX, "%s/skeletons/%s.%s.gen", cache_dir, prefix, h16);
    if (n0 < 0 || (size_t)n0 >= sizeof(sdir) || n1 < 0 || (size_t)n1 >= PATH_MAX ||
        n2 < 0 || (size_t)n2 >= PATH_MAX) return false;
    if (!rb_mkdir_tree(sdir)) return false;
    struct stat st;
    if (stat(skel_app, &st) != 0 || !S_ISDIR(st.st_mode)) return true;
    char want[128];
    if (!rb_read_small(skel_gen, want, sizeof(want))) return true;
    uint8_t got_d[32];
    if (!fs_gen_output(skel_app, got_d)) return true;
    char got[65];
    rb_digest_hex(got_d, 32, got);
    if (strcmp(want, got) == 0) *hit = true;
    return true;
}

static void rb_skel_store(const char *src_app, const char *skel_app, const char *skel_gen,
                          const char *main_exe_name) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", skel_app, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return;
    rb_remove(tmp);
    if (!fs_clone_tree(src_app, tmp)) { rb_remove(tmp); return; }
    char pbuf[PATH_MAX];
    if (main_exe_name && *main_exe_name) {
        if (snprintf(pbuf, sizeof(pbuf), "%s/%s", tmp, main_exe_name) < (int)sizeof(pbuf))
            unlink(pbuf);
    }
    if (snprintf(pbuf, sizeof(pbuf), "%s/_CodeSignature", tmp) < (int)sizeof(pbuf))
        rb_remove(pbuf);
    uint8_t gen_d[32];
    if (!fs_gen_output(tmp, gen_d)) { rb_remove(tmp); return; }
    struct stat st;
    bool exists = (lstat(skel_app, &st) == 0);
    if (!fs_swap_or_rename(tmp, skel_app, exists)) { rb_remove(tmp); return; }
    if (exists) rb_remove(tmp);
    char hex[65];
    rb_digest_hex(gen_d, 32, hex);
    rb_write_atomic_text(skel_gen, hex);
}

static void rb_hash_file_digest(const char *path, BCDigest *state) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) { close(fd); return; }
    uint8_t *buf = (st.st_size > 0) ? malloc((size_t)st.st_size) : NULL;
    if (st.st_size > 0 && !buf) { close(fd); return; }
    size_t off = 0, sz = (size_t)st.st_size;
    bool ok = true;
    while (off < sz) {
        ssize_t r = read(fd, buf + off, sz - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (r == 0) { ok = false; break; }
        off += (size_t)r;
    }
    close(fd);
    if (ok) {
        BCDigest pair[2] = {*state, bc_sha256(buf ? buf : (const uint8_t *)"", sz)};
        *state = bc_sha256(pair, sizeof(pair));
    }
    free(buf);
}

/* Common operations. Strings and buffers live through the build. */
static bool rb_error(RbCtx *c, RbStatus code, const char *fmt, ...);
static void *rb_alloc(RbCtx *c, size_t bytes);
static char *rb_fmt(RbCtx *c, const char *fmt, ...);
static const char *rb_join(RbCtx *c, const char *base, const char *path);
static void *rb_grow(RbCtx *c, void *items, size_t count, size_t size);
static bool rb_add(RbCtx *c, PgStrings *strings, const char *item);
static bool rb_read(RbCtx *c, const char *path, BCBytes *bytes);
static bool rb_write(RbCtx *c, const char *path, BCBytes bytes);
static bool rb_run(RbCtx *c, const PgStrings *args, RbStatus on_error);
static bool rb_setting_active(const RbCtx *c, const PgSetting *setting);
static void rb_mix(BCDigest *state, const char *text);
static const char *rb_find_tool(RbCtx *c, const char *tool);
static bool rb_link_settings(RbCtx *c, const PgTarget *t, PgStrings *args);

static bool is_rapid_bin(const char *path) {
    if (!path || !*path) return false;
    const char *slash = strrchr(path, '/');
    return strcmp(slash ? slash + 1 : path, "rapid") == 0;
}

static bool rapid_self_path(char *out, size_t cap) {
    char exe[PATH_MAX];
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) return false;
    if (!realpath(exe, out)) {
        size_t n = strlen(exe);
        if (n >= cap) return false;
        memcpy(out, exe, n + 1);
    }
    return is_rapid_bin(out);
}

/* BUILD UTILITIES */

typedef struct RbAlloc {
    struct RbAlloc *next;
    max_align_t data[];
} RbAlloc;

const char *rb_status_string(RbStatus code) {
    switch (code) {
        case RB_OK: return "success";
        case RB_INVALID: return "invalid build options";
        case RB_MANIFEST: return "invalid build graph";
        case RB_UNSUPPORTED: return "unsupported build input";
        case RB_IO: return "file operation failed";
        case RB_MEMORY: return "out of memory";
        case RB_CACHE: return "artifact cache failed";
        case RB_COMPILE: return "compilation failed";
        case RB_LINK: return "link failed";
        case RB_DEBUG: return "debug companion failed";
        case RB_PACKAGE: return "application packaging failed";
        case RB_TIMEOUT: return "tool timed out";
    }
    return "unknown build error";
}

static double rb_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec * 0.000001;
}

static bool rb_error(RbCtx *c, RbStatus code, const char *fmt, ...) {
    if (c->r->status == RB_OK) {
        c->r->status = code;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(c->r->message, sizeof(c->r->message), fmt, ap);
        va_end(ap);
    }
    return false;
}

static void *rb_alloc(RbCtx *c, size_t bytes) {
    if (bytes > SIZE_MAX - sizeof(RbAlloc)) {
        rb_error(c, RB_MEMORY, "build allocation too large");
        return NULL;
    }
    RbAlloc *block = calloc(1, sizeof(*block) + (bytes ? bytes : 1));
    if (!block) { rb_error(c, RB_MEMORY, "out of memory"); return NULL; }
    block->next = c->allocations;
    c->allocations = block;
    return block->data;
}

static char *rb_fmt(RbCtx *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (len < 0) { rb_error(c, RB_INVALID, "invalid string length"); return NULL; }
    char *s = rb_alloc(c, (size_t)len + 1);
    if (s) {
        va_start(ap, fmt);
        vsnprintf(s, (size_t)len + 1, fmt, ap);
        va_end(ap);
    }
    return s;
}

static const char *rb_join(RbCtx *c, const char *base, const char *path) {
    if (!base || !path) { rb_error(c, RB_INVALID, "missing path"); return NULL; }
    if (!*base || *path == '/') return path;
    if (!*path || !strcmp(path, ".")) return base;
    return rb_fmt(c, "%s%s%s", base, base[strlen(base) - 1] == '/' ? "" : "/", path);
}

/* Make room for one more item. Capacities are powers of two. */
static void *rb_grow(RbCtx *c, void *items, size_t count, size_t size) {
    if (count & (count - 1)) return items;
    if (count > SIZE_MAX / 2 / size) {
        rb_error(c, RB_MEMORY, "too many build items");
        return NULL;
    }
    void *grown = rb_alloc(c, (count ? count * 2 : 1) * size);
    if (grown && count) memcpy(grown, items, count * size);
    return grown;
}

static bool rb_add(RbCtx *c, PgStrings *strings, const char *item) {
    if (!item) return rb_error(c, RB_INVALID, "missing argument");
    size_t n = strings->count;
    if (!n || !(n & (n - 1))) {
        if (n > SIZE_MAX / 2 / sizeof(*strings->items))
            return rb_error(c, RB_MEMORY, "too many arguments");
        const char **items = rb_alloc(c, (n ? n * 2 : 1) * sizeof(*items));
        if (!items) return false;
        if (n) memcpy(items, strings->items, n * sizeof(*items));
        strings->items = items;
    }
    strings->items[strings->count++] = item;
    return true;
}

static bool rb_read(RbCtx *c, const char *path, BCBytes *bytes) {
    *bytes = (BCBytes){0};
    if (!path) return rb_error(c, RB_INVALID, "missing input path");
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return rb_error(c, RB_IO, "cannot open %s: %s", path, strerror(errno));
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uintmax_t)st.st_size >= SIZE_MAX) {
        close(fd);
        return rb_error(c, RB_IO, "expected regular file: %s", path);
    }
    size_t size = (size_t)st.st_size;
    uint8_t *buf = rb_alloc(c, size + 1);
    if (!buf) { close(fd); return false; }
    for (size_t pos = 0; pos < size;) {
        size_t want = size - pos;
        ssize_t n = read(fd, buf + pos, want > INT_MAX ? INT_MAX : want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); return rb_error(c, RB_IO, "cannot read %s", path); }
        pos += (size_t)n;
    }
    close(fd);
    *bytes = (BCBytes){buf, size};
    return true;
}

static bool rb_write(RbCtx *c, const char *path, BCBytes bytes) {
    if (!path) return rb_error(c, RB_INVALID, "missing output path");
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return rb_error(c, RB_IO, "cannot create %s: %s", path, strerror(errno));
    size_t pos = 0;
    while (pos < bytes.size) {
        size_t want = bytes.size - pos;
        ssize_t n = write(fd, (const uint8_t *)bytes.data + pos, want > INT_MAX ? INT_MAX : want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pos += (size_t)n;
    }
    if (close(fd) || pos != bytes.size) return rb_error(c, RB_IO, "cannot write %s", path);
    return true;
}

static bool rb_setting_active(const RbCtx *c, const PgSetting *setting) {
    if (setting->configuration && *setting->configuration &&
        strcasecmp(c->o.configuration, setting->configuration)) return false;
    if (setting->condition && strstr(setting->condition, "platforms:") &&
        !strstr(setting->condition, c->is_macos ? ".macOS" : ".iOS")) return false;
    return true;
}

extern char **environ;

/* Bound the whole compiler process group, including any child frontends. */
static bool rb_run(RbCtx *c, const PgStrings *args, RbStatus on_error) {
    if (!args->count || !args->items || args->count >= SIZE_MAX / sizeof(char *))
        return rb_error(c, RB_INVALID, "invalid tool invocation");
    char **argv = rb_alloc(c, (args->count + 1) * sizeof(*argv));
    if (!argv) return false;
    for (size_t i = 0; i < args->count; ++i) {
        argv[i] = (char *)args->items[i];
        if (c->o.verbose) fprintf(stderr, "%s%s", i ? " " : "", argv[i]);
    }
    if (c->o.verbose) fputc('\n', stderr);
    const char *log = rb_join(c, c->stage, "tool.log");
    if (!log) return false;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc) return rb_error(c, RB_IO, "cannot initialize spawn actions: %s", strerror(rc));
    rc = posix_spawnattr_init(&attr);
    if (rc) {
        posix_spawn_file_actions_destroy(&actions);
        return rb_error(c, RB_IO, "cannot initialize process attributes: %s", strerror(rc));
    }
    rc = posix_spawnattr_setpgroup(&attr, 0);
    if (!rc) rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    if (!rc) rc = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, log,
                                                   O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, STDERR_FILENO, STDOUT_FILENO);
    pid_t pid = -1;
    if (!rc) rc = posix_spawnp(&pid, argv[0], &actions, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (rc) return rb_error(c, on_error, "cannot start %s: %s", argv[0], strerror(rc));
    double deadline = rb_now() + 30000;
    int status = 0;
    struct timespec delay = {0, 100000};
    for (;;) {
        pid_t result = waitpid(pid, &status, WNOHANG);
        if (result == pid) break;
        if (result < 0 && errno != EINTR)
            return rb_error(c, on_error, "cannot wait for %s: %s", argv[0], strerror(errno));
        if (rb_now() >= deadline) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return rb_error(c, RB_TIMEOUT, "%s exceeded 30 seconds", argv[0]);
        }
        nanosleep(&delay, NULL);
        if (delay.tv_nsec < 1600000) delay.tv_nsec *= 2;
    }
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!ok || c->o.verbose) {
        char detail[768] = {0};
        FILE *file = fopen(log, "r");
        if (file) {
            size_t n;
            while ((n = fread(detail, 1, sizeof(detail) - 1, file))) {
                detail[n] = 0;
                if (c->o.verbose) fwrite(detail, 1, n, stderr);
                else break;
            }
            fclose(file);
        }
        if (!ok) return rb_error(c, on_error, "%s (%s %d): %s", argv[0],
                                 WIFEXITED(status) ? "exit" : "signal",
                                 WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status), detail);
    }
    return true;
}

static bool rb_directory(RbCtx *c, const char *path) {
    if (!path || !*path) return rb_error(c, RB_INVALID, "empty directory");
    char *copy = rb_fmt(c, "%s", path);
    if (!copy) return false;
    for (char *p = copy + 1;; ++p) {
        if (*p && *p != '/') continue;
        char end = *p;
        *p = 0;
        struct stat st;
        if ((mkdir(copy, 0755) && errno != EEXIST) || stat(copy, &st) || !S_ISDIR(st.st_mode))
            return rb_error(c, RB_IO, "cannot create directory %s", copy);
        if (!end) break;
        *p = end;
    }
    return true;
}

static const char *rb_absolute(RbCtx *c, const char *path) {
    char resolved[PATH_MAX];
    if (!path || !realpath(path, resolved)) {
        rb_error(c, RB_IO, "cannot resolve %s: %s", path ? path : "", strerror(errno));
        return NULL;
    }
    return rb_fmt(c, "%s", resolved);
}

static const char *rb_leaf(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* Cleanup is restricted to private staging trees. Do not follow symlinks. */
static bool rb_remove(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return !unlink(path);
    DIR *dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        size_t n = strlen(path) + strlen(entry->d_name) + 2;
        char *child = malloc(n);
        if (!child) { ok = false; break; }
        snprintf(child, n, "%s/%s", path, entry->d_name);
        if (!rb_remove(child)) ok = false;
        free(child);
    }
    closedir(dir);
    return ok && !rmdir(path);
}

/* SOURCE DISCOVERY */

typedef enum RdKind { RD_SOURCES, RD_GROUP, RD_PROCESS, RD_COPY } RdKind;

/* A processed string table. A catalog owns its table name in every language. */
typedef struct RdTable {
    const char *name, *source;
    bool catalog;
} RdTable;

typedef struct RdScan {
    RbCtx *c;
    RbUnit *unit;
    PgStrings *sources_out;
    PgStrings omit;
    RdKind kind;
    const char *base, *language;
    RdTable *tables;
    size_t table_count;
} RdScan;

static bool rd_suffix(const char *name, const char *suffix) {
    size_t n = strlen(name), m = strlen(suffix);
    return n >= m && !memcmp(name + n - m, suffix, m);
}

static bool rd_under(const char *path, const char *dir) {
    if (!dir || !*dir) return false;
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') --n;
    return !strncmp(path, dir, n) && (!path[n] || path[n] == '/' || n == 1);
}

/* Normalize harmless separators before comparing roots. Never let a parent
 * component cancel a directory, which could itself be a symbolic link. */
static const char *rd_path(RbCtx *c, const char *base, const char *relative) {
    if (!relative || *relative == '/' || strchr(relative, '\\') ||
        strstr(relative, "$(") || strstr(relative, "$" "{")) {
        rb_error(c, RB_MANIFEST, "Expected a project-relative path: %s", relative ? relative : "");
        return NULL;
    }
    size_t a = strlen(base), b = strlen(relative);
    if (a > SIZE_MAX - b - 2) {
        rb_error(c, RB_MEMORY, "Input path too long");
        return NULL;
    }
    char *out = rb_alloc(c, a + b + 2);
    if (!out) return NULL;
    memcpy(out, base, a);
    for (const char *p = relative; *p;) {
        if (*p == '/') { ++p; continue; }
        const char *start = p;
        while (*p && *p != '/') ++p;
        size_t n = (size_t)(p - start);
        if (n == 1 && *start == '.') continue;
        if (n == 2 && !memcmp(start, "..", 2)) {
            rb_error(c, RB_MANIFEST, "Parent traversal in input path: %s", relative);
            return NULL;
        }
        if (a && out[a - 1] != '/') out[a++] = '/';
        memcpy(out + a, start, n);
        a += n;
    }
    out[a] = 0;
    return out;
}

static int rd_order(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* In this ordering each directory immediately precedes all its children.
 * Collapse overlapping exclusions so only one candidate needs checking. */
static int rd_tree_order(const void *a, const void *b) {
    const unsigned char *x = (const unsigned char *)*(const char *const *)a;
    const unsigned char *y = (const unsigned char *)*(const char *const *)b;
    while (*x && *x == *y) { ++x; ++y; }
    if (!*x || !*y) return (int)*x - (int)*y;
    if (*x == '/') return -1;
    if (*y == '/') return 1;
    return (int)*x - (int)*y;
}

static void rd_index(PgStrings *roots) {
    if (roots->count < 2) return;
    qsort(roots->items, roots->count, sizeof(*roots->items), rd_tree_order);
    size_t n = 1;
    for (size_t i = 1; i < roots->count; ++i)
        if (!rd_under(roots->items[i], roots->items[n - 1])) roots->items[n++] = roots->items[i];
    roots->count = n;
}

static bool rd_omitted(const PgStrings *roots, const char *path) {
    size_t lo = 0, hi = roots->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (rd_tree_order(&roots->items[mid], &path) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo && rd_under(path, roots->items[lo - 1]);
}

static bool rd_metadata(const char *name) {
    if (*name == '.' || !strcmp(name, "Info.plist") || !strcmp(name, "Package.swift") ||
        !strcmp(name, "Package.resolved") || !strcmp(name, "project.pbxproj") ||
        !strcmp(name, "DerivedData") || !strcmp(name, "_CodeSignature") ||
        (!strncmp(name, "Package@", 8) && rd_suffix(name, ".swift"))) return true;
    const char *ext = strrchr(name, '.');
    if (!ext) return false;
    static const char *const skip[] = {
        ".xcodeproj", ".xcworkspace", ".xcconfig", ".entitlements", ".app", ".dSYM",
        ".ipa", ".framework", ".xcframework", ".xctest", ".o", ".a", ".dylib",
        ".swiftmodule", ".swiftinterface", ".swiftdoc", ".swiftdeps", ".rapidmod"
    };
    for (size_t i = 0; i < sizeof(skip) / sizeof(*skip); ++i)
        if (!strcmp(ext, skip[i])) return true;
    return false;
}

static bool rd_localized(const char *path) {
    const char *name = rb_leaf(path);
    return name - path > 7 && !memcmp(name - 7, ".lproj/", 7);
}

/* Processed files share a flat directory except for localization folders,
 * which only hold their immediate children. A copy rule keeps the declared
 * directory and all its descendants. */
static const char *rd_destination(const RdScan *scan, const char *path) {
    RbCtx *c = scan->c;
    const char *name = rb_leaf(path), *dest = name;
    if (scan->kind == RD_COPY && strcmp(path, scan->base)) {
        const char *folder = rb_leaf(scan->base);
        if (!strcmp(folder, "Resources") || !strcmp(folder, "Contents") || !*folder)
            dest = path + strlen(scan->base) + (*folder != 0);
        else dest = path + (folder - scan->base);
    }
    const char *p = path + strlen(c->root);
    while (*p == '/') ++p;
    const char *language = NULL;
    size_t length = 0;
    while (p < name) {
        const char *slash = strchr(p, '/');
        if (!slash) break;
        size_t n = (size_t)(slash - p);
        if (n > 6 && !memcmp(slash - 6, ".lproj", 6)) {
            if (p >= dest) return dest;
            language = p;
            length = n;
        } else if (scan->kind != RD_COPY) language = NULL;
        p = slash + 1;
    }
    if (language) return rb_fmt(c, "%.*s/%s", (int)length, language, dest);
    language = scan->language;
    if (!language || !*language) return dest;
    if (!strcmp(language, "base")) language = "Base";
    if (!strcmp(language, "default")) {
        language = pg_setting(c->g, scan->unit->target, "DEVELOPMENT_LANGUAGE", c->o.configuration);
        if (!language || !*language) language = "en";
    }
    if (strchr(language, '/') || strchr(language, '\\') || *language == '.') {
        rb_error(c, RB_MANIFEST, "Invalid localization name: %s", language);
        return NULL;
    }
    return rb_fmt(c, "%s%s/%s", language, rd_suffix(language, ".lproj") ? "" : ".lproj", dest);
}

/* RESOURCE COMPILATION */

static bool rb_asset_error(RbCtx *c, const char *source, const AcError *error) {
    /* Point at the start of a file that is invalid as a whole. */
    return rb_error(c, error->status == AC_ERR_MEMORY ? RB_MEMORY : RB_COMPILE, "%s:%u:%u: %s",
                    source, error->line ? (unsigned)error->line : 1u,
                    error->column ? (unsigned)error->column : 1u, error->message);
}

/* Convert a property list or string table that has already been read. Builds
 * accept an empty string table, but never an empty property list. */
static bool rb_binary(RbCtx *c, const char *source, BCBytes in, bool table, BCBytes *out) {
    AcBuffer buffer = {0};
    AcError error = {0};
    if (table && !in.size) in = (BCBytes){"\n", 1};
    bool ok = table ? ac_strings_compile(in.data, in.size, &buffer, &error)
                    : ac_plist_compile(in.data, in.size, AC_INPUT_AUTO, &buffer, &error);
    if (!ok) return rb_asset_error(c, source, &error);
    uint8_t *data = rb_alloc(c, buffer.size);
    if (data) memcpy(data, buffer.data, buffer.size);
    *out = (BCBytes){data, buffer.size};
    ac_buffer_free(&buffer);
    return data != NULL;
}

static bool rd_emit(RbCtx *c, const char *path, const char *source, BCBytes data) {
    RbResource *items = rb_grow(c, c->resources, c->resource_count, sizeof(*items));
    if (!items) return false;
    c->resources = items;
    items[c->resource_count++] = (RbResource){{path, {data.data, data.size}, 0644}, source};
    return true;
}

static bool rd_catalog(RbCtx *c, const char *path, const char *table, BCBytes in) {
    AcOutputs outputs = {0};
    AcError error = {0};
    if (!ac_xcstrings_compile(in.data, in.size, table, &outputs, &error))
        return rb_asset_error(c, path, &error);
    bool ok = true;
    for (size_t i = 0; ok && i < outputs.count; ++i) {
        const AcOutput *item = &outputs.items[i];
        const char *dest = rb_fmt(c, "%s", item->path);
        uint8_t *data = rb_alloc(c, item->contents.size);
        ok = dest && data;
        if (!ok) break;
        memcpy(data, item->contents.data, item->contents.size);
        ok = rd_emit(c, dest, path, (BCBytes){data, item->contents.size});
    }
    ac_outputs_free(&outputs);
    return ok;
}

/* Catalogs expand wherever they are processed. String tables and property
 * lists become binary in project targets only: application builds copy those
 * of a package unchanged. A copy rule never looks inside a file. */
static bool rd_resource(RdScan *scan, const char *path) {
    RbCtx *c = scan->c;
    const char *dest = rd_destination(scan, path);
    if (!dest) return false;
    if (!strcmp(dest, "Info.plist")) return true;
    BCBytes data;
    if (!rb_read(c, path, &data)) return false;
    const char *name = rb_leaf(path), *ext = strrchr(name, '.');
    if (scan->kind == RD_COPY || !ext) return rd_emit(c, dest, path, data);
    bool project = c->g->format == PG_PBX;
    bool catalog = !strcasecmp(ext, ".xcstrings");
    bool table = project && (!strcasecmp(ext, ".strings") || !strcasecmp(ext, ".stringsdict"));
    if (catalog || table) {
        RdTable *tables = rb_grow(c, scan->tables, scan->table_count, sizeof(*tables));
        const char *stem = rb_fmt(c, "%.*s", (int)(ext - name), name);
        if (!tables || !stem) return false;
        scan->tables = tables;
        tables[scan->table_count++] = (RdTable){stem, path, catalog};
        if (catalog) {
            if (rd_localized(path))
                return rb_error(c, RB_COMPILE, "%s:1:1: a string catalog cannot be inside a "
                                "localization directory", path);
            return rd_catalog(c, path, stem, data);
        }
    }
    if ((table || (project && !strcasecmp(ext, ".plist"))) &&
        !rb_binary(c, path, data, table, &data)) return false;
    return rd_emit(c, dest, path, data);
}

static int rd_table_order(const void *a, const void *b) {
    const RdTable *x = a, *y = b;
    int order = strcmp(x->name, y->name);
    if (!order) order = (int)y->catalog - (int)x->catalog;
    return order ? order : strcmp(x->source, y->source);
}

/* One target cannot define a table by a catalog and by anything else, even
 * when the two cover different languages. */
static bool rd_check_tables(const RdScan *scan) {
    if (scan->table_count < 2) return true;
    qsort(scan->tables, scan->table_count, sizeof(*scan->tables), rd_table_order);
    for (size_t i = 1; i < scan->table_count; ++i) {
        const RdTable *a = &scan->tables[i - 1], *b = a + 1;
        if (a->catalog && !strcmp(a->name, b->name))
            return rb_error(scan->c, RB_PACKAGE, "string table %s is defined by both %s and %s",
                            a->name, a->source, b->source);
    }
    return true;
}

static int rd_output_order(const void *a, const void *b) {
    const RbResource *x = a, *y = b;
    int order = strcasecmp(x->file.path, y->file.path);
    return order ? order : strcmp(x->source, y->source);
}

/* Products of all targets share one bundle on a case-insensitive volume. */
static bool rd_check_outputs(RbCtx *c) {
    if (c->resource_count < 2) return true;
    qsort(c->resources, c->resource_count, sizeof(*c->resources), rd_output_order);
    for (size_t i = 1; i < c->resource_count; ++i) {
        const RbResource *a = &c->resources[i - 1], *b = a + 1;
        if (!strcasecmp(a->file.path, b->file.path))
            return rb_error(c, RB_PACKAGE, "%s and %s both produce %s", a->source, b->source,
                            b->file.path);
    }
    return true;
}

static bool rd_file(RdScan *scan, const char *path, bool explicit_file) {
    RbCtx *c = scan->c;
    if (scan->kind == RD_COPY || scan->kind == RD_PROCESS) return rd_resource(scan, path);
    const char *ext = strrchr(rb_leaf(path), '.');
    if (ext && !strcmp(ext, ".swift"))
        return rb_add(c, scan->sources_out ? scan->sources_out : &scan->unit->sources, path);
    if (explicit_file || (ext && (!strcmp(ext, ".c") || !strcmp(ext, ".C") ||
        !strcmp(ext, ".m") || !strcmp(ext, ".mm") || !strcmp(ext, ".cc") ||
        !strcmp(ext, ".cpp") || !strcmp(ext, ".cxx") || !strcmp(ext, ".s") ||
        !strcmp(ext, ".S") || !strcmp(ext, ".metal"))))
        return rb_error(c, RB_UNSUPPORTED, "Expected a Swift source: %s", path);
    /* Packages need not declare catalogs and localized files. */
    if (scan->kind == RD_SOURCES && c->g->format == PG_SWIFT &&
        (rd_localized(path) || (ext && !strcasecmp(ext, ".xcstrings"))))
        return rd_resource(scan, path);
    if (scan->kind != RD_GROUP || !ext) return true;
    static const char *const ignored[] = {
        ".h", ".hh", ".hpp", ".hxx", ".inc", ".modulemap", ".pch", ".sh", ".py",
        ".rb", ".pl", ".command", ".xcfilelist", ".xcscheme", ".mobileprovision",
        ".cer", ".p12", ".key", ".pem"
    };
    for (size_t i = 0; i < sizeof(ignored) / sizeof(*ignored); ++i)
        if (!strcmp(ext, ignored[i])) return true;
    return rd_resource(scan, path);
}

static bool rd_walk(RdScan *scan, const char *path, unsigned depth) {
    RbCtx *c = scan->c;
    if (depth > 128) return rb_error(c, RB_MANIFEST, "Directory nesting limit exceeded: %s", path);
    if (rd_omitted(&scan->omit, path)) return true;
    struct stat st;
    if (!depth && strcmp(path, c->root)) {
        /* Explicit paths can name descendants without visiting their parents. */
        char *prefix = rb_fmt(c, "%s", path);
        if (!prefix) return false;
        char *part = prefix + strlen(c->root);
        if (*part == '/') ++part;
        for (char *slash; (slash = strchr(part, '/')) != NULL; part = slash + 1) {
            *slash = 0;
            if (rd_metadata(part)) return true;
            if (lstat(prefix, &st) || !S_ISDIR(st.st_mode))
                return rb_error(c, RB_IO, "Expected a directory without symlinks: %s", prefix);
            *slash = '/';
        }
    }
    /* A copied directory can be a resource bundle with its own Info.plist. */
    const char *leaf = rb_leaf(path);
    if (strcmp(path, c->root) && rd_metadata(leaf) &&
        !(depth && scan->kind == RD_COPY && !strcmp(leaf, "Info.plist"))) return true;
    if (lstat(path, &st)) return rb_error(c, RB_IO, "Cannot inspect %s: %s", path, strerror(errno));
    if (scan->kind != RD_COPY && rd_suffix(path, ".xcassets"))
        return rb_error(c, RB_UNSUPPORTED, "asset catalogs require compilation: %s", path);
    if (S_ISREG(st.st_mode)) return rd_file(scan, path, !depth && scan->kind == RD_SOURCES);
    if (!S_ISDIR(st.st_mode))
        return rb_error(c, RB_IO, "Symlink or special file in build inputs: %s", path);
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return rb_error(c, RB_IO, "Cannot open folder %s: %s", path, strerror(errno));
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return rb_error(c, RB_IO, "Cannot enumerate folder: %s", path);
    }
    /* Projects copy folder references and resource bundles as they are. */
    RdKind kind = scan->kind;
    const char *base = scan->base;
    if (c->g->format == PG_PBX && (kind == RD_PROCESS || (kind == RD_GROUP &&
        (rd_suffix(leaf, ".bundle") || rd_suffix(leaf, ".rtfd"))))) {
        scan->kind = RD_COPY;
        scan->base = path;
    }
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) ok = rb_error(c, RB_IO, "Cannot enumerate %s: %s", path, strerror(errno));
            break;
        }
        if (*entry->d_name == '.') continue;
        const char *child = rb_join(c, path, entry->d_name);
        if (!child || !rd_walk(scan, child, depth + 1)) { ok = false; break; }
    }
    scan->kind = kind;
    scan->base = base;
    closedir(dir);
    return ok;
}

static bool rb_collect_mode(RbCtx *c, RbUnit *u, bool host_only) {
    const PgTarget *t = u->target;
    bool package = c->g->format == PG_SWIFT;
    const char *base = package ? rd_path(c, c->root, t->path) : c->root;
    if (!base) return false;
    PgStrings *srcs = host_only ? &u->host_sources : &u->sources;
    RdScan scan = {.c = c, .unit = u, .sources_out = srcs};
    const char *outputs[] = {c->o.output_dir, c->o.cache_dir, c->stage, c->modules,
                             c->host_modules, c->macro_dir, c->o.info_plist, c->o.entitlements};
    for (size_t i = 0; i < sizeof(outputs) / sizeof(*outputs); ++i) {
        const char *path = outputs[i];
        if (path && rd_under(path, c->root) && strcmp(path, c->root) &&
            !rb_add(c, &scan.omit, path)) return false;
    }
    for (size_t i = 0; i < t->exclude.count; ++i) {
        const char *path = rd_path(c, base, t->exclude.items[i]);
        if (!path || !rb_add(c, &scan.omit, path)) return false;
    }
    rd_index(&scan.omit);

    /* Explicit resources take precedence over recursive source discovery
     * and synchronized groups, including source-looking files in a copy. */
    PgStrings resources = {0};
    if (!host_only) {
        for (size_t i = 0; i < t->resource_count; ++i) {
            const PgResource *r = t->resources + i;
            if (!r->path || !*r->path)
                return rb_error(c, RB_MANIFEST, "Empty resource path for %s", t->name);
            if (r->rule && !strcmp(r->rule, "copy")) scan.kind = RD_COPY;
            else if (r->rule && !strcmp(r->rule, "process")) scan.kind = RD_PROCESS;
            else return rb_error(c, RB_UNSUPPORTED, "Unsupported resource rule for %s", r->path);
            scan.base = rd_path(c, base, r->path);
            scan.language = r->localization;
            if (!scan.base || !rb_add(c, &resources, scan.base) || !rd_walk(&scan, scan.base, 0))
                return false;
        }
        for (size_t i = 0; i < resources.count; ++i)
            if (!rb_add(c, &scan.omit, resources.items[i])) return false;
        if (resources.count) rd_index(&scan.omit);
    }
    scan.language = NULL;

    scan.kind = RD_SOURCES;
    if (package && !t->explicit_sources) {
        if (!rd_walk(&scan, base, 0)) return false;
    } else {
        for (size_t i = 0; i < t->sources.count; ++i) {
            const char *path = rd_path(c, base, t->sources.items[i]);
            if (!path || !rd_walk(&scan, path, 0)) return false;
        }
    }
    PgStrings groups = {0};
    for (size_t i = 0; i < t->groups.count; ++i) {
        const char *path = rd_path(c, base, t->groups.items[i]);
        if (!path || !rb_add(c, &groups, path)) return false;
    }
    rd_index(&groups);
    scan.kind = RD_GROUP;
    for (size_t i = 0; i < groups.count; ++i)
        if (!rd_walk(&scan, groups.items[i], 0)) return false;

    if (!srcs->count) return rb_error(c, RB_MANIFEST, "No Swift sources for %s", t->name);
    qsort(srcs->items, srcs->count, sizeof(*srcs->items), rd_order);
    size_t n = 1;
    for (size_t i = 1; i < srcs->count; ++i)
        if (strcmp(srcs->items[i], srcs->items[n - 1]))
            srcs->items[n++] = srcs->items[i];
    srcs->count = n;
    return host_only || rd_check_tables(&scan);
}

static bool rb_collect(RbCtx *c, RbUnit *u) {
    return rb_collect_mode(c, u, false);
}

/* MODULE COMPILATION */

/* A script can mention @main in comments and literals. Only an attribute
 * outside those regions changes the parsing mode of the entry module. */
static bool rb_main_attribute(BCBytes bytes) {
    const unsigned char *s = bytes.data;
    size_t n = bytes.size;
    for (size_t i = 0; i < n;) {
        if (n - i >= 2 && s[i] == '/' && s[i + 1] == '/') {
            i += 2;
            while (i < n && s[i] != '\n' && s[i] != '\r') i++;
        } else if (n - i >= 2 && s[i] == '/' && s[i + 1] == '*') {
            size_t depth = 1;
            i += 2;
            while (depth && n - i >= 2) {
                if (s[i] == '/' && s[i + 1] == '*') { depth++; i += 2; }
                else if (s[i] == '*' && s[i + 1] == '/') { depth--; i += 2; }
                else i++;
            }
        } else if (s[i] == '"' || s[i] == '#') {
            size_t start = i;
            while (i < n && s[i] == '#') i++;
            if (i == n || s[i] != '"') continue;
            size_t hashes = i - start;
            size_t width = n - i >= 3 && !memcmp(s + i, "\"\"\"", 3) ? 3 : 1;
            i += width;
            while (i < n) {
                if (s[i] == '"' && n - i >= width + hashes &&
                    !memcmp(s + i, "\"\"\"", width) && !memcmp(s + i + width, s + start, hashes)) {
                    i += width + hashes;
                    break;
                }
                if (s[i] == '\\' && n - i >= hashes + 2 && !memcmp(s + i + 1, s + start, hashes))
                    i += hashes + 2;
                else i++;
            }
        } else {
            if (n - i >= 5 && !memcmp(s + i, "@main", 5) &&
                (n - i == 5 || (!isalnum(s[i + 5]) && s[i + 5] != '_' && s[i + 5] < 128)))
                return true;
            i++;
        }
    }
    return false;
}

static bool rb_cache_error(RbCtx *c, const RbUnit *u, const char *op, BCResult result) {
    return rb_error(c, result == BC_NOMEM ? RB_MEMORY : RB_CACHE,
                    "%s: cache %s failed (%d)", u->name, op, (int)result);
}

static bool rb_module_key(RbCtx *c, RbUnit *u, BCDigest *deps, bool *library) {
    size_t n = u->sources.count, count = u->target->prerequisite_count;
    size_t pcount = c->o.plugin_path_count;
    size_t capacity = n > count ? n : count;
    if (pcount > capacity) capacity = pcount;
    if (!n) return rb_error(c, RB_COMPILE, "%s: no Swift sources", u->name);
    if (capacity > SIZE_MAX / sizeof(BCKeyInput))
        return rb_error(c, RB_MEMORY, "%s: too many build inputs", u->name);
    BCKeyInput *inputs = rb_alloc(c, capacity * sizeof(*inputs));
    if (!inputs) return false;
    size_t dep_n = 0;
    for (size_t i = 0; i < count; i++) {
        RbUnit *dep = &c->units[u->target->prerequisites[i]];
        if (dep->is_macro) continue;
        inputs[dep_n++] = (BCKeyInput){dep->name, dep->key};
    }
    *library = u != &c->units[c->entry];
    const char *kind = c->o.swiftc ? "rapidc.module.swiftc.v1" : "rapidc.module.native.v1";
    BCDigest role = bc_sha256(*library ? "L" : "E", 1), zero = {{0}};
    BCResult result = bc_make_key(kind, role, zero, inputs, dep_n, deps);
    if (result != BC_OK) return rb_cache_error(c, u, "dependency key", result);
    if (u->macro_dep_count > 0 || pcount > 0) {
        BCDigest mstate = *deps;
        for (size_t i = 0; i < u->macro_dep_count; i++) {
            const RbUnit *m = &c->units[u->macro_deps[i]];
            rb_mix(&mstate, m->name);
            BCDigest pair[2] = {mstate, m->host_key};
            mstate = bc_sha256(pair, sizeof(pair));
        }
        for (size_t i = 0; i < pcount; i++) {
            const char *pp = c->o.plugin_paths[i];
            char stamp[192];
            rb_mix(&mstate, pp);
            if (rb_stat_stamp(pp, stamp)) rb_mix(&mstate, stamp);
            else {
                uint8_t gd[32];
                if (fs_gen_source(pp, gd)) {
                    BCDigest pair[2] = {mstate, {0}};
                    memcpy(pair[1].bytes, gd, 32);
                    mstate = bc_sha256(pair, sizeof(pair));
                }
            }
        }
        *deps = mstate;
    }

    /* Debug locations depend on both the complete path and exact bytes.
     * Each prerequisite key already incorporates its own transitive inputs. */
    for (size_t i = 0; i < n; i++) {
        const char *path = u->sources.items[i];
        BCBytes source;
        if (!rb_read(c, path, &source)) return false;
        if (!*library && rb_main_attribute(source)) *library = true;
        inputs[i] = (BCKeyInput){path, bc_sha256(source.data, source.size)};
    }
    result = bc_make_key(u->name, *deps, c->config, inputs, n, &u->key);
    return result == BC_OK || rb_cache_error(c, u, "module key", result);
}

/* Single-object records store the native bytes directly. A multi-file
 * batch stores one little-endian length per object followed by the bodies
 * in source order. Validate the entire table before writing any files. */
static bool rb_unpack_objects(const RbUnit *u, BCBytes bundle, BCBytes *parts) {
    size_t n = u->objects.count;
    if (!bundle.size) return false;
    if (n == 1) { parts[0] = bundle; return true; }
    if (n > bundle.size / 8) return false;
    const uint8_t *data = bundle.data;
    size_t offset = n * 8;
    for (size_t i = 0; i < n; i++) {
        uint64_t len = 0;
        for (unsigned j = 0; j < 8; j++) len |= (uint64_t)data[8*i + j] << (8*j);
        if (!len || len > bundle.size - offset) return false;
        parts[i] = (BCBytes){data + offset, (size_t)len};
        offset += (size_t)len;
    }
    return offset == bundle.size;
}

static bool rb_pack_objects(RbCtx *c, const RbUnit *u, const BCBytes *parts, BCBytes *bundle) {
    size_t n = u->objects.count;
    if (n == 1) { *bundle = parts[0]; return true; }
    size_t size = 8 * n;
    for (size_t i = 0; i < n; i++) {
        if (parts[i].size > SIZE_MAX - size)
            return rb_error(c, RB_MEMORY, "%s: object bundle too large", u->name);
        size += parts[i].size;
    }
    uint8_t *data = rb_alloc(c, size);
    if (!data) return false;
    size_t offset = 8 * n;
    for (size_t i = 0; i < n; i++) {
        for (unsigned j = 0; j < 8; j++) data[8*i + j] = (uint8_t)((uint64_t)parts[i].size >> (8*j));
        memcpy(data + offset, parts[i].data, parts[i].size);
        offset += parts[i].size;
    }
    *bundle = (BCBytes){data, size};
    return true;
}

static bool rb_restore_module(RbCtx *c, const RbUnit *u, BCDigest deps, BCBytes *parts, bool *hit) {
    *hit = false;
    if (!c->cache) return true;
    BCArtifacts a = {0};
    BCResult result = bc_get(c->cache, u->key, &a);
    if (result == BC_MISS || result == BC_CORRUPT) return true;
    if (result != BC_OK) return rb_cache_error(c, u, "read", result);
    bool ok = true;
    if (a.rapidmod.size && !memcmp(deps.bytes, a.dependency_hash.bytes, sizeof(deps.bytes)) &&
        rb_unpack_objects(u, a.object, parts)) {
        for (size_t i = 0; ok && i < u->objects.count; i++)
            ok = rb_write(c, u->objects.items[i], parts[i]);
        if (ok) ok = rb_write(c, u->module, a.rapidmod);
        if (ok) { c->r->restored++; *hit = true; }
    }
    bc_artifacts_free(&a);
    return ok;
}

/* The native compiler reports every file that it cannot compile, also when it exits
 * without a failure. Describe the first one, or return NULL without any. */
static const char *rb_refusal(RbCtx *c, const RbUnit *u) {
    static const char mark[] = "FALLBACK\t";
    BCBytes log;
    if (!rb_read(c, rb_join(c, c->stage, "tool.log"), &log)) return NULL;
    char *save = NULL, *path = NULL;
    size_t count = 0;
    for (char *row = strtok_r((char *)log.data, "\n", &save); row; row = strtok_r(NULL, "\n", &save))
        if (!strncmp(row, mark, sizeof(mark) - 1) && !count++) path = row + sizeof(mark) - 1;
    if (!count) return NULL;
    char *reason = strchr(path, '\t');
    if (reason) *reason++ = 0;
    return rb_fmt(c, "%s: cannot compile %zu of %zu files, first %s: %s", u->name, count,
                  u->sources.count, rb_leaf(path), reason && *reason ? reason : "unsupported");
}

static bool rb_store_module(RbCtx *c, const RbUnit *u, BCDigest deps, BCBytes *parts) {
    BCArtifacts a = {.dependency_hash = deps};
    for (size_t i = 0; i <= u->objects.count; i++) {
        bool module = i == u->objects.count;
        const char *path = module ? u->module : u->objects.items[i];
        struct stat st;
        /* Batch mode may report unsupported files without a failing exit. */
        if (lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0)
            return rb_error(c, RB_COMPILE, "%s: compiler did not emit %s", u->name, path);
        if (c->cache && !rb_read(c, path, module ? &a.rapidmod : &parts[i])) return false;
    }
    c->r->compiled++;
    if (!c->cache) return true;
    if (!rb_pack_objects(c, u, parts, &a.object)) return false;
    BCResult result = bc_put(c->cache, u->key, &a);
    return result == BC_OK || result == BC_TOO_LARGE || rb_cache_error(c, u, "write", result);
}

static bool rb_compile_option(RbCtx *c, PgStrings *args, const char *key, const char *value) {
    return rb_add(c, args, key) && rb_add(c, args, value);
}

/* Manifest values are data. Only identifiers become Swift conditions, never
 * arbitrary options, response files, or arguments to other tools. */
static bool rb_compile_define(RbCtx *c, PgStrings *args, const char *word, size_t len) {
    if (!len || !(isalpha((unsigned char)*word) || *word == '_')) return true;
    for (size_t i = 1; i < len; i++)
        if (!isalnum((unsigned char)word[i]) && word[i] != '_') return true;
    if (len > INT_MAX) return rb_error(c, RB_MANIFEST, "compilation condition is too long");
    return rb_compile_option(c, args, "-D", word[len] ? rb_fmt(c, "%.*s", (int)len, word) : word);
}

static bool rb_compile_defines(RbCtx *c, PgStrings *args, const char *value) {
    while (value && *value) {
        value += strspn(value, " \t\r\n");
        size_t len = strcspn(value, " \t\r\n");
        if (!rb_compile_define(c, args, value, len)) return false;
        value += len;
    }
    return true;
}

static bool rb_compile_settings(RbCtx *c, const RbUnit *u, PgStrings *args) {
    const char *config = c->o.configuration;
    bool debug = !strcasecmp(config, "Debug");
    const char *opt = pg_setting(c->g, u->target, "SWIFT_OPTIMIZATION_LEVEL", config);
    if (!opt || (strcmp(opt, "-O") && strcmp(opt, "-Onone") && strcmp(opt, "-Osize")))
        opt = !strcasecmp(config, "Release") ? "-O" : "-Onone";
    if (!rb_add(c, args, opt)) return false;
    if (c->g->format == PG_SWIFT) {
        if (!rb_compile_option(c, args, "-D", "SWIFT_PACKAGE") ||
            (debug && !rb_compile_option(c, args, "-D", "DEBUG"))) return false;
        for (size_t i = 0; i < c->g->default_traits.count; i++) {
            const char *trait = c->g->default_traits.items[i];
            if (trait && !rb_compile_define(c, args, trait, strlen(trait))) return false;
        }
        for (size_t i = 0; i < u->target->setting_count; i++) {
            const PgSetting *s = u->target->settings + i;
            if (!strcmp(s->key, "define") && s->value && rb_setting_active(c, s) &&
                !rb_compile_define(c, args, s->value, strlen(s->value))) return false;
        }
    } else {
        const char *key = "SWIFT_ACTIVE_COMPILATION_CONDITIONS";
        const char *conditions = pg_setting(c->g, u->target, key, config);
        if (conditions && (strstr(conditions, "$(inherited)") || strstr(conditions, "$" "{inherited}"))) {
            const char *parent = pg_setting(c->g, NULL, key, config);
            if (parent != conditions && !rb_compile_defines(c, args, parent)) return false;
        }
        if (!rb_compile_defines(c, args, conditions)) return false;
    }
    for (size_t i = 0; i < c->o.compiler_arg_count; i++)
        if (!rb_add(c, args, c->o.compiler_args[i])) return false;
    return true;
}

/* The native batch driver resolves the entire module together, emitting
 * one object per source while preserving file-specific debug locations. */
static bool rb_compile_batch(RbCtx *c, const RbUnit *u, PgStrings *args) {
    size_t total = 0;
    for (size_t i = 0; i < u->sources.count; i++) {
        const char *src = u->sources.items[i], *obj = u->objects.items[i];
        if (strpbrk(src, "\t\r\n") || strpbrk(obj, "\t\r\n"))
            return rb_error(c, RB_UNSUPPORTED, "%s: tab or newline in batch path", u->name);
        size_t a = strlen(src), b = strlen(obj);
        if (total > SIZE_MAX - 2 || a > SIZE_MAX - 2 - total || b > SIZE_MAX - 2 - total - a)
            return rb_error(c, RB_MEMORY, "%s: batch manifest too large", u->name);
        total += a + b + 2;
    }
    char *data = rb_alloc(c, total), *out = data;
    if (!data) return false;
    for (size_t i = 0; i < u->sources.count; i++) {
        const char *src = u->sources.items[i], *obj = u->objects.items[i];
        size_t a = strlen(src), b = strlen(obj);
        memcpy(out, src, a);
        out += a;
        *out++ = '\t';
        memcpy(out, obj, b);
        out += b;
        *out++ = '\n';
    }
    const char *batch = rb_fmt(c, "%s.tsv", u->object);
    return batch && rb_write(c, batch, (BCBytes){data, total}) &&
           rb_compile_option(c, args, "--batch", batch);
}

static bool rb_compile_plugins(RbCtx *c, const RbUnit *u, PgStrings *args) {
    MbTarget *mtargets = rb_alloc(c, c->g->target_count * sizeof(*mtargets));
    if (!mtargets) return false;
    for (size_t i = 0; i < u->macro_dep_count; i++) {
        size_t id = u->macro_deps[i];
        mtargets[id].name = c->units[id].name;
        mtargets[id].macro_bin = c->units[id].macro_bin;
    }
    return mb_append_plugin_flags(c, &c->o, u->macro_deps, u->macro_dep_count, mtargets, args,
                                  (bool (*)(void *, PgStrings *, const char *))rb_add,
                                  (char *(*)(void *, const char *, ...))rb_fmt);
}

static bool rb_add_transitive_module_images(RbCtx *c, const RbUnit *u, bool host, PgStrings *args) {
    size_t n = c->g->target_count;
    unsigned char *vis = rb_alloc(c, n ? n : 1);
    size_t *stack = rb_alloc(c, (n ? n : 1) * sizeof(*stack));
    if (!vis || !stack) return false;
    size_t sp = 0;
    for (size_t i = 0; i < u->target->prerequisite_count; i++) {
        size_t id = u->target->prerequisites[i];
        if (!vis[id]) { vis[id] = 1; stack[sp++] = id; }
    }
    while (sp > 0) {
        size_t id = stack[--sp];
        const RbUnit *dep = &c->units[id];
        if (dep->is_macro) continue;
        const char *mod = host ? dep->host_module : dep->module;
        if (mod && !rb_compile_option(c, args, "--module-image", mod)) return false;
        for (size_t i = 0; i < dep->target->prerequisite_count; i++) {
            size_t nid = dep->target->prerequisites[i];
            if (!vis[nid]) { vis[nid] = 1; stack[sp++] = nid; }
        }
    }
    return true;
}

static bool rb_compile(RbCtx *c, RbUnit *u) {
    BCDigest deps;
    bool library;
    if (!rb_module_key(c, u, &deps, &library)) return false;
    size_t n = c->o.swiftc ? 1 : u->sources.count;
    for (size_t i = 0; i < n; i++) {
        const char *path = i ? rb_fmt(c, "%s.%zu.o", u->object, i) : u->object;
        if (!rb_add(c, &u->objects, path)) return false;
    }
    BCBytes *parts = rb_alloc(c, n * sizeof(*parts));
    bool hit;
    if (!parts || !rb_restore_module(c, u, deps, parts, &hit)) return false;
    if (hit) return true;

    PgStrings args = {0};
    unsigned jobs = c->o.jobs ? c->o.jobs : 2;
    const char *common[] = {
        c->o.swiftc ? "-emit-object" : "-c", "-g",
        "-module-name", u->name, "-target", c->o.triple, "-sdk", c->o.sdk,
        "-I", c->modules
    };
    if (!rb_add(c, &args, c->o.compiler)) return false;
    if (is_rapid_bin(c->o.compiler) && !rb_add(c, &args, "compile")) return false;
    for (size_t i = 0; i < sizeof(common) / sizeof(*common); i++)
        if (!rb_add(c, &args, common[i])) return false;
    if (library && !rb_add(c, &args, "-parse-as-library")) return false;
    if (c->o.swiftc) {
        if (!rb_add(c, &args, "-whole-module-optimization") ||
            !rb_add(c, &args, "-dwarf-version=5") ||
            !rb_compile_option(c, &args, "-emit-module-path", u->module)) return false;
    } else {
        if (!rb_add(c, &args, "--one=only") ||
            !rb_add(c, &args, "--one-open=all") ||
            !rb_compile_option(c, &args, "--emit-module-image", u->module) ||
            !rb_compile_option(c, &args, "--minos", c->o.minimum_os) ||
            !rb_compile_option(c, &args, "--sdk", c->o.sdk_version)) return false;
        if (c->o.sdk_image && !rb_compile_option(c, &args, "--sdk-image", c->o.sdk_image))
            return false;
        if (!rb_add_transitive_module_images(c, u, false, &args)) return false;
    }
    if (!rb_compile_plugins(c, u, &args) ||
        !rb_compile_settings(c, u, &args) ||
        !rb_compile_option(c, &args, "-j", rb_fmt(c, "%u", jobs > 4 ? 4u : jobs))) return false;
    if (n > 1) {
        if (!rb_compile_batch(c, u, &args)) return false;
    } else {
        if (!rb_compile_option(c, &args, "-o", u->object)) return false;
        for (size_t i = 0; i < u->sources.count; i++)
            if (!rb_add(c, &args, u->sources.items[i])) return false;
    }
    bool ran = rb_run(c, &args, RB_COMPILE);
    if (!c->o.swiftc && (ran || c->r->status == RB_COMPILE)) {
        const char *refusal = rb_refusal(c, u);
        if (refusal) {
            c->r->status = RB_OK;
            c->r->message[0] = 0;
            if (c->o.native_only) return rb_error(c, RB_COMPILE, "%s", refusal);
            snprintf(c->r->fallback, sizeof(c->r->fallback), "%s", refusal);
            return false;
        }
    }
    if (!ran) return false;
    /* The compiler opens paths independently. Never publish under a key
     * for an earlier version when an input changed during compilation. */
    BCDigest expected = u->key;
    if (!rb_module_key(c, u, &deps, &library)) return false;
    if (memcmp(&expected, &u->key, sizeof(expected)))
        return rb_error(c, RB_COMPILE, "sources changed during compilation of %s", u->name);
    return rb_store_module(c, u, deps, parts);
}

/* HOST MACRO PLUGIN COMPILATION & CACHING (delegated to tools/macro_build.c) */

static bool rb_mb_compile_batch(void *ctx, const char *name, const PgStrings *sources,
                                const PgStrings *objects, const char *base_object, PgStrings *args) {
    RbUnit tmp = {.name = name, .sources = *sources, .objects = *objects, .object = base_object};
    return rb_compile_batch(ctx, &tmp, args);
}

static const char *rb_mb_refusal(void *ctx, const char *name, size_t source_count) {
    RbUnit tmp = {.name = name, .sources = {.count = source_count}};
    return rb_refusal(ctx, &tmp);
}

static bool rb_mb_pack_objects(void *ctx, const char *name, size_t object_count,
                               const BCBytes *parts, BCBytes *bundle) {
    RbUnit tmp = {.name = name, .objects = {.count = object_count}};
    return rb_pack_objects(ctx, &tmp, parts, bundle);
}

static bool rb_mb_unpack_objects(size_t object_count, BCBytes bundle, BCBytes *parts) {
    RbUnit tmp = {.objects = {.count = object_count}};
    return rb_unpack_objects(&tmp, bundle, parts);
}

static bool rb_build_host_macros(RbCtx *c) {
    if (!c->host_plan_count) return true;
    size_t n = c->g->target_count;
    MbTarget *mt = rb_alloc(c, n * sizeof(*mt));
    if (!mt) return false;
    for (size_t i = 0; i < n; i++) {
        const RbUnit *u = &c->units[i];
        mt[i] = (MbTarget){
            .target = u->target, .name = u->name,
            .host_object = u->host_object, .host_module = u->host_module,
            .macro_bin = u->macro_bin, .host_sources = u->host_sources,
            .host_objects = u->host_objects, .host_key = u->host_key,
            .is_macro = u->is_macro, .host_needed = u->host_needed,
        };
    }
    MbEnv env = {
        .opts = &c->o, .result = c->r, .graph = c->g, .targets = mt,
        .host_plan = c->host_plan, .host_plan_count = c->host_plan_count,
        .target_is_macos = c->is_macos, .root = c->root,
        .host_modules = c->host_modules, .macro_dir = c->macro_dir,
        .cache = c->cache, .manifest_digest = c->manifest,
        .host_sdk = c->host_sdk, .host_sdk_version = c->host_sdk_version,
        .host_sdk_image = c->host_sdk_image, .host_minos = c->host_minos,
        .cb = {
            .ctx = c,
            .error = (bool (*)(void *, RbStatus, const char *, ...))rb_error,
            .alloc = (void *(*)(void *, size_t))rb_alloc,
            .fmt = (char *(*)(void *, const char *, ...))rb_fmt,
            .add = (bool (*)(void *, PgStrings *, const char *))rb_add,
            .read = (bool (*)(void *, const char *, BCBytes *))rb_read,
            .write = (bool (*)(void *, const char *, BCBytes))rb_write,
            .run = (bool (*)(void *, const PgStrings *, RbStatus))rb_run,
            .directory = (bool (*)(void *, const char *))rb_directory,
            .absolute = (const char *(*)(void *, const char *))rb_absolute,
            .find_tool = (const char *(*)(void *, const char *))rb_find_tool,
            .compile_settings = (bool (*)(void *, const PgTarget *, PgStrings *))rb_compile_settings,
            .link_settings = (bool (*)(void *, const PgTarget *, PgStrings *))rb_link_settings,
            .compile_batch = rb_mb_compile_batch,
            .refusal = rb_mb_refusal,
            .pack_objects = rb_mb_pack_objects,
            .unpack_objects = rb_mb_unpack_objects,
            .main_attribute = rb_main_attribute,
        },
    };
    bool ok = mb_build_host_macros(&env);
    c->host_sdk = env.host_sdk;
    c->host_sdk_version = env.host_sdk_version;
    c->host_sdk_image = env.host_sdk_image;
    c->host_minos = env.host_minos;
    c->host_config = env.host_config;
    for (size_t i = 0; i < n; i++) {
        c->units[i].host_key = mt[i].host_key;
        c->units[i].host_objects = mt[i].host_objects;
        c->units[i].host_needed = mt[i].host_needed;
    }
    return ok;
}

/* LINK AND PACKAGE */

static const char *rb_parent(RbCtx *c, const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return ".";
    if (slash == path) return "/";
    return rb_fmt(c, "%.*s", (int)(slash - path), path);
}

static bool rb_manifest(RbCtx *c) {
    const char *path = c->o.manifest;
    struct stat st;
    if (stat(path, &st)) return rb_error(c, RB_MANIFEST, "cannot open manifest %s", path);
    path = rb_absolute(c, path);
    if (!path) return false;
    if (S_ISDIR(st.st_mode)) {
        path = rb_join(c, path, rd_suffix(path, ".xcodeproj") ? "project.pbxproj" : "Package.swift");
        if (!path) return false;
    }
    /* Key exactly the bytes passed to the parser. */
    BCBytes bytes;
    if (!rb_read(c, path, &bytes)) return false;
    c->manifest = bc_sha256(bytes.data, bytes.size);
    PgError error;
    c->g = pg_parse(bytes.data, bytes.size, PG_AUTO, &error);
    if (!c->g || pg_plan(c->g, NULL, &c->plan, &error) != PG_OK)
        return rb_error(c, RB_MANIFEST, "%s:%zu:%zu: %s", path, error.line, error.column, error.message);
    if (c->g->unresolved_expressions)
        return rb_error(c, RB_UNSUPPORTED, "manifest contains %zu unresolved expressions",
                        c->g->unresolved_expressions);
    c->o.manifest = path;
    c->root = rb_parent(c, path);
    if (c->root && c->g->format == PG_PBX && rd_suffix(c->root, ".xcodeproj"))
        c->root = rb_parent(c, c->root);
    return c->root != NULL;
}

static bool rb_assign_module_name(RbCtx *c, RbUnit *u, const size_t *prev, size_t prev_count) {
    const char *name = pg_setting(c->g, u->target, "PRODUCT_MODULE_NAME", c->o.configuration);
    if (!name || !*name || strchr(name, '$')) name = u->target->name;
    if (strlen(name) > 220) return rb_error(c, RB_INVALID, "module name too long");
    char *module = rb_fmt(c, "%s%s", isdigit((unsigned char)*name) ? "_" : "", name);
    if (!module) return false;
    for (char *s = module; *s; ++s)
        if (!isalnum((unsigned char)*s)) *s = '_';
    for (size_t j = 0; j < prev_count; ++j)
        if (!strcasecmp(module, c->units[prev[j]].name))
            return rb_error(c, RB_MANIFEST, "ambiguous module name %s", module);
    u->name = module;
    return true;
}

static bool rb_select(RbCtx *c) {
    const PgGraph *g = c->g;
    const PgTarget *entry = NULL;
    if (c->o.target) {
        entry = pg_target(g, c->o.target);
        if (!entry) {
            const PgProduct *product = pg_product(g, c->o.target);
            if (product && product->targets.count == 1)
                entry = pg_target(g, product->targets.items[0]);
        }
        if (!entry) return rb_error(c, RB_MANIFEST, "no such executable target: %s", c->o.target);
    } else {
        for (size_t i = 0; i < g->target_count; ++i) {
            const PgTarget *t = g->targets + i;
            if (t->kind != PG_APPLICATION && t->kind != PG_EXECUTABLE) continue;
            if (entry) return rb_error(c, RB_MANIFEST, "multiple executables, specify a target");
            entry = t;
        }
        if (!entry) return rb_error(c, RB_MANIFEST, "no executable target in project");
    }
    if (entry->kind != PG_APPLICATION && entry->kind != PG_EXECUTABLE)
        return rb_error(c, RB_UNSUPPORTED, "%s is not an executable target", entry->name);
    c->entry = (size_t)(entry - g->targets);
    c->units = rb_alloc(c, g->target_count * sizeof(*c->units));
    if (!c->units) return false;
    c->units[c->entry].selected = true;
    /* Walk the order backwards to mark both runtime and host-macro closures. */
    for (size_t k = c->plan.count; k; --k) {
        size_t id = c->plan.order[k - 1];
        RbUnit *u = &c->units[id];
        if (!u->selected && !u->host_selected) continue;
        const PgTarget *t = u->target = &g->targets[id];
        if (t != entry && t->kind != PG_LIBRARY && t->kind != PG_FRAMEWORK && t->kind != PG_MACRO)
            return rb_error(c, RB_UNSUPPORTED, "unsupported dependency target %s", t->name);
        u->is_macro = (t->kind == PG_MACRO);
        for (size_t j = 0; j < t->dependency_count; ++j) {
            const PgDependency *d = &t->dependencies[j];
            if (d->target == SIZE_MAX && (d->package || d->kind == PG_EXTERNAL || !pg_product(g, d->name)))
                return rb_error(c, RB_UNSUPPORTED, "%s requires unavailable product %s", t->name, d->name);
        }
        for (size_t j = 0; j < t->prerequisite_count; ++j) {
            size_t dep_id = t->prerequisites[j];
            const PgTarget *dep = &g->targets[dep_id];
            if (dep->kind == PG_MACRO || u->host_selected) {
                c->units[dep_id].host_selected = true;
            }
            if (u->selected && dep->kind != PG_MACRO) {
                c->units[dep_id].selected = true;
            }
        }
    }
    size_t used = 0, hused = 0;
    c->host_plan = rb_alloc(c, c->plan.count * sizeof(*c->host_plan));
    if (!c->host_plan) return false;
    for (size_t k = 0; k < c->plan.count; ++k) {
        size_t id = c->plan.order[k];
        RbUnit *u = &c->units[id];
        if (!u->selected && !u->host_selected) continue;
        if (u->selected) {
            if (!rb_assign_module_name(c, u, c->plan.order, used)) return false;
            c->plan.order[used++] = id;
        }
        if (u->host_selected) {
            if (!u->name && !rb_assign_module_name(c, u, c->host_plan, hused)) return false;
            c->host_plan[hused++] = id;
        }
    }
    c->plan.count = c->r->targets = used;
    c->host_plan_count = hused;

    /* Record transitive PG_MACRO dependencies for every selected and host unit. */
    unsigned char *vis = rb_alloc(c, g->target_count ? g->target_count : 1);
    size_t *stack = rb_alloc(c, (g->target_count ? g->target_count : 1) * sizeof(*stack));
    if (!vis || !stack) return false;
    for (size_t pass = 0; pass < 2; ++pass) {
        const size_t *order = pass ? c->host_plan : c->plan.order;
        size_t ocount = pass ? c->host_plan_count : c->plan.count;
        for (size_t i = 0; i < ocount; ++i) {
            RbUnit *u = &c->units[order[i]];
            if (pass && u->selected) continue;
            memset(vis, 0, g->target_count);
            size_t sp = 0, mcount = 0;
            for (size_t j = 0; j < u->target->prerequisite_count; ++j) {
                size_t nid = u->target->prerequisites[j];
                if (!vis[nid]) { vis[nid] = 1; stack[sp++] = nid; }
            }
            size_t *mdeps = rb_alloc(c, g->target_count * sizeof(*mdeps));
            if (!mdeps) return false;
            while (sp > 0) {
                size_t id = stack[--sp];
                const RbUnit *dep = &c->units[id];
                if (dep->is_macro) { mdeps[mcount++] = id; continue; }
                for (size_t j = 0; j < dep->target->prerequisite_count; ++j) {
                    size_t nid = dep->target->prerequisites[j];
                    if (!vis[nid]) { vis[nid] = 1; stack[sp++] = nid; }
                }
            }
            u->macro_deps = mdeps;
            u->macro_dep_count = mcount;
        }
    }

    c->name = c->units[c->entry].name;
    if (!c->o.identifier)
        c->o.identifier = pg_setting(g, entry, "PRODUCT_BUNDLE_IDENTIFIER", c->o.configuration);
    if ((!c->o.identifier || !*c->o.identifier || strchr(c->o.identifier, '$')) && c->is_macos)
        c->o.identifier = rb_fmt(c, "org.rapid.%s", c->name);
    if (!c->o.identifier || !*c->o.identifier || strchr(c->o.identifier, '$'))
        return rb_error(c, RB_INVALID, "supply a concrete application identifier");
    return true;
}

static bool rb_version(const char *version) {
    if (!version || !*version) return false;
    unsigned parts = 0;
    while (*version) {
        if (!isdigit((unsigned char)*version) || ++parts > 3) return false;
        unsigned number = 0;
        while (isdigit((unsigned char)*version)) {
            number = number * 10 + (unsigned)(*version++ - '0');
            if (number > (parts == 1 ? 65535u : 255u)) return false;
        }
        if (!*version) break;
        if (*version++ != '.' || !*version) return false;
    }
    return true;
}

static bool rb_project_input(RbCtx *c, const char *key, const char **path) {
    if (*path) {
        *path = rb_absolute(c, *path);
        return *path != NULL;
    }
    if (c->g->format != PG_PBX) return true;
    const PgTarget *entry = c->units[c->entry].target;
    const char *value = pg_setting(c->g, entry, key, c->o.configuration);
    if (!value || !*value) return true;
    if (!strncmp(value, "$(SRCROOT)/", 11) || !strncmp(value, "$" "{SRCROOT}/", 11)) value += 11;
    if (!strncmp(value, "$(PROJECT_DIR)/", 15) || !strncmp(value, "$" "{PROJECT_DIR}/", 15)) value += 15;
    const char *input = rd_path(c, c->root, value);
    if (!input || !(*path = rb_absolute(c, input))) return false;
    if (!rd_under(*path, c->root))
        return rb_error(c, RB_MANIFEST, "%s resolves outside project", key);
    return true;
}

static bool rb_module_paths(RbCtx *c) {
    const char *ext = c->o.swiftc ? "swiftmodule" : "rmi";
    for (size_t i = 0; i < c->plan.count; ++i) {
        RbUnit *u = &c->units[c->plan.order[i]];
        u->object = rb_fmt(c, "%s/%s.o", c->modules, u->name);
        u->module = rb_fmt(c, "%s/%s.%s", c->modules, u->name, ext);
        if (!u->object || !u->module) return false;
        u->objects = (PgStrings){0};
    }
    for (size_t i = 0; i < c->host_plan_count; ++i) {
        RbUnit *u = &c->units[c->host_plan[i]];
        u->host_object = rb_fmt(c, "%s/%s.o", c->host_modules, u->name);
        u->host_module = rb_fmt(c, "%s/%s.%s", c->host_modules, u->name, ext);
        if (u->is_macro) u->macro_bin = rb_fmt(c, "%s/%s", c->macro_dir, u->name);
        if (!u->host_object || !u->host_module || (u->is_macro && !u->macro_bin)) return false;
        u->host_objects = (PgStrings){0};
    }
    return true;
}

static bool rb_setup(RbCtx *c) {
    RbOptions *o = &c->o;
    if (!o->manifest || !*o->manifest || !o->output_dir || !*o->output_dir ||
        (o->compiler_arg_count && !o->compiler_args) || (o->linker_arg_count && !o->linker_args) ||
        (o->plugin_path_count && !o->plugin_paths) ||
        !o->sdk || !*o->sdk || !rb_version(o->sdk_version) || o->jobs > 4)
        return rb_error(c, RB_INVALID, "expected manifest, output, SDK, version and at most four jobs");
    for (size_t i = 0; i < o->compiler_arg_count; ++i)
        if (!o->compiler_args[i]) return rb_error(c, RB_INVALID, "missing compiler argument");
    for (size_t i = 0; i < o->linker_arg_count; ++i)
        if (!o->linker_args[i]) return rb_error(c, RB_INVALID, "missing linker argument");
    for (size_t i = 0; i < o->plugin_path_count; ++i)
        if (!o->plugin_paths[i]) return rb_error(c, RB_INVALID, "missing plugin path");
    if (!o->jobs) o->jobs = 2;
    if (!o->configuration) o->configuration = "Debug";
    char self[PATH_MAX];
    bool self_is_rapid = rapid_self_path(self, sizeof(self));
    if (!o->compiler) o->compiler = o->swiftc ? "swiftc" : (self_is_rapid ? rb_fmt(c, "%s", self) : "compiler/rapidc_v6");
    if (!o->linker) o->linker = self_is_rapid ? rb_fmt(c, "%s", self) : "linker/rapid-ld";
    if (!o->cache_limit) o->cache_limit = UINT64_C(1) << 30;
    if (!o->triple && !o->swiftc) o->triple = "ios-simulator";
    bool is_macos = o->triple && (!strcmp(o->triple, "macos") ||
        !strncmp(o->triple, "arm64-apple-macosx", 18) ||
        !strncmp(o->triple, "arm64-apple-darwin", 18));
    c->is_macos = is_macos;
    if (!rb_manifest(c) || !rb_select(c)) return false;

    const PgTarget *entry = c->units[c->entry].target;
    if (is_macos) {
        if (o->swiftc && !strcmp(o->triple, "macos"))
            return rb_error(c, RB_UNSUPPORTED, "swiftc requires an explicit arm64 macOS triple");
        const char *ver = strstr(o->triple, "-macosx");
        if (ver && isdigit((unsigned char)ver[7]) && !o->minimum_os)
            o->minimum_os = rb_fmt(c, "%s", ver + 7);
        if (!o->minimum_os)
            o->minimum_os = pg_setting(c->g, entry, "MACOSX_DEPLOYMENT_TARGET", o->configuration);
        if (!o->minimum_os) o->minimum_os = "15.0";
        if (!o->swiftc && strcmp(o->triple, "macos") != 0) o->triple = "macos";
    } else {
        if (!o->triple || (strcmp(o->triple, "ios-simulator") &&
            (strncmp(o->triple, "arm64-", 6) || !strstr(o->triple, "-ios") ||
             !rd_suffix(o->triple, "-simulator"))) ||
            (o->swiftc && !strcmp(o->triple, "ios-simulator")))
            return rb_error(c, RB_UNSUPPORTED, "expected arm64 iOS simulator target");
        const char *ios = strstr(o->triple, "-ios");
        if (ios && isdigit((unsigned char)ios[4])) {
            const char *start = ios + 4;
            size_t length = strspn(start, "0123456789.");
            if (strcmp(start + length, "-simulator"))
                return rb_error(c, RB_INVALID, "invalid simulator target");
            if (!o->minimum_os) o->minimum_os = rb_fmt(c, "%.*s", (int)length, start);
        }
        if (!o->minimum_os)
            o->minimum_os = pg_setting(c->g, entry, "IPHONEOS_DEPLOYMENT_TARGET", o->configuration);
        if (!o->minimum_os) o->minimum_os = "17.0";
    }
    if (!rb_version(o->minimum_os)) return rb_error(c, RB_INVALID, "invalid minimum OS version");

    o->sdk = rb_absolute(c, o->sdk);
    if (o->sdk_image && !(o->sdk_image = rb_absolute(c, o->sdk_image))) return false;
    if (o->plugin_path_count) {
        const char **resolved = rb_alloc(c, o->plugin_path_count * sizeof(*resolved));
        if (!resolved) return false;
        for (size_t i = 0; i < o->plugin_path_count; ++i) {
            resolved[i] = rb_absolute(c, o->plugin_paths[i]);
            if (!resolved[i]) return false;
        }
        o->plugin_paths = resolved;
    }
    if (!o->sdk || !rb_directory(c, o->output_dir)) return false;
    o->output_dir = rb_absolute(c, o->output_dir);
    if (!o->output_dir) return false;
    if (!o->cache_dir) o->cache_dir = rb_join(c, o->output_dir, ".cache");
    if (!o->cache_dir || !rb_directory(c, o->cache_dir)) return false;
    o->cache_dir = rb_absolute(c, o->cache_dir);
    if (!o->cache_dir) return false;
    if (!strcmp(o->output_dir, c->root) || !strcmp(o->cache_dir, c->root) ||
        !strcmp(o->cache_dir, o->output_dir))
        return rb_error(c, RB_INVALID, "use distinct project, output and cache directories");

    if (!rb_project_input(c, "INFOPLIST_FILE", &o->info_plist) ||
        !rb_project_input(c, "CODE_SIGN_ENTITLEMENTS", &o->entitlements)) return false;
    return true;
}

static const char *rb_find_tool(RbCtx *c, const char *tool) {
    if (strchr(tool, '/')) return rb_absolute(c, tool);
    const char *path = getenv("PATH");
    while (path && *path) {
        size_t n = strcspn(path, ":");
        const char *try_path = rb_fmt(c, "%.*s/%s", (int)n, path, tool);
        if (!try_path) return NULL;
        if (n && !access(try_path, X_OK)) return rb_absolute(c, try_path);
        path += n;
        if (*path) ++path;
    }
    rb_error(c, RB_COMPILE, "cannot locate compiler %s", tool);
    return NULL;
}

static void rb_mix(BCDigest *state, const char *text) {
    BCDigest pair[] = {*state, bc_sha256(text, strlen(text))};
    *state = bc_sha256(pair, sizeof(pair));
}

static bool rb_configuration(RbCtx *c, bool open_cache) {
    const RbOptions *o = &c->o;
    const char *compiler = rb_find_tool(c, o->compiler);
    if (!compiler) return false;
    char stamp[192];
    if (!rb_stat_stamp(compiler, stamp) || access(compiler, X_OK))
        return rb_error(c, RB_COMPILE, "expected executable compiler %s", compiler);
    /* The tool identity includes the resolved binary, including updates
     * installed at the same path. Compile flags remain order sensitive. */
    const char *fields[] = {"build-v1", compiler, stamp, o->compiler, c->root, o->triple,
        o->minimum_os, o->sdk, o->sdk_version, o->configuration};
    c->config = c->manifest;
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); ++i) rb_mix(&c->config, fields[i]);
    const char *developer = getenv("DEVELOPER_DIR");
    rb_mix(&c->config, developer ? developer : "");
    rb_mix(&c->config, o->sdk_image ? o->sdk_image : "");
    if (o->sdk_image && rb_stat_stamp(o->sdk_image, stamp)) rb_mix(&c->config, stamp);
    for (size_t i = 0; i < o->compiler_arg_count; ++i) rb_mix(&c->config, o->compiler_args[i]);
    for (size_t i = 0; i < o->plugin_path_count; ++i) rb_mix(&c->config, o->plugin_paths[i]);
    if (!open_cache) return true;
    BCResult result = bc_open(o->cache_dir, o->cache_limit, &c->cache);
    return result == BC_OK || rb_error(c, RB_CACHE, "cannot open cache %s (%d)", o->cache_dir, result);
}

static bool rb_products_gen(const char *app, const char *dsym, const char *ipa, char out[65]) {
    uint8_t ga[32], gd[32], gi[32];
    if (!fs_gen_output(app, ga) || !fs_gen_output(dsym, gd) || !fs_gen_path(ipa, gi))
        return false;
    uint8_t buf[96];
    memcpy(buf, ga, 32);
    memcpy(buf + 32, gd, 32);
    memcpy(buf + 64, gi, 32);
    BCDigest d = bc_sha256(buf, sizeof(buf));
    rb_digest_hex(d.bytes, 32, out);
    return true;
}

static bool rb_compute_product_key(RbCtx *c) {
    c->have_product_key = false;
    uint8_t src_gen[32];
    if (!fs_gen_source(c->root, src_gen)) return false;
    const RbOptions *o = &c->o;
    const char *linker = rb_find_tool(c, o->linker);
    char lstamp[192];
    if (!linker || !rb_stat_stamp(linker, lstamp)) return false;
    BCDigest k = c->config;
    rb_mix(&k, "product-fast-v1");
    rb_mix(&k, c->name);
    rb_mix(&k, o->identifier ? o->identifier : "");
    rb_mix(&k, linker);
    rb_mix(&k, lstamp);
    rb_mix(&k, o->symbol_map ? o->symbol_map : "");
    rb_mix(&k, o->dynamic_deps ? "dyn1" : "dyn0");
    rb_mix(&k, o->native_only ? "nat1" : "nat0");
    rb_mix(&k, o->swiftc ? "sw1" : "sw0");
    for (size_t i = 0; i < o->linker_arg_count; ++i) rb_mix(&k, o->linker_args[i]);
    BCDigest pair[2] = {k, {0}};
    memcpy(pair[1].bytes, src_gen, 32);
    k = bc_sha256(pair, sizeof(pair));
    if (o->info_plist) {
        uint8_t pg[32];
        if (!fs_gen_path(o->info_plist, pg)) return false;
        pair[0] = k; memcpy(pair[1].bytes, pg, 32);
        k = bc_sha256(pair, sizeof(pair));
    }
    if (o->entitlements) {
        uint8_t eg[32];
        if (!fs_gen_path(o->entitlements, eg)) return false;
        pair[0] = k; memcpy(pair[1].bytes, eg, 32);
        k = bc_sha256(pair, sizeof(pair));
    }
    c->product_key = k;
    c->have_product_key = true;
    return true;
}

static bool rb_try_fast_hit(RbCtx *c) {
    if (c->o.no_fast_hit || !c->have_product_key) return false;
    const char *dir = c->o.output_dir;
    const char *fast = rb_fmt(c, "%s/.%s.rapidc-fast", dir, c->name);
    const char *app = rb_fmt(c, "%s/%s.app", dir, c->name);
    const char *dsym = rb_fmt(c, "%s/%s.app.dSYM", dir, c->name);
    const char *ipa = rb_fmt(c, "%s/%s.ipa", dir, c->name);
    if (!fast || !app || !dsym || !ipa) return false;
    char text[4096];
    if (!rb_read_small(fast, text, sizeof(text))) return false;
    char *lines[6] = {0};
    char *save = NULL;
    size_t nl = 0;
    for (char *row = strtok_r(text, "\n", &save); row && nl < 6; row = strtok_r(NULL, "\n", &save))
        lines[nl++] = row;
    if (nl != 6 || strcmp(lines[0], "rapidc-fast 1") != 0 ||
        strcmp(lines[4], c->o.manifest) != 0 || strcmp(lines[5], c->name) != 0)
        return false;
    char key_hex[65], dest_hex[65];
    rb_digest_hex(c->product_key.bytes, 32, key_hex);
    if (strcmp(lines[1], key_hex) != 0) return false;
    if (!rb_products_gen(app, dsym, ipa, dest_hex) || strcmp(lines[2], dest_hex) != 0)
        return false;
    snprintf(c->r->app, sizeof(c->r->app), "%s", app);
    snprintf(c->r->dsym, sizeof(c->r->dsym), "%s", dsym);
    snprintf(c->r->ipa, sizeof(c->r->ipa), "%s", ipa);
    c->r->targets = c->plan.count;
    c->r->restored = c->plan.count;
    c->r->compiled = 0;
    c->r->resources = (size_t)strtoull(lines[3], NULL, 10);
    c->r->product_hit = true;
    return true;
}

static bool rb_link_settings(RbCtx *c, const PgTarget *t, PgStrings *args) {
    for (size_t i = 0; c->g->format == PG_PBX && i < t->frameworks.count; ++i) {
        const char *item = t->frameworks.items[i];
        const char *name = rb_leaf(item);
        if (rd_suffix(name, ".framework")) {
            name = rb_fmt(c, "%.*s", (int)(strlen(name) - 10), name);
            if (!name) return false;
            /* Local Swift framework targets are linked from their objects. */
            if (pg_target(c->g, name) || pg_product(c->g, name)) continue;
        } else if (c->g->format == PG_PBX) {
            if (!strncmp(name, "lib", 3) && rd_suffix(name, ".tbd")) {
                const char *lib = rb_fmt(c, "-l%.*s", (int)(strlen(name) - 7), name + 3);
                if (!rb_add(c, args, lib)) return false;
                continue;
            }
            return rb_error(c, RB_UNSUPPORTED, "unsupported linked file %s", item);
        }
        if (!*name || strspn(name, "_.abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != strlen(name))
            return rb_error(c, RB_MANIFEST, "invalid framework name %s", name);
        if (!rb_add(c, args, "-framework") || !rb_add(c, args, name)) return false;
    }
    for (size_t j = 0; j < t->setting_count; ++j) {
        const PgSetting *s = &t->settings[j];
        if (!rb_setting_active(c, s)) continue;
        if (!strcmp(s->key, "linkedFramework")) {
            if (!s->value || !*s->value || strpbrk(s->value, "/\\\n\r"))
                return rb_error(c, RB_MANIFEST, "invalid linked framework");
            if (!rb_compile_option(c, args, "-framework", s->value)) return false;
        }
        if (!strcmp(s->key, "linkedLibrary")) {
            if (!s->value || !*s->value || strpbrk(s->value, "/\\\n\r"))
                return rb_error(c, RB_MANIFEST, "invalid linked library");
            if (!rb_add(c, args, rb_fmt(c, "-l%s", s->value))) return false;
        }
    }
    return true;
}

static bool rb_build_rapid_deps(RbCtx *c) {
    c->dylib_path = NULL;
    c->dylib_bytes = (BCBytes){0};
    const RbOptions *o = &c->o;
    if (!o->dynamic_deps || strcmp(o->configuration, "Debug") != 0 || c->plan.count <= 1)
        return true;
    const char *linker = rb_find_tool(c, o->linker);
    char lstamp[192];
    if (!linker || !rb_stat_stamp(linker, lstamp)) return false;

    BCDigest key = bc_sha256("rapid-deps-v1", 13);
    rb_mix(&key, linker);
    rb_mix(&key, lstamp);
    rb_mix(&key, o->minimum_os);
    rb_mix(&key, o->sdk_version);
    rb_mix(&key, o->sdk);
    size_t dep_objs = 0;
    for (size_t i = 0; i < c->plan.count; ++i) {
        size_t uidx = c->plan.order[i];
        if (uidx == c->entry) continue;
        const RbUnit *u = &c->units[uidx];
        rb_mix(&key, u->name);
        for (size_t j = 0; j < u->objects.count; ++j) {
            rb_hash_file_digest(u->objects.items[j], &key);
            dep_objs++;
        }
        PgStrings largs = {0};
        if (!rb_link_settings(c, u->target, &largs)) return false;
        for (size_t j = 0; j < largs.count; ++j) rb_mix(&key, largs.items[j]);
    }
    if (!dep_objs) return true;

    char h16[17];
    rb_digest_hex(key.bytes, 8, h16);
    const char *dylib_dir = rb_join(c, o->cache_dir, "dylibs");
    const char *cached = rb_fmt(c, "%s/RapidDeps.%s.dylib", dylib_dir, h16);
    if (!dylib_dir || !cached || !rb_mkdir_tree(dylib_dir))
        return rb_error(c, RB_CACHE, "cannot create dylib cache directory");

    struct stat st;
    if (stat(cached, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        if (!rb_read(c, cached, &c->dylib_bytes)) return false;
        c->dylib_path = cached;
        c->r->dylib_hit = true;
        return true;
    }

    const char *tmp = rb_fmt(c, "%s/RapidDeps.%s.tmp.%ld.dylib", dylib_dir, h16, (long)getpid());
    PgStrings args = {0};
    const char *flags[] = {"--platform", "ios-simulator", "--minos", o->minimum_os,
        "--sdk", o->sdk_version, "-syslibroot", o->sdk, "--identifier", "RapidDeps",
        "-j", rb_fmt(c, "%u", o->jobs), "-uuid", "-dylib",
        "-install_name", "@rpath/RapidDeps.dylib", "-all_load",
        "-L/usr/lib/swift", "-lSystem", "-lswiftCore",
        "-rpath", "/usr/lib/swift", "-rpath", "@loader_path",
        "-o", tmp};
    if (!tmp || !rb_add(c, &args, o->linker)) return false;
    if (is_rapid_bin(o->linker) && !rb_add(c, &args, "link")) return false;
    for (size_t i = 0; i < sizeof(flags) / sizeof(*flags); ++i)
        if (!rb_add(c, &args, flags[i])) return false;
    for (size_t i = 0; i < c->plan.count; ++i) {
        size_t uidx = c->plan.order[i];
        if (uidx == c->entry) continue;
        const RbUnit *u = &c->units[uidx];
        for (size_t j = 0; j < u->objects.count; ++j)
            if (!rb_add(c, &args, u->objects.items[j])) return false;
        if (!rb_link_settings(c, u->target, &args)) return false;
    }
    if (!rb_run(c, &args, RB_LINK)) { unlink(tmp); return false; }
    BCBytes bytes;
    if (!rb_read(c, tmp, &bytes)) { unlink(tmp); return false; }
    CsStatus status = cs_verify_macho((CsBytes){bytes.data, bytes.size}, (CsBytes){0}, NULL);
    if (status != CS_OK) {
        unlink(tmp);
        return rb_error(c, RB_LINK, "RapidDeps signature: %s", cs_status_string(status));
    }
    if (rename(tmp, cached) != 0) {
        unlink(tmp);
        return rb_error(c, RB_CACHE, "cannot store RapidDeps.dylib: %s", strerror(errno));
    }
    c->dylib_path = cached;
    c->dylib_bytes = bytes;
    return true;
}

static bool rb_link(RbCtx *c, BCBytes *image) {
    if (!rb_build_rapid_deps(c)) return false;
    PgStrings args = {0};
    const RbOptions *o = &c->o;
    const char *output = rb_join(c, c->stage, "image");
    const char *flags[] = {"--platform", c->is_macos ? "macos" : "ios-simulator",
        "--minos", o->minimum_os, "--sdk", o->sdk_version, "-syslibroot", o->sdk,
        "--identifier", o->identifier, "-j", rb_fmt(c, "%u", o->jobs), "-uuid",
        "-export_dynamic", "-L/usr/lib/swift", "-lSystem", "-lswiftCore",
        "-rpath", "/usr/lib/swift", "-rpath", "@executable_path/Frameworks",
        "-map", rb_join(c, c->stage, "link.map"), "-o", output};
    if (!rb_add(c, &args, o->linker)) return false;
    if (is_rapid_bin(o->linker) && !rb_add(c, &args, "link")) return false;
    for (size_t i = 0; i < sizeof(flags) / sizeof(*flags); ++i)
        if (!rb_add(c, &args, flags[i])) return false;
    if (o->symbol_map && !rb_compile_option(c, &args, "--symmap", o->symbol_map)) return false;
    if (c->dylib_path) {
        const RbUnit *entry = &c->units[c->entry];
        for (size_t j = 0; j < entry->objects.count; ++j)
            if (!rb_add(c, &args, entry->objects.items[j])) return false;
        if (!rb_link_settings(c, entry->target, &args)) return false;
        if (!rb_add(c, &args, c->dylib_path)) return false;
    } else {
        for (size_t i = 0; i < c->plan.count; ++i) {
            const RbUnit *u = &c->units[c->plan.order[i]];
            for (size_t j = 0; j < u->objects.count; ++j)
                if (!rb_add(c, &args, u->objects.items[j])) return false;
            if (!rb_link_settings(c, u->target, &args)) return false;
        }
    }
    for (size_t i = 0; i < o->linker_arg_count; ++i)
        if (!rb_add(c, &args, o->linker_args[i])) return false;
    if (!rb_run(c, &args, RB_LINK) || !rb_read(c, output, image)) return false;
    CsStatus status = cs_verify_macho((CsBytes){image->data, image->size}, (CsBytes){0}, NULL);
    return status == CS_OK || rb_error(c, RB_LINK, "linked signature: %s", cs_status_string(status));
}

/* A link map retains local definitions absent from the final symbol table.
 * Match by the exact input path and symbol, including whitespace in either. */
typedef struct RbMapRow {
    uint64_t address, size;
    const char *name, *segment;
    size_t file;
} RbMapRow;

typedef struct RbLinkMap {
    RbMapRow *sections, *symbols;
    size_t section_count, symbol_count;
    bool stripped;
} RbLinkMap;

static int rb_map_order(const void *a, const void *b) {
    const RbMapRow *x = a, *y = b;
    if (x->file != y->file) return x->file < y->file ? -1 : 1;
    return strcmp(x->name, y->name);
}

static bool rb_map_name(char *line, size_t *file, const char **name) {
    if (*line++ != '[') return false;
    while (*line == ' ') ++line;
    if (!isdigit((unsigned char)*line)) return false;
    char *end;
    errno = 0;
    unsigned long value = strtoul(line, &end, 10);
    if (errno || *end != ']' || end[1] != ' ' || !end[2]) return false;
    *file = (size_t)value;
    *name = end + 2;
    return true;
}

static bool rb_map_hex(char **line, uint64_t *value) {
    char *s = *line, *end;
    if (strncmp(s, "0x", 2) || !isxdigit((unsigned char)s[2])) return false;
    errno = 0;
    *value = strtoull(s, &end, 16);
    if (errno || *end != '\t') return false;
    *line = end + 1;
    return true;
}

static bool rb_map_parse(RbCtx *c, DsObject *objects, size_t count, const char *path,
                         size_t *ids, RbLinkMap *map) {
    BCBytes bytes;
    if (!rb_read(c, path, &bytes)) return false;
    char *text = (char *)bytes.data;
    size_t lines = 1;
    for (size_t i = 0; i < bytes.size; i++) {
        if (!text[i]) return rb_error(c, RB_DEBUG, "zero byte in link map");
        if (text[i] == '\n') lines++;
    }
    if (lines > SIZE_MAX / sizeof(RbMapRow)) return rb_error(c, RB_MEMORY, "link map too large");
    map->sections = rb_alloc(c, lines * sizeof(*map->sections));
    if (!map->sections) return false;
    enum { HEADER, FILES, SECTIONS, SYMBOLS } part = HEADER;
    size_t files = 0;
    char *save = NULL;
    for (char *row = strtok_r(text, "\n", &save); row; row = strtok_r(NULL, "\n", &save)) {
        if (*row == '#') {
            if (!strcmp(row, "# Object files:") && part == HEADER) part = FILES;
            else if (!strcmp(row, "# Sections:") && part == FILES) part = SECTIONS;
            else if (!strcmp(row, "# Symbols:") && part == SECTIONS) {
                part = SYMBOLS;
                map->symbols = map->sections + map->section_count;
            } else if (!strcmp(row, "# Dead Stripped Symbols:")) {
                map->stripped = true;
                break;
            }
            continue;
        }
        if (part == FILES) {
            size_t id;
            const char *name;
            if (!rb_map_name(row, &id, &name) || id != files++)
                return rb_error(c, RB_DEBUG, "invalid link map object index");
            if (!id) continue;
            size_t i = id - 1;
            if (i >= count || strcmp(objects[i].name, name)) {
                for (i = 0; i < count && strcmp(objects[i].name, name); i++) {}
            }
            if (i < count) {
                if (ids[i]) return rb_error(c, RB_DEBUG, "ambiguous link map object %s", name);
                ids[i] = id;
            }
            continue;
        }
        RbMapRow item = {0};
        if (part == HEADER || !rb_map_hex(&row, &item.address) || !rb_map_hex(&row, &item.size) ||
            item.address > UINT64_MAX - item.size)
            return rb_error(c, RB_DEBUG, "invalid link map address range");
        if (part == SECTIONS) {
            char *tab = strchr(row, '\t');
            if (!tab || tab == row || tab - row > 16 || !tab[1] || strlen(tab + 1) > 16)
                return rb_error(c, RB_DEBUG, "invalid link map section");
            *tab = 0;
            item.segment = row;
            item.name = tab + 1;
            if (!item.size) continue;
            if (map->section_count) {
                const RbMapRow *prev = map->sections + map->section_count - 1;
                if (item.address < prev->address + prev->size)
                    return rb_error(c, RB_DEBUG, "overlapping link map sections");
            }
            map->sections[map->section_count++] = item;
        } else {
            if (!rb_map_name(row, &item.file, &item.name) || item.file >= files)
                return rb_error(c, RB_DEBUG, "invalid link map symbol");
            if (item.file && item.size) map->symbols[map->symbol_count++] = item;
        }
    }
    if (part != SYMBOLS || !map->section_count || !map->symbol_count)
        return rb_error(c, RB_DEBUG, "incomplete link map");
    for (size_t i = 0; i < count; i++)
        if (!ids[i]) return rb_error(c, RB_DEBUG, "link map missing object %s", objects[i].name);
    qsort(map->symbols, map->symbol_count, sizeof(*map->symbols), rb_map_order);
    return true;
}

static const RbMapRow *rb_map_section(const RbLinkMap *map, const struct section_64 *sec,
                                      uint64_t addr, uint64_t size) {
    size_t lo = 0, hi = map->section_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const RbMapRow *out = &map->sections[mid];
        if (addr < out->address) hi = mid;
        else if (addr - out->address >= out->size) lo = mid + 1;
        else {
            if (size > out->size - (addr - out->address) || strncmp(sec->sectname, out->name, 16))
                return NULL;
            if (!strncmp(sec->segname, out->segment, 16) ||
                (!strncmp(sec->segname, "__DATA", 16) && !strcmp(out->segment, "__DATA_CONST")))
                return out;
            return NULL;
        }
    }
    return NULL;
}

static int rb_debug_order(const void *a, const void *b) {
    const DsMapping *x = a, *y = b;
    return (x->object_address > y->object_address) - (x->object_address < y->object_address);
}

static bool rb_map_object(RbCtx *c, const RbLinkMap *map, size_t id, DsObject *obj) {
    DsBytes file = obj->object;
    struct mach_header_64 h;
    if (file.size < sizeof(h)) goto malformed;
    memcpy(&h, file.data, sizeof(h));
    if (h.magic != MH_MAGIC_64 || h.cputype != CPU_TYPE_ARM64 || h.filetype != MH_OBJECT ||
        h.sizeofcmds > file.size - sizeof(h)) goto malformed;
    size_t pos = sizeof(h), end = pos + h.sizeofcmds, nsec = 0;
    struct section_64 *sections = rb_alloc(c, h.sizeofcmds);
    if (!sections) return false;
    struct symtab_command sym = {0};
    for (uint32_t i = 0; i < h.ncmds; i++) {
        struct load_command lc;
        if (end - pos < sizeof(lc)) goto malformed;
        memcpy(&lc, file.data + pos, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || (lc.cmdsize & 7) || lc.cmdsize > end - pos) goto malformed;
        if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 seg;
            if (lc.cmdsize < sizeof(seg)) goto malformed;
            memcpy(&seg, file.data + pos, sizeof(seg));
            if (lc.cmdsize - sizeof(seg) != seg.nsects * sizeof(*sections)) goto malformed;
            memcpy(sections + nsec, file.data + pos + sizeof(seg), lc.cmdsize - sizeof(seg));
            nsec += seg.nsects;
        } else if (lc.cmd == LC_SYMTAB) {
            if (sym.cmd || lc.cmdsize != sizeof(sym)) goto malformed;
            memcpy(&sym, file.data + pos, sizeof(sym));
        }
        pos += lc.cmdsize;
    }
    if (pos != end || !nsec || !sym.cmd || sym.symoff < end || sym.symoff > file.size ||
        sym.nsyms > (file.size - sym.symoff) / sizeof(struct nlist_64) ||
        sym.stroff < end || sym.stroff > file.size || sym.strsize > file.size - sym.stroff)
        goto malformed;

    /* Normal links concatenate aligned input sections. Every matched symbol
     * must imply the same base within a section. For compacted links use
     * only the exact symbol ranges recorded by the linker. */
    size_t capacity = map->stripped ? sym.nsyms : nsec, used = 0;
    if (capacity > SIZE_MAX / sizeof(DsMapping)) goto malformed;
    DsMapping *ranges = rb_alloc(c, capacity * sizeof(*ranges));
    if (!ranges) return false;
    for (uint32_t i = 0; i < sym.nsyms; i++) {
        struct nlist_64 nl;
        memcpy(&nl, file.data + sym.symoff + i * sizeof(nl), sizeof(nl));
        if ((nl.n_type & (N_STAB | N_TYPE)) != N_SECT || !nl.n_un.n_strx) continue;
        if (!nl.n_sect || nl.n_sect > nsec || nl.n_un.n_strx >= sym.strsize) goto malformed;
        const struct section_64 *sec = &sections[nl.n_sect - 1];
        if (sec->addr > UINT64_MAX - sec->size || nl.n_value < sec->addr ||
            nl.n_value - sec->addr > sec->size) goto malformed;
        uint64_t offset = nl.n_value - sec->addr;
        if (offset == sec->size || !strncmp(sec->segname, "__DWARF", 16)) continue;
        const char *name = (const char *)file.data + sym.stroff + nl.n_un.n_strx;
        if (!memchr(name, 0, sym.strsize - nl.n_un.n_strx)) goto malformed;
        RbMapRow key = {.file = id, .name = name};
        const RbMapRow *row = bsearch(&key, map->symbols, map->symbol_count,
                                      sizeof(*map->symbols), rb_map_order);
        if (!row) continue;
        if ((row != map->symbols && !rb_map_order(row, row - 1)) ||
            (row + 1 != map->symbols + map->symbol_count && !rb_map_order(row, row + 1)))
            continue; /* Repeated local names are not unique anchors. */
        if (row->size > sec->size - offset ||
            !rb_map_section(map, sec, row->address, row->size))
            return rb_error(c, RB_DEBUG, "%s: invalid link range for %s", obj->name, name);
        if (map->stripped) {
            ranges[used++] = (DsMapping){nl.n_value, row->address, row->size};
        } else {
            DsMapping *m = &ranges[nl.n_sect - 1];
            if (row->address < offset || !rb_map_section(map, sec, row->address - offset, sec->size) ||
                (m->size && m->linked_address != row->address - offset))
                return rb_error(c, RB_DEBUG, "%s: inconsistent section for %s", obj->name, name);
            *m = (DsMapping){sec->addr, row->address - offset, sec->size};
        }
    }
    if (!map->stripped)
        for (size_t i = 0; i < nsec; i++)
            if (ranges[i].size) ranges[used++] = ranges[i];
    if (!used) return rb_error(c, RB_DEBUG, "%s: no matching mapped symbols", obj->name);
    qsort(ranges, used, sizeof(*ranges), rb_debug_order);
    size_t unique = 0;
    for (size_t i = 0; i < used; i++) {
        if (unique) {
            const DsMapping *prev = &ranges[unique - 1];
            if (prev->object_address == ranges[i].object_address &&
                prev->linked_address == ranges[i].linked_address && prev->size == ranges[i].size)
                continue;
            if (prev->object_address + prev->size > ranges[i].object_address)
                return rb_error(c, RB_DEBUG, "%s: overlapping debug ranges", obj->name);
        }
        ranges[unique++] = ranges[i];
    }
    obj->map = ranges;
    obj->map_count = unique;
    return true;
malformed:
    return rb_error(c, RB_DEBUG, "%s: malformed object symbol table", obj->name);
}

static bool rb_debug_maps(RbCtx *c, DsObject *objects, size_t count, const char *map_path) {
    RbLinkMap map = {0};
    if (count > SIZE_MAX / sizeof(size_t)) return rb_error(c, RB_MEMORY, "too many debug objects");
    size_t *ids = rb_alloc(c, count * sizeof(*ids));
    if (!ids || !rb_map_parse(c, objects, count, map_path, ids, &map)) return false;
    for (size_t i = 0; i < c->o.linker_arg_count; i++)
        if (!strcmp(c->o.linker_args[i], "-dead_strip")) map.stripped = true;
    for (size_t i = 0; i < count; i++)
        if (!rb_map_object(c, &map, ids[i], &objects[i])) return false;
    return true;
}

/* The linker exports the public definitions. Pass the exact object bytes
 * used for this link, including restored objects, to the companion writer. */
static bool rb_debug(RbCtx *c, BCBytes image) {
    size_t n = 0;
    if (c->dylib_path) {
        n = c->units[c->entry].objects.count;
    } else {
        for (size_t i = 0; i < c->plan.count; ++i)
            n += c->units[c->plan.order[i]].objects.count;
    }
    DsObject *objects = rb_alloc(c, n * sizeof(*objects));
    if (!objects) return false;
    n = 0;
    if (c->dylib_path) {
        const RbUnit *u = &c->units[c->entry];
        for (size_t j = 0; j < u->objects.count; ++j) {
            BCBytes bytes;
            const char *path = u->objects.items[j];
            if (!rb_read(c, path, &bytes)) return false;
            objects[n++] = (DsObject){.name = path, .object = {bytes.data, bytes.size}};
        }
    } else {
        for (size_t i = 0; i < c->plan.count; ++i) {
            const RbUnit *u = &c->units[c->plan.order[i]];
            for (size_t j = 0; j < u->objects.count; ++j) {
                BCBytes bytes;
                const char *path = u->objects.items[j];
                if (!rb_read(c, path, &bytes)) return false;
                objects[n++] = (DsObject){.name = path, .object = {bytes.data, bytes.size}};
            }
        }
    }
    const char *out = rb_fmt(c, "%s/%s.app.dSYM", c->stage, c->name);
    if (!out) return false;
    DsOptions options = {.image = {image.data, image.size}, .objects = objects, .object_count = n};
    DsStatus status = dsym_write(&options, out, c->name);
    if (status == DS_BAD_MAP) {
        const char *map = rb_join(c, c->stage, "link.map");
        if (!map || !rb_debug_maps(c, objects, n, map)) return false;
        status = dsym_write(&options, out, c->name);
    }
    return status == DS_OK || rb_error(c, RB_DEBUG, "%s: %s", c->name, dsym_status_string(status));
}

static bool rb_package(RbCtx *c, BCBytes image) {
    const RbOptions *o = &c->o;
    BCBytes info = {0}, rights = {0};
    if ((o->info_plist && !rb_read(c, o->info_plist, &info)) ||
        (o->entitlements && !rb_read(c, o->entitlements, &rights))) return false;
    AbFile *files = rb_alloc(c, c->resource_count * sizeof(*files));
    if (!files) return false;
    for (size_t i = 0; i < c->resource_count; ++i) files[i] = c->resources[i].file;
    AbTarget targets[2];
    size_t target_count = 1;
    targets[0] = (AbTarget){.kind = AB_APP, .path = "", .executable = c->name, .identifier = o->identifier,
                            .binary = {image.data, image.size},
                            .entitlements_xml = {rights.data, rights.size}};
    if (c->dylib_bytes.size > 0) {
        targets[1] = (AbTarget){.kind = AB_DYLIB, .path = "Frameworks/RapidDeps.dylib",
                                .identifier = "RapidDeps",
                                .binary = {c->dylib_bytes.data, c->dylib_bytes.size}};
        target_count = 2;
    }
    AbOptions options = {.name = rb_fmt(c, "%s.app", c->name), .targets = targets, .target_count = target_count,
                         .resources = files, .resource_count = c->resource_count,
                         .simulator = true, .minimum_os = o->minimum_os};
    if (!options.name) return false;
    AbStatus status = AB_OK;
    CsBytes generated = {0};
    if (!o->info_plist) {
        status = ab_info_plist(&options, &targets[0], &generated);
        if (status != AB_OK) return rb_error(c, RB_PACKAGE, "%s: %s", c->name, ab_status_string(status));
        info = (BCBytes){generated.data, generated.size};
    }
    const char *source = o->info_plist ? o->info_plist : "Info.plist";
    bool converted = rb_binary(c, source, info, false, &info);
    free((void *)generated.data);
    if (!converted) return false;
    /* The root is the first object after the eight-byte signature. */
    const uint8_t *root = info.data;
    if (info.size < 9 || root[8] >> 4 != 0xd)
        return rb_error(c, RB_COMPILE, "%s:1:1: the root must be a dictionary", source);
    targets[0].info_plist = (CsBytes){info.data, info.size};

    BCDigest skel_key = bc_sha256("skel-v1", 7);
    rb_mix(&skel_key, c->name);
    rb_mix(&skel_key, o->minimum_os);
    BCDigest spair[2] = {skel_key, bc_sha256(info.data, info.size)};
    skel_key = bc_sha256(spair, sizeof(spair));
    for (size_t i = 0; i < c->resource_count; ++i) {
        rb_mix(&skel_key, files[i].path);
        char mbuf[16];
        snprintf(mbuf, sizeof(mbuf), "%o", (unsigned)files[i].mode);
        rb_mix(&skel_key, mbuf);
        spair[0] = skel_key;
        spair[1] = bc_sha256(files[i].data.data, files[i].data.size);
        skel_key = bc_sha256(spair, sizeof(spair));
    }
    if (c->dylib_bytes.size > 0) {
        rb_mix(&skel_key, "RapidDeps.dylib");
        spair[0] = skel_key;
        spair[1] = bc_sha256(c->dylib_bytes.data, c->dylib_bytes.size);
        skel_key = bc_sha256(spair, sizeof(spair));
    }

    AbBundle bundle = {0};
    status = ab_build(&options, &bundle);
    const char *stage_app = rb_join(c, c->stage, options.name);
    char skel_app[PATH_MAX], skel_gen[PATH_MAX];
    bool skel_ready = false, skel_hit = false;
    if (status == AB_OK && stage_app && !o->no_fast_hit)
        skel_ready = rb_skel_lookup(o->cache_dir, c->name, skel_key.bytes, skel_app, skel_gen, &skel_hit);
    if (status == AB_OK && skel_hit && fs_clone_tree(skel_app, stage_app)) {
        const char *targets_rel[3] = {c->name, "_CodeSignature/CodeResources", "Frameworks/RapidDeps.dylib"};
        size_t nrel = (c->dylib_bytes.size > 0) ? 3 : 2;
        for (size_t i = 0; status == AB_OK && i < bundle.count; ++i) {
            const AbFile *f = &bundle.files[i];
            bool match = false;
            for (size_t r = 0; r < nrel; ++r) {
                if (!strcmp(f->path, targets_rel[r])) { match = true; break; }
            }
            if (!match) continue;
            const char *dst = rb_join(c, stage_app, f->path);
            if (!dst) { status = AB_NO_MEMORY; break; }
            if (!strcmp(f->path, "_CodeSignature/CodeResources")) {
                const char *sigdir = rb_join(c, stage_app, "_CodeSignature");
                if (!sigdir || !rb_mkdir_tree(sigdir)) { status = AB_IO_ERROR; break; }
            } else if (!strcmp(f->path, "Frameworks/RapidDeps.dylib")) {
                const char *fwdir = rb_join(c, stage_app, "Frameworks");
                if (!fwdir || !rb_mkdir_tree(fwdir)) { status = AB_IO_ERROR; break; }
            }
            if (!rb_write(c, dst, (BCBytes){f->data.data, f->data.size}) ||
                ((f->mode & 0777) == 0755 && chmod(dst, 0755) != 0)) {
                status = AB_IO_ERROR;
                break;
            }
        }
        if (status == AB_OK) c->r->skeleton_hit = true;
    } else if (status == AB_OK) {
        status = ab_write(&bundle, c->stage);
        if (status == AB_OK && skel_ready && stage_app)
            rb_skel_store(stage_app, skel_app, skel_gen, c->name);
    }
    uint8_t *ipa = NULL;
    size_t size = 0;
    if (status == AB_OK) status = ab_ipa(&bundle, AB_DEFLATE, &ipa, &size);
    ab_free(&bundle);
    bool ok = status == AB_OK && rb_write(c, rb_fmt(c, "%s/%s.ipa", c->stage, c->name),
                                          (BCBytes){ipa, size});
    free(ipa);
    return ok || rb_error(c, RB_PACKAGE, "%s: %s", c->name, ab_status_string(status));
}

/* Stage all three products before touching the previous build. The receipt
 * ties replacements to this manifest and module. Serialize publishers in a
 * shared output directory and roll back any partially completed promotion. */
static bool rb_publish_locked(RbCtx *c) {
    const char *dir = c->o.output_dir;
    const char *receipt = rb_fmt(c, "%s/.%s.rapidc-build", dir, c->name);
    const char *owner = rb_fmt(c, "rapidc-build 1\n%s\n%s\n", c->o.manifest, c->name);
    if (!receipt || !owner) return false;
    struct stat st;
    bool previous = !lstat(receipt, &st);
    if (previous) {
        BCBytes bytes;
        if (!S_ISREG(st.st_mode) || st.st_size != (off_t)strlen(owner) ||
            !rb_read(c, receipt, &bytes) || bytes.size != strlen(owner) ||
            memcmp(bytes.data, owner, bytes.size))
            return rb_error(c, RB_IO, "output belongs to another build: %s", receipt);
    } else if (errno != ENOENT) return rb_error(c, RB_IO, "cannot inspect %s", receipt);
    const char *suffixes[] = {".app", ".app.dSYM", ".ipa"};
    char *paths[] = {c->r->app, c->r->dsym, c->r->ipa};
    const char *from[3];
    bool exists[3] = {false};
    for (size_t i = 0; i < 3; ++i) {
        int n = snprintf(paths[i], sizeof(c->r->app), "%s/%s%s", dir, c->name, suffixes[i]);
        if (n < 0 || (size_t)n >= sizeof(c->r->app))
            return rb_error(c, RB_IO, "product path too long");
        from[i] = rb_join(c, c->stage, rb_leaf(paths[i]));
        if (!from[i]) return false;
        if (!lstat(paths[i], &st)) {
            if (!previous || (i == 2 ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode)))
                return rb_error(c, RB_IO, "refusing to replace existing path: %s", paths[i]);
            exists[i] = true;
        } else if (errno != ENOENT) return rb_error(c, RB_IO, "cannot inspect %s", paths[i]);
    }
    size_t swapped = 0;
    for (; swapped < 3; ++swapped)
        if (!fs_swap_or_rename(from[swapped], paths[swapped], exists[swapped])) goto rollback;
    if (!previous) {
        const char *marker = rb_join(c, c->stage, "receipt");
        if (!marker || !rb_write(c, marker, (BCBytes){owner, strlen(owner)}) ||
            link(marker, receipt)) goto rollback;
    }
    if (c->have_product_key) {
        char dest_hex[65], key_hex[65];
        if (rb_products_gen(paths[0], paths[1], paths[2], dest_hex)) {
            rb_digest_hex(c->product_key.bytes, 32, key_hex);
            const char *fast = rb_fmt(c, "%s/.%s.rapidc-fast", dir, c->name);
            const char *body = rb_fmt(c, "rapidc-fast 1\n%s\n%s\n%zu\n%s\n%s\n",
                                      key_hex, dest_hex, c->resource_count,
                                      c->o.manifest, c->name);
            if (fast && body) rb_write_atomic_text(fast, body);
        }
    }
    return true;
rollback:
    rb_error(c, RB_IO, "cannot publish %s: %s", c->name, strerror(errno));
    bool saved = true;
    while (swapped) {
        --swapped;
        if (exists[swapped]) {
            if (!fs_swap_or_rename(from[swapped], paths[swapped], true)) saved = false;
        } else if (rename(paths[swapped], from[swapped])) {
            saved = false;
        }
    }
    if (!saved) {
        snprintf(c->r->message, sizeof(c->r->message), "rollback incomplete, retained %s", c->stage);
        c->stage = NULL;
    }
    return false;
}

static bool rb_publish(RbCtx *c) {
    int fd = open(c->o.output_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return rb_error(c, RB_IO, "cannot open output directory");
    bool ok = flock(fd, LOCK_EX | LOCK_NB) == 0;
    if (ok) ok = rb_publish_locked(c);
    else rb_error(c, RB_IO, "output directory is busy");
    close(fd);
    return ok;
}

static bool rb_compile_modules(RbCtx *c) {
    for (size_t i = 0; i < c->plan.count; ++i)
        if (!rb_compile(c, &c->units[c->plan.order[i]])) return false;
    return true;
}

/* Start again with swiftc after a refusal. Its cache entries have their own keys, so
 * the next build only repeats the native attempt. */
static bool rb_fall_back(RbCtx *c) {
    c->o.swiftc = true;
    c->o.compiler = "swiftc";
    if (!strcmp(c->o.triple, "ios-simulator"))
        c->o.triple = rb_fmt(c, "arm64-apple-ios%s-simulator", c->o.minimum_os);
    else if (!strcmp(c->o.triple, "macos"))
        c->o.triple = rb_fmt(c, "arm64-apple-macosx%s", c->o.minimum_os);
    c->r->compiled = c->r->restored = 0;
    c->r->macros_compiled = c->r->macros_restored = 0;
    bc_close(c->cache);
    c->cache = NULL;
    c->modules = rb_join(c, c->stage, "swiftc"); /* native modules may be in the other one */
    c->host_modules = rb_join(c, c->stage, "swiftc-host");
    c->macro_dir = rb_join(c, c->stage, "swiftc-macros");
    return c->o.triple && c->modules && rb_directory(c, c->modules) && rb_module_paths(c) &&
           rb_configuration(c, false) && rb_build_host_macros(c) && rb_compile_modules(c);
}

static bool rb_publish_macos(RbCtx *c, BCBytes image) {
    const char *out_path = rb_fmt(c, "%s/%s", c->o.output_dir, c->name);
    const char *tmp = rb_join(c, c->stage, c->name);
    if (!out_path || !tmp || !rb_write(c, tmp, image) || chmod(tmp, 0755) != 0)
        return rb_error(c, RB_IO, "cannot stage executable %s", c->name);
    if (rename(tmp, out_path) != 0)
        return rb_error(c, RB_IO, "cannot publish %s: %s", out_path, strerror(errno));
    snprintf(c->r->app, sizeof(c->r->app), "%s", out_path);
    return true;
}

static bool rb_pipeline(RbCtx *c) {
    double start = rb_now();
    if (!rb_setup(c)) return false;
    const char *fast = rb_fmt(c, "%s/.%s.rapidc-fast", c->o.output_dir, c->name);
    if (!c->is_macos && !c->o.no_fast_hit && fast && access(fast, F_OK) == 0) {
        if (rb_configuration(c, false) && rb_compute_product_key(c) && rb_try_fast_hit(c)) {
            c->r->plan_ms = rb_now() - start;
            return true;
        }
    }
    char *tmp = rb_fmt(c, "%s/.rapidc-XXXXXX", c->o.output_dir);
    if (!tmp || !mkdtemp(tmp)) return rb_error(c, RB_IO, "cannot stage build: %s", strerror(errno));
    c->stage = tmp;
    c->modules = rb_join(c, tmp, "modules");
    c->host_modules = rb_join(c, tmp, "host-modules");
    c->macro_dir = rb_join(c, tmp, "macros");
    if (!c->modules || !c->host_modules || !c->macro_dir ||
        !rb_directory(c, c->modules) || !rb_module_paths(c)) return false;
    for (size_t i = 0; i < c->plan.count; ++i)
        if (!rb_collect(c, &c->units[c->plan.order[i]])) return false;
    for (size_t i = 0; i < c->host_plan_count; ++i) {
        RbUnit *u = &c->units[c->host_plan[i]];
        if (u->selected) u->host_sources = u->sources;
        else if (!rb_collect_mode(c, u, true)) return false;
    }
    if (!c->is_macos && !rd_check_outputs(c)) return false;
    c->r->resources = c->is_macos ? 0 : c->resource_count;
    if (!rb_configuration(c, true)) return false;
    if (!c->is_macos) rb_compute_product_key(c);
    c->r->plan_ms = rb_now() - start;
    start = rb_now();
    bool compiled = rb_build_host_macros(c) && rb_compile_modules(c);
    if (!compiled && (c->r->status != RB_OK || !*c->r->fallback || !rb_fall_back(c)))
        return false;
    c->r->compile_ms = rb_now() - start;
    start = rb_now();
    BCBytes image;
    if (!rb_link(c, &image)) return false;
    c->r->link_ms = rb_now() - start;
    if (c->is_macos) {
        start = rb_now();
        if (!rb_publish_macos(c, image)) return false;
        c->r->package_ms = rb_now() - start;
        return true;
    }
    start = rb_now();
    if (!rb_debug(c, image)) return false;
    c->r->debug_ms = rb_now() - start;
    start = rb_now();
    if (!rb_package(c, image) || !rb_publish(c)) return false;
    c->r->package_ms = rb_now() - start;
    return true;
}

RbStatus rb_build(const RbOptions *options, RbResult *result) {
    if (!result) return RB_INVALID;
    memset(result, 0, sizeof(*result));
    RbCtx ctx = {.r = result};
    double start = rb_now();
    if (options) {
        ctx.o = *options;
        if (!rb_pipeline(&ctx)) rb_error(&ctx, RB_IO, "build failed");
    } else rb_error(&ctx, RB_INVALID, "missing build options");
    if (ctx.cache) bc_close(ctx.cache);
    pg_plan_free(&ctx.plan);
    pg_free(ctx.g);
    if (ctx.stage && !rb_remove(ctx.stage))
        rb_error(&ctx, RB_IO, "cannot clean private staging directory %s", ctx.stage);
    while (ctx.allocations) {
        RbAlloc *p = ctx.allocations;
        ctx.allocations = p->next;
        free(p);
    }
    if (result->status != RB_OK) result->app[0] = result->dsym[0] = result->ipa[0] = 0;
    result->total_ms = rb_now() - start;
    return result->status;
}

/* MULTI-TARGET DAG GRAPH DRIVER */

typedef struct RgStrs {
    const char **items;
    size_t count, cap;
} RgStrs;

typedef struct RgModMap {
    const char *map_path;
    const char *inc_dir;
} RgModMap;

typedef struct RgModMaps {
    RgModMap *items;
    size_t count, cap;
} RgModMaps;

typedef struct RgFw {
    const char *name;
    const char *dir;
} RgFw;

typedef struct RgCTarget {
    const char *name;
    const char *src_root;
    const char *modulemap;
    RgStrs incs;
    RgStrs sw_incs;
    RgStrs cflags;
    RgStrs excludes;
    RgStrs files;
    bool skip_compile;
    bool explicit_files;
    const char *lib_path;
    const char *cache_key;
    size_t done_count;
    size_t fail_count;
    bool archived;
    uint8_t header_digest[32];
    bool has_header_digest;
    bool header_digest_valid;
} RgCTarget;

typedef struct RgSwTarget {
    const char *name;
    const char *role; /* "dep" or "own" */
    const char *lang; /* "5" or "6" */
    const char *pkg;
    const char *bundle_name;
    bool has_resources;
    RgStrs dirs;
    unsigned char *dir_follow;
    size_t dir_follow_cap;
    RgStrs excludes;
    RgStrs files;
    RgStrs sw_deps;
    RgStrs c_deps;
    RgStrs fw_deps;
    RgStrs flags;
    RgModMaps modmaps;
    RgStrs fw_dirs;
    RgStrs plugin_execs;
    RgStrs plugin_libs;
    RgStrs plugin_paths;
    /* Resolved transitive closure indices */
    size_t *all_sw_deps;
    size_t all_sw_count;
    size_t *all_c_deps;
    size_t all_c_count;
    size_t *all_fw_deps;
    size_t all_fw_count;
    /* Direct prerequisite indices (for ready queue) */
    size_t *direct_deps;
    size_t direct_count;
    size_t remaining_deps;
    /* Priority & execution state */
    size_t down_depth;
    size_t critical_path_files;
    size_t src_count;
    size_t all_count;
    const char *work_dir;
    const char *rmi_path;
    const char *rmi_ready_marker;
    const char *cache_key;
    uint8_t rmi_digest[32];
    bool has_rmi_digest;
    bool rmi_ready;
    bool dependents_unblocked;
    int state; /* 0=pending, 1=running, 2=done, 3=failed */
} RgSwTarget;

typedef struct RgLinkTarget {
    const char *name;
    const char *output_path;
    const char *identifier;
    const char *platform;
    const char *minos;
    const char *sdk_version;
    const char *syslibroot;
    const char *entitlements;
    const char *symmap;
    const char *entry;
    const char *install_name;
    const char *map_path;
    const char *info_plist;
    const char *app_bundle;
    unsigned sign_page;
    unsigned threads;
    bool dylib;
    bool sign;
    bool transitive;
    bool emit_dsym;
    RgStrs sw_deps;
    RgStrs c_deps;
    RgStrs fw_deps;
    RgStrs inputs;
    RgStrs filelists;
    RgStrs fw_dirs;
    RgStrs lib_dirs;
    RgStrs libs;
    RgStrs frameworks;
    RgStrs weak_frameworks;
    RgStrs rpaths;
    RgStrs flags;
    /* Resolved indices & state */
    size_t *all_sw_deps;
    size_t all_sw_count;
    size_t *all_c_deps;
    size_t all_c_count;
    size_t *all_fw_deps;
    size_t all_fw_count;
    const char *resolved_output;
    const char *rapid_deps_dylib;
    bool rapid_deps_hit;
    int state; /* 0=pending, 1=running, 2=done, 3=failed */
} RgLinkTarget;

typedef enum RgResKind {
    RG_RES_COPY = 0,
    RG_RES_XCASSETS,
    RG_RES_XCSTRINGS,
    RG_RES_COREML,
    RG_RES_IB,
} RgResKind;

typedef struct RgResource {
    RgResKind kind;
    const char *src;
    const char *dest;
    const char *extra;
    bool use_tool;
    size_t files_out;
    int state; /* 0=pending, 1=running, 2=done, 3=failed */
} RgResource;

typedef struct RgOptions {
    const char *graph_path;
    const char *output_dir;
    const char *sdk;
    const char *sdk_version;
    const char *minimum_os;
    const char *target_triple;
    const char *compiler;
    const char *linker;
    const char *self_path;
    const char *cc;
    const char *cxx;
    const char *ar;
    const char *sdk_table;
    const char *sdk_image;
    const char *one_mode;
    const char *one_open;
    RgStrs plugin_paths;
    const char *provisioning_profile;
    const char *archive_path;
    const char *ipa_path;
    const char *sign_identity;
    const char *sign_p12;
    const char *sign_p12_password;
    const char *sign_cert;
    const char *sign_key;
    RgStrs sign_chains;
    const char *app_bundle_path;
    const char *info_plist;
    const char *entitlements;
    const char *cache_dir;
    unsigned max_procs;
    unsigned budget;
    unsigned c_jobs;
    unsigned timeout_sec;
    bool verbose;
    bool dry_run;
    bool keep_going;
    bool enable_link;
    bool emit_dsym;
    bool use_xcstringstool;
    bool release;
    bool dynamic_deps;
    bool cold;
} RgOptions;

typedef struct RgGraph {
    RgOptions o;
    const char *name;
    const char *resolved_linker;
    const char *res_stage_dir;
    const char *cache_dir;
    BCDigest fast_key;
    bool have_fast_key;
    bool skeleton_hit;
    RgStrs defines;
    RgStrs sw_flags;
    RgStrs c_defines;
    RgStrs c_flags;
    RgFw *fws;
    size_t fw_count, fw_cap;
    RgCTarget *c_targets;
    size_t c_count, c_cap;
    RgSwTarget *sw_targets;
    size_t sw_count, sw_cap;
    RgLinkTarget *links;
    size_t link_count, link_cap;
    RgResource *resources;
    size_t res_count, res_cap;
    /* Timing & results */
    double c_ms, swift_ms, swift_sum_ms, link_ms, res_ms, package_ms, total_ms;
    size_t c_files_ok, c_files_total, c_libs_ok, c_targets_cached;
    size_t sw_targets_ok, sw_files_ok, sw_files_total, sw_rmis_ok, sw_targets_cached;
    size_t links_ok;
    size_t res_ok, res_files_out;
    bool c_track_done;
    bool swift_track_done;
    bool res_track_done;
    bool res_failed;
    char error[1024];
    _Atomic int stop;
    pthread_mutex_t io_mu;
    pthread_mutex_t state_mu;
    pthread_cond_t state_cv;
    pthread_mutex_t alloc_mu;
    RbAlloc *allocs;
} RgGraph;

static void *rg_alloc(RgGraph *g, size_t n) {
    if (n > SIZE_MAX - sizeof(RbAlloc)) return NULL;
    RbAlloc *b = calloc(1, sizeof(*b) + (n ? n : 1));
    if (!b) return NULL;
    pthread_mutex_lock(&g->alloc_mu);
    b->next = g->allocs;
    g->allocs = b;
    pthread_mutex_unlock(&g->alloc_mu);
    return b->data;
}

static char *rg_strdup(RgGraph *g, const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = rg_alloc(g, n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static char *rg_fmt(RgGraph *g, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (len < 0) return NULL;
    char *s = rg_alloc(g, (size_t)len + 1);
    if (!s) return NULL;
    va_start(ap, fmt);
    vsnprintf(s, (size_t)len + 1, fmt, ap);
    va_end(ap);
    return s;
}

static bool rg_push_str(RgGraph *g, RgStrs *list, const char *s) {
    if (!s) return false;
    if (list->count == list->cap) {
        size_t ncap = list->cap ? list->cap * 2 : 8;
        const char **items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (list->count) memcpy(items, list->items, list->count * sizeof(*items));
        list->items = items;
        list->cap = ncap;
    }
    list->items[list->count++] = s;
    return true;
}

static bool rg_push_str_uniq(RgGraph *g, RgStrs *list, const char *s) {
    for (size_t i = 0; i < list->count; ++i)
        if (!strcmp(list->items[i], s)) return true;
    return rg_push_str(g, list, s);
}

static bool rg_push_modmap(RgGraph *g, RgModMaps *list, const char *mm, const char *inc) {
    if (list->count == list->cap) {
        size_t ncap = list->cap ? list->cap * 2 : 8;
        RgModMap *items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (list->count) memcpy(items, list->items, list->count * sizeof(*items));
        list->items = items;
        list->cap = ncap;
    }
    list->items[list->count++] = (RgModMap){mm, inc};
    return true;
}

static void rg_set_error(RgGraph *g, const char *fmt, ...) {
    pthread_mutex_lock(&g->io_mu);
    if (!g->error[0]) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g->error, sizeof(g->error), fmt, ap);
        va_end(ap);
    }
    pthread_mutex_unlock(&g->io_mu);
}

static bool rg_mkdir_p(const char *path) {
    if (!path || !*path) return false;
    size_t n = strlen(path);
    char *copy = malloc(n + 1);
    if (!copy) return false;
    memcpy(copy, path, n + 1);
    bool ok = true;
    for (char *p = copy + 1;; ++p) {
        if (*p && *p != '/') continue;
        char end = *p;
        *p = 0;
        struct stat st;
        if ((mkdir(copy, 0755) && errno != EEXIST) || stat(copy, &st) || !S_ISDIR(st.st_mode)) {
            ok = false;
            break;
        }
        if (!end) break;
        *p = end;
    }
    free(copy);
    return ok;
}

static bool rg_write_file(const char *path, const char *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t pos = 0;
    while (pos < len) {
        ssize_t n = write(fd, data + pos, len - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); return false; }
        pos += (size_t)n;
    }
    return close(fd) == 0;
}

static bool rg_read_snippet(const char *path, char *buf, size_t cap) {
    if (!cap) return false;
    buf[0] = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n > 0) {
        buf[n] = 0;
        for (ssize_t i = 0; i < n; ++i)
            if (buf[i] == '\n' || buf[i] == '\r') buf[i] = ' ';
    }
    return n > 0;
}

static bool rg_file_nonempty(const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
}

static RgFw *rg_find_fw(RgGraph *g, const char *name) {
    for (size_t i = 0; i < g->fw_count; ++i)
        if (!strcmp(g->fws[i].name, name)) return &g->fws[i];
    return NULL;
}

static RgCTarget *rg_find_c(RgGraph *g, const char *name) {
    for (size_t i = 0; i < g->c_count; ++i)
        if (!strcmp(g->c_targets[i].name, name)) return &g->c_targets[i];
    return NULL;
}

static RgSwTarget *rg_find_sw(RgGraph *g, const char *name) {
    for (size_t i = 0; i < g->sw_count; ++i)
        if (!strcmp(g->sw_targets[i].name, name)) return &g->sw_targets[i];
    return NULL;
}

static RgLinkTarget *rg_find_link(RgGraph *g, const char *name) {
    for (size_t i = 0; i < g->link_count; ++i)
        if (!strcmp(g->links[i].name, name)) return &g->links[i];
    return NULL;
}

static bool rg_add_link(RgGraph *g, const char *name, const char *out_path, const char *ident) {
    if (rg_find_link(g, name)) {
        rg_set_error(g, "duplicate link target: %s", name);
        return false;
    }
    if (!out_path || !*out_path) {
        rg_set_error(g, "link target %s missing output path", name);
        return false;
    }
    if (g->link_count == g->link_cap) {
        size_t ncap = g->link_cap ? g->link_cap * 2 : 8;
        RgLinkTarget *items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (g->link_count) memcpy(items, g->links, g->link_count * sizeof(*items));
        g->links = items;
        g->link_cap = ncap;
    }
    g->links[g->link_count++] = (RgLinkTarget){
        .name = name,
        .output_path = out_path,
        .identifier = (ident && *ident) ? ident : name,
        .sign = true,
        .transitive = true,
    };
    return true;
}

static const char *rg_res_kind_name(RgResKind kind, bool use_tool) {
    switch (kind) {
        case RG_RES_XCASSETS: return "xcassets";
        case RG_RES_XCSTRINGS: return use_tool ? "xcstrings_tool" : "xcstrings";
        case RG_RES_COREML: return "coreml";
        case RG_RES_IB: return "ib";
        case RG_RES_COPY: return "copy";
    }
    return "copy";
}

static bool rg_detect_res_kind(const char *path, RgResKind *out) {
    const char *leaf = rb_leaf(path);
    const char *ext = strrchr(leaf, '.');
    if (!ext) { *out = RG_RES_COPY; return true; }
    if (!strcasecmp(ext, ".xcassets")) { *out = RG_RES_XCASSETS; return true; }
    if (!strcasecmp(ext, ".xcstrings")) { *out = RG_RES_XCSTRINGS; return true; }
    if (!strcasecmp(ext, ".mlmodel") || !strcasecmp(ext, ".mlpackage")) { *out = RG_RES_COREML; return true; }
    if (!strcasecmp(ext, ".storyboard") || !strcasecmp(ext, ".xib")) { *out = RG_RES_IB; return true; }
    *out = RG_RES_COPY;
    return true;
}

static bool rg_add_res(RgGraph *g, RgResKind kind, const char *src, const char *dest,
                       const char *extra, bool use_tool) {
    if (!src || !*src) {
        rg_set_error(g, "resource directive missing source path");
        return false;
    }
    if (g->res_count == g->res_cap) {
        size_t ncap = g->res_cap ? g->res_cap * 2 : 8;
        RgResource *items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (g->res_count) memcpy(items, g->resources, g->res_count * sizeof(*items));
        g->resources = items;
        g->res_cap = ncap;
    }
    g->resources[g->res_count++] = (RgResource){
        .kind = kind,
        .src = src,
        .dest = (dest && *dest && strcmp(dest, ".")) ? dest : NULL,
        .extra = (extra && *extra) ? extra : NULL,
        .use_tool = use_tool || (kind == RG_RES_XCSTRINGS && g->o.use_xcstringstool),
    };
    return true;
}

static bool rg_add_fw(RgGraph *g, const char *name, const char *dir) {
    if (g->fw_count == g->fw_cap) {
        size_t ncap = g->fw_cap ? g->fw_cap * 2 : 16;
        RgFw *items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (g->fw_count) memcpy(items, g->fws, g->fw_count * sizeof(*items));
        g->fws = items;
        g->fw_cap = ncap;
    }
    g->fws[g->fw_count++] = (RgFw){name, dir};
    return true;
}

static bool rg_add_c(RgGraph *g, const char *name, const char *src_root, const char *mm) {
    if (rg_find_c(g, name)) {
        rg_set_error(g, "duplicate c_target: %s", name);
        return false;
    }
    if (g->c_count == g->c_cap) {
        size_t ncap = g->c_cap ? g->c_cap * 2 : 16;
        RgCTarget *items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (g->c_count) memcpy(items, g->c_targets, g->c_count * sizeof(*items));
        g->c_targets = items;
        g->c_cap = ncap;
    }
    g->c_targets[g->c_count++] = (RgCTarget){
        .name = name,
        .src_root = src_root,
        .modulemap = (mm && *mm) ? mm : NULL,
    };
    return true;
}

static bool rg_add_sw(RgGraph *g, const char *name, const char *role, const char *lang,
                      const char *pkg, bool has_resources) {
    if (rg_find_sw(g, name)) {
        rg_set_error(g, "duplicate sw_target: %s", name);
        return false;
    }
    if (g->sw_count == g->sw_cap) {
        size_t ncap = g->sw_cap ? g->sw_cap * 2 : 32;
        RgSwTarget *items = rg_alloc(g, ncap * sizeof(*items));
        if (!items) return false;
        if (g->sw_count) memcpy(items, g->sw_targets, g->sw_count * sizeof(*items));
        g->sw_targets = items;
        g->sw_cap = ncap;
    }
    g->sw_targets[g->sw_count++] = (RgSwTarget){
        .name = name,
        .role = (role && *role) ? role : "own",
        .lang = (lang && *lang) ? lang : "6",
        .pkg = (pkg && *pkg) ? pkg : NULL,
        .bundle_name = name,
        .has_resources = has_resources,
    };
    return true;
}

static bool rg_push_dir(RgGraph *g, RgSwTarget *t, const char *dir, bool follow) {
    if (t->dirs.count == t->dir_follow_cap) {
        size_t ncap = t->dir_follow_cap ? t->dir_follow_cap * 2 : 8;
        unsigned char *flags = rg_alloc(g, ncap);
        if (!flags) return false;
        if (t->dirs.count) memcpy(flags, t->dir_follow, t->dirs.count);
        t->dir_follow = flags;
        t->dir_follow_cap = ncap;
    }
    t->dir_follow[t->dirs.count] = follow ? 1 : 0;
    return rg_push_str(g, &t->dirs, dir);
}

static size_t rg_split_tsv(char *line, char **cols, size_t max_cols) {
    size_t n = 0;
    cols[n++] = line;
    for (char *p = line; *p && n < max_cols; ++p) {
        if (*p == '\t') {
            *p = 0;
            cols[n++] = p + 1;
        }
    }
    return n;
}

static bool rg_parse_manifest(RgGraph *g, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { rg_set_error(g, "cannot open graph %s: %s", path, strerror(errno)); return false; }
    if (fseek(f, 0, SEEK_END)) { fclose(f); rg_set_error(g, "cannot seek graph %s", path); return false; }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); rg_set_error(g, "cannot read graph %s", path); return false; }
    char *buf = rg_alloc(g, (size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    if (sz && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        rg_set_error(g, "short read on graph %s", path);
        return false;
    }
    fclose(f);
    buf[sz] = 0;

    char *save = NULL;
    size_t lineno = 0;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        ++lineno;
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r') line[--len] = 0;
        if (!len || line[0] == '#') continue;
        char *col[12];
        size_t ncol = rg_split_tsv(line, col, 12);
        const char *k = col[0];
        if (!strcmp(k, "name") && ncol >= 2) g->name = col[1];
        else if (!strcmp(k, "minos") && ncol >= 2) { if (!g->o.minimum_os) g->o.minimum_os = col[1]; }
        else if (!strcmp(k, "sdk") && ncol >= 2) { if (!g->o.sdk) g->o.sdk = col[1]; }
        else if (!strcmp(k, "sdk_version") && ncol >= 2) { if (!g->o.sdk_version) g->o.sdk_version = col[1]; }
        else if (!strcmp(k, "sdk_table") && ncol >= 2) { if (!g->o.sdk_table) g->o.sdk_table = col[1]; }
        else if (!strcmp(k, "sdk_image") && ncol >= 2) { if (!g->o.sdk_image) g->o.sdk_image = col[1]; }
        else if (!strcmp(k, "compiler") && ncol >= 2) { if (!g->o.compiler) g->o.compiler = col[1]; }
        else if (!strcmp(k, "cc") && ncol >= 2) { if (!g->o.cc) g->o.cc = col[1]; }
        else if (!strcmp(k, "cxx") && ncol >= 2) { if (!g->o.cxx) g->o.cxx = col[1]; }
        else if (!strcmp(k, "ar") && ncol >= 2) { if (!g->o.ar) g->o.ar = col[1]; }
        else if (!strcmp(k, "linker") && ncol >= 2) { if (!g->o.linker) g->o.linker = col[1]; }
        else if (!strcmp(k, "one") && ncol >= 2) { if (!g->o.one_mode) g->o.one_mode = col[1]; }
        else if (!strcmp(k, "one_open") && ncol >= 2) { if (!g->o.one_open) g->o.one_open = col[1]; }
        else if (!strcmp(k, "target_triple") && ncol >= 2) { if (!g->o.target_triple) g->o.target_triple = col[1]; }
        else if (!strcmp(k, "define") && ncol >= 2) { if (!rg_push_str(g, &g->defines, col[1])) return false; }
        else if (!strcmp(k, "sw_global_flag") && ncol >= 2) { if (!rg_push_str(g, &g->sw_flags, col[1])) return false; }
        else if (!strcmp(k, "c_define") && ncol >= 2) { if (!rg_push_str(g, &g->c_defines, col[1])) return false; }
        else if (!strcmp(k, "c_flag") && ncol >= 2) { if (!rg_push_str(g, &g->c_flags, col[1])) return false; }
        else if (!strcmp(k, "framework") && ncol >= 3) { if (!rg_add_fw(g, col[1], col[2])) return false; }
        else if (!strcmp(k, "c_target") && ncol >= 3) {
            if (!rg_add_c(g, col[1], col[2], ncol >= 4 ? col[3] : NULL)) return false;
        } else if (!strcmp(k, "c_inc") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &ct->incs, col[2])) return false;
        } else if (!strcmp(k, "c_sw_inc") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &ct->sw_incs, col[2])) return false;
        } else if (!strcmp(k, "c_target_flag") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &ct->cflags, col[2])) return false;
        } else if (!strcmp(k, "c_dep_map") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            const char *flag = rg_fmt(g, "-fmodule-map-file=%s", col[2]);
            if (!flag || !rg_push_str(g, &ct->cflags, flag)) return false;
        } else if (!strcmp(k, "c_exclude") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &ct->excludes, col[2])) return false;
        } else if (!strcmp(k, "c_file") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            ct->explicit_files = true;
            if (!rg_push_str(g, &ct->files, col[2])) return false;
        } else if (!strcmp(k, "c_skip_compile") && ncol >= 3) {
            RgCTarget *ct = rg_find_c(g, col[1]);
            if (!ct) { rg_set_error(g, "line %zu: unknown c_target %s", lineno, col[1]); return false; }
            ct->skip_compile = strcmp(col[2], "0") != 0;
        } else if (!strcmp(k, "sw_target") && ncol >= 4) {
            const char *pkg = ncol >= 5 ? col[4] : NULL;
            bool res = ncol >= 6 && strcmp(col[5], "0") != 0;
            if (!rg_add_sw(g, col[1], col[2], col[3], pkg, res)) return false;
        } else if (!strcmp(k, "sw_bundle_name") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            st->bundle_name = col[2];
        } else if (!strcmp(k, "sw_dir") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            bool follow = ncol >= 4 && strcmp(col[3], "0") != 0;
            if (!rg_push_dir(g, st, col[2], follow)) return false;
        } else if (!strcmp(k, "sw_exclude") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &st->excludes, col[2])) return false;
        } else if (!strcmp(k, "sw_file") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &st->files, col[2])) return false;
        } else if (!strcmp(k, "sw_dep") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->sw_deps, col[2])) return false;
        } else if (!strcmp(k, "sw_flag") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &st->flags, col[2])) return false;
        } else if (!strcmp(k, "sw_c_dep") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->c_deps, col[2])) return false;
        } else if (!strcmp(k, "sw_fw_dep") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->fw_deps, col[2])) return false;
        } else if (!strcmp(k, "sw_modulemap") && ncol >= 4) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_modmap(g, &st->modmaps, col[2], col[3])) return false;
        } else if (!strcmp(k, "sw_fw_dir") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->fw_dirs, col[2])) return false;
        } else if (!strcmp(k, "plugin_exec") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->plugin_execs, col[2])) return false;
        } else if (!strcmp(k, "plugin_lib") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->plugin_libs, col[2])) return false;
        } else if (!strcmp(k, "plugin_path") && ncol >= 3) {
            RgSwTarget *st = rg_find_sw(g, col[1]);
            if (!st) { rg_set_error(g, "line %zu: unknown sw_target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &st->plugin_paths, col[2])) return false;
        } else if (!strcmp(k, "link") && ncol >= 3) {
            if (!rg_add_link(g, col[1], col[2], ncol >= 4 ? col[3] : NULL)) return false;
        } else if (!strcmp(k, "link_platform") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->platform = col[2];
        } else if (!strcmp(k, "link_minos") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->minos = col[2];
        } else if (!strcmp(k, "link_sdk") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->sdk_version = col[2];
        } else if (!strcmp(k, "link_syslibroot") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->syslibroot = col[2];
        } else if (!strcmp(k, "link_identifier") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->identifier = col[2];
        } else if (!strcmp(k, "link_entitlements") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->entitlements = col[2];
        } else if (!strcmp(k, "link_symmap") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->symmap = col[2];
        } else if (!strcmp(k, "link_entry") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->entry = col[2];
        } else if (!strcmp(k, "link_install_name") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->install_name = col[2];
        } else if (!strcmp(k, "link_map") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->map_path = col[2];
        } else if (!strcmp(k, "link_dylib") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->dylib = strcmp(col[2], "0") != 0;
        } else if (!strcmp(k, "link_sign") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->sign = strcmp(col[2], "0") != 0;
        } else if (!strcmp(k, "link_sign_page") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            int pg = atoi(col[2]);
            if (pg != 4096 && pg != 16384) {
                rg_set_error(g, "line %zu: link_sign_page must be 4096 or 16384", lineno);
                return false;
            }
            lt->sign_page = (unsigned)pg;
        } else if (!strcmp(k, "link_threads") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            int th = atoi(col[2]);
            if (th < 1 || th > 64) {
                rg_set_error(g, "line %zu: link_threads out of range (1..64)", lineno);
                return false;
            }
            lt->threads = (unsigned)th;
        } else if (!strcmp(k, "link_trans") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->transitive = strcmp(col[2], "0") != 0;
        } else if (!strcmp(k, "link_sw_dep") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->sw_deps, col[2])) return false;
        } else if (!strcmp(k, "link_c_dep") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->c_deps, col[2])) return false;
        } else if (!strcmp(k, "link_fw_dep") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->fw_deps, col[2])) return false;
        } else if (!strcmp(k, "link_input") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &lt->inputs, col[2])) return false;
        } else if (!strcmp(k, "link_filelist") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &lt->filelists, col[2])) return false;
        } else if (!strcmp(k, "link_fw_dir") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->fw_dirs, col[2])) return false;
        } else if (!strcmp(k, "link_lib_dir") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->lib_dirs, col[2])) return false;
        } else if (!strcmp(k, "link_lib") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->libs, col[2])) return false;
        } else if (!strcmp(k, "link_framework") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->frameworks, col[2])) return false;
        } else if (!strcmp(k, "link_weak_framework") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->weak_frameworks, col[2])) return false;
        } else if (!strcmp(k, "link_rpath") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str_uniq(g, &lt->rpaths, col[2])) return false;
        } else if (!strcmp(k, "link_flag") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            if (!rg_push_str(g, &lt->flags, col[2])) return false;
        } else if (!strcmp(k, "link_info_plist") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->info_plist = col[2];
        } else if (!strcmp(k, "link_app_bundle") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->app_bundle = col[2];
        } else if (!strcmp(k, "link_dsym") && ncol >= 3) {
            RgLinkTarget *lt = rg_find_link(g, col[1]);
            if (!lt) { rg_set_error(g, "line %zu: unknown link target %s", lineno, col[1]); return false; }
            lt->emit_dsym = strcmp(col[2], "0") != 0;
        } else if (!strcmp(k, "resource") && ncol >= 2) {
            const char *src = col[1];
            const char *dest = ncol >= 3 ? col[2] : NULL;
            const char *mode = ncol >= 4 ? col[3] : NULL;
            RgResKind rk = RG_RES_COPY;
            bool use_tool = false;
            if (mode && !strcmp(mode, "copy")) {
                rk = RG_RES_COPY;
            } else {
                rg_detect_res_kind(src, &rk);
                if (mode && !strcmp(mode, "tool")) use_tool = true;
                else if (mode && strcmp(mode, "auto") && strcmp(mode, "c23")) {
                    rg_set_error(g, "line %zu: unknown resource mode '%s'", lineno, mode);
                    return false;
                }
            }
            if (!rg_add_res(g, rk, src, dest, NULL, use_tool)) return false;
        } else if (!strcmp(k, "res") && ncol >= 3) {
            const char *rk_s = col[1];
            const char *src = col[2];
            const char *dest = ncol >= 4 ? col[3] : NULL;
            const char *extra = ncol >= 5 ? col[4] : NULL;
            RgResKind rk = RG_RES_COPY;
            bool use_tool = false;
            if (!strcmp(rk_s, "auto")) rg_detect_res_kind(src, &rk);
            else if (!strcmp(rk_s, "xcassets")) rk = RG_RES_XCASSETS;
            else if (!strcmp(rk_s, "xcstrings")) rk = RG_RES_XCSTRINGS;
            else if (!strcmp(rk_s, "xcstrings_tool")) { rk = RG_RES_XCSTRINGS; use_tool = true; }
            else if (!strcmp(rk_s, "coreml") || !strcmp(rk_s, "mlmodel") || !strcmp(rk_s, "mlpackage"))
                rk = RG_RES_COREML;
            else if (!strcmp(rk_s, "storyboard") || !strcmp(rk_s, "xib") || !strcmp(rk_s, "ib"))
                rk = RG_RES_IB;
            else if (!strcmp(rk_s, "copy")) rk = RG_RES_COPY;
            else {
                rg_set_error(g, "line %zu: unknown resource kind '%s'", lineno, rk_s);
                return false;
            }
            if (!rg_add_res(g, rk, src, dest, extra, use_tool)) return false;
        } else if (!strcmp(k, "res_xcassets") && ncol >= 2) {
            if (!rg_add_res(g, RG_RES_XCASSETS, col[1], ncol >= 3 ? col[2] : NULL, NULL, false))
                return false;
        } else if (!strcmp(k, "res_xcstrings") && ncol >= 2) {
            if (!rg_add_res(g, RG_RES_XCSTRINGS, col[1], ncol >= 3 ? col[2] : NULL,
                            ncol >= 4 ? col[3] : NULL, false))
                return false;
        } else if (!strcmp(k, "res_xcstrings_tool") && ncol >= 2) {
            if (!rg_add_res(g, RG_RES_XCSTRINGS, col[1], ncol >= 3 ? col[2] : NULL,
                            ncol >= 4 ? col[3] : NULL, true))
                return false;
        } else if (!strcmp(k, "res_coreml") && ncol >= 2) {
            if (!rg_add_res(g, RG_RES_COREML, col[1], ncol >= 3 ? col[2] : NULL, NULL, false))
                return false;
        } else if (!strcmp(k, "res_ib") && ncol >= 2) {
            if (!rg_add_res(g, RG_RES_IB, col[1], ncol >= 3 ? col[2] : NULL, NULL, false))
                return false;
        } else if (!strcmp(k, "res_copy") && ncol >= 2) {
            if (!rg_add_res(g, RG_RES_COPY, col[1], ncol >= 3 ? col[2] : NULL, NULL, false))
                return false;
        } else {
            rg_set_error(g, "%s:%zu: unrecognized record '%s' (%zu cols)", path, lineno, k, ncol);
            return false;
        }
    }
    return true;
}

typedef struct RgVisited {
    dev_t dev;
    ino_t ino;
} RgVisited;

typedef struct RgWalk {
    RgGraph *g;
    RgStrs *out;
    const RgStrs *excludes;
    bool swift_mode;
    bool follow;
    RgVisited *seen;
    size_t seen_count, seen_cap;
} RgWalk;

static bool rg_seen_dir(RgWalk *w, dev_t dev, ino_t ino) {
    for (size_t i = 0; i < w->seen_count; ++i)
        if (w->seen[i].dev == dev && w->seen[i].ino == ino) return true;
    if (w->seen_count == w->seen_cap) {
        size_t ncap = w->seen_cap ? w->seen_cap * 2 : 32;
        RgVisited *v = realloc(w->seen, ncap * sizeof(*v));
        if (!v) return true;
        w->seen = v;
        w->seen_cap = ncap;
    }
    w->seen[w->seen_count++] = (RgVisited){dev, ino};
    return false;
}

static bool rg_excluded(const RgStrs *excludes, const char *path) {
    for (size_t i = 0; i < excludes->count; ++i)
        if (rd_under(path, excludes->items[i])) return true;
    return false;
}

static bool rg_is_c_source(const char *name) {
    const char *ext = strrchr(name, '.');
    if (!ext) return false;
    return !strcmp(ext, ".c") || !strcmp(ext, ".m") || !strcmp(ext, ".mm") ||
           !strcmp(ext, ".cpp") || !strcmp(ext, ".cc") || !strcmp(ext, ".S");
}

static bool rg_walk_dir(RgWalk *w, const char *dir, unsigned depth) {
    if (depth > 128) return true;
    struct stat st;
    if (w->follow ? stat(dir, &st) : lstat(dir, &st)) return true;
    if (!S_ISDIR(st.st_mode)) return true;
    if (rg_seen_dir(w, st.st_dev, st.st_ino)) return true;
    DIR *dp = opendir(dir);
    if (!dp) {
        rg_set_error(w->g, "cannot open directory %s: %s", dir, strerror(errno));
        return false;
    }
    struct dirent *ent;
    bool ok = true;
    while (ok && (ent = readdir(dp)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char *child = rg_fmt(w->g, "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", ent->d_name);
        if (!child) { ok = false; break; }
        if (w->excludes && rg_excluded(w->excludes, child)) continue;
        struct stat cst;
        if (w->follow ? stat(child, &cst) : lstat(child, &cst)) continue;
        if (S_ISDIR(cst.st_mode)) {
            ok = rg_walk_dir(w, child, depth + 1);
        } else if (S_ISREG(cst.st_mode)) {
            bool take = w->swift_mode ? rd_suffix(ent->d_name, ".swift") : rg_is_c_source(ent->d_name);
            if (take) ok = rg_push_str(w->g, w->out, child);
        }
    }
    closedir(dp);
    return ok;
}

static void rg_sort_dedup(RgStrs *list) {
    if (list->count < 2) return;
    qsort(list->items, list->count, sizeof(*list->items), rd_order);
    size_t n = 1;
    for (size_t i = 1; i < list->count; ++i)
        if (strcmp(list->items[i], list->items[n - 1]))
            list->items[n++] = list->items[i];
    list->count = n;
}

static bool rg_collect_sources(RgGraph *g) {
    for (size_t i = 0; i < g->c_count; ++i) {
        RgCTarget *ct = &g->c_targets[i];
        if (ct->skip_compile || ct->explicit_files) {
            rg_sort_dedup(&ct->files);
            continue;
        }
        RgStrs abs_ex = {0};
        for (size_t j = 0; j < ct->excludes.count; ++j) {
            const char *p = rg_fmt(g, "%s/%s", ct->src_root, ct->excludes.items[j]);
            if (!p || !rg_push_str(g, &abs_ex, p)) return false;
        }
        RgWalk w = {.g = g, .out = &ct->files, .excludes = &abs_ex, .swift_mode = false, .follow = false};
        bool ok = rg_walk_dir(&w, ct->src_root, 0);
        free(w.seen);
        if (!ok) return false;
        rg_sort_dedup(&ct->files);
        if (!ct->files.count) {
            rg_set_error(g, "c_target %s has no C/ObjC sources in %s", ct->name, ct->src_root);
            return false;
        }
    }
    for (size_t i = 0; i < g->sw_count; ++i) {
        RgSwTarget *st = &g->sw_targets[i];
        for (size_t j = 0; j < st->dirs.count; ++j) {
            RgWalk w = {
                .g = g, .out = &st->files, .excludes = &st->excludes,
                .swift_mode = true, .follow = st->dir_follow[j] != 0
            };
            bool ok = rg_walk_dir(&w, st->dirs.items[j], 0);
            free(w.seen);
            if (!ok) return false;
        }
        rg_sort_dedup(&st->files);
        st->src_count = st->files.count;
        st->all_count = st->files.count + (st->has_resources ? 1 : 0);
        if (!st->src_count) {
            rg_set_error(g, "sw_target %s has no Swift sources", st->name);
            return false;
        }
    }
    return true;
}

static bool rg_push_idx_uniq(RgGraph *g, size_t **arr, size_t *count, size_t *cap, size_t v) {
    for (size_t i = 0; i < *count; ++i)
        if ((*arr)[i] == v) return true;
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 8;
        size_t *n = rg_alloc(g, ncap * sizeof(*n));
        if (!n) return false;
        if (*count) memcpy(n, *arr, *count * sizeof(*n));
        *arr = n;
        *cap = ncap;
    }
    (*arr)[(*count)++] = v;
    return true;
}

static bool rg_dfs_deps(RgGraph *g, size_t idx, unsigned char *vis,
                        size_t **sw_out, size_t *sw_n, size_t *sw_cap,
                        size_t **c_out, size_t *c_n, size_t *c_cap,
                        size_t **fw_out, size_t *fw_n, size_t *fw_cap) {
    const RgSwTarget *t = &g->sw_targets[idx];
    for (size_t i = 0; i < t->c_deps.count; ++i) {
        RgCTarget *ct = rg_find_c(g, t->c_deps.items[i]);
        if (!ct) { rg_set_error(g, "%s references unknown c_target %s", t->name, t->c_deps.items[i]); return false; }
        if (!rg_push_idx_uniq(g, c_out, c_n, c_cap, (size_t)(ct - g->c_targets))) return false;
    }
    for (size_t i = 0; i < t->fw_deps.count; ++i) {
        RgFw *fw = rg_find_fw(g, t->fw_deps.items[i]);
        if (!fw) { rg_set_error(g, "%s references unknown framework %s", t->name, t->fw_deps.items[i]); return false; }
        if (!rg_push_idx_uniq(g, fw_out, fw_n, fw_cap, (size_t)(fw - g->fws))) return false;
    }
    for (size_t i = 0; i < t->direct_count; ++i) {
        size_t d = t->direct_deps[i];
        if (vis[d] == 1) {
            rg_set_error(g, "dependency cycle involving %s -> %s", t->name, g->sw_targets[d].name);
            return false;
        }
        if (vis[d] == 2) continue;
        vis[d] = 1;
        if (!rg_dfs_deps(g, d, vis, sw_out, sw_n, sw_cap, c_out, c_n, c_cap, fw_out, fw_n, fw_cap))
            return false;
        vis[d] = 2;
        if (!rg_push_idx_uniq(g, sw_out, sw_n, sw_cap, d)) return false;
    }
    return true;
}

static size_t rg_compute_depth(RgGraph *graph, size_t idx, size_t *depth_memo,
                               size_t *critical_path_memo, const size_t *child_off,
                               const size_t *children) {
    if (depth_memo[idx]) return depth_memo[idx];
    size_t max_child_depth = 0, longest_child_path = 0;
    for (size_t pos = child_off[idx]; pos < child_off[idx + 1]; ++pos) {
        size_t child_idx = children[pos];
        size_t child_depth = rg_compute_depth(graph, child_idx, depth_memo, critical_path_memo,
                                              child_off, children);
        if (child_depth > max_child_depth) max_child_depth = child_depth;
        if (critical_path_memo[child_idx] > longest_child_path)
            longest_child_path = critical_path_memo[child_idx];
    }
    depth_memo[idx] = max_child_depth + 1;
    size_t own_files = graph->sw_targets[idx].src_count ? graph->sw_targets[idx].src_count : 1;
    critical_path_memo[idx] = own_files + longest_child_path;
    return depth_memo[idx];
}

static bool rg_resolve_links(RgGraph *g) {
    for (size_t i = 0; i < g->link_count; ++i) {
        RgLinkTarget *lt = &g->links[i];
        size_t sw_cap = 0, c_cap = 0, fw_cap = 0;
        for (size_t j = 0; j < lt->sw_deps.count; ++j) {
            RgSwTarget *st = rg_find_sw(g, lt->sw_deps.items[j]);
            if (!st) {
                rg_set_error(g, "link %s references unknown sw_target %s",
                             lt->name, lt->sw_deps.items[j]);
                return false;
            }
            size_t si = (size_t)(st - g->sw_targets);
            if (lt->transitive) {
                for (size_t k = 0; k < st->all_sw_count; ++k)
                    if (!rg_push_idx_uniq(g, &lt->all_sw_deps, &lt->all_sw_count, &sw_cap, st->all_sw_deps[k]))
                        return false;
                for (size_t k = 0; k < st->all_c_count; ++k)
                    if (!rg_push_idx_uniq(g, &lt->all_c_deps, &lt->all_c_count, &c_cap, st->all_c_deps[k]))
                        return false;
                for (size_t k = 0; k < st->all_fw_count; ++k)
                    if (!rg_push_idx_uniq(g, &lt->all_fw_deps, &lt->all_fw_count, &fw_cap, st->all_fw_deps[k]))
                        return false;
            }
            if (!rg_push_idx_uniq(g, &lt->all_sw_deps, &lt->all_sw_count, &sw_cap, si))
                return false;
        }
        for (size_t j = 0; j < lt->c_deps.count; ++j) {
            RgCTarget *ct = rg_find_c(g, lt->c_deps.items[j]);
            if (!ct) {
                rg_set_error(g, "link %s references unknown c_target %s",
                             lt->name, lt->c_deps.items[j]);
                return false;
            }
            if (!rg_push_idx_uniq(g, &lt->all_c_deps, &lt->all_c_count, &c_cap, (size_t)(ct - g->c_targets)))
                return false;
        }
        for (size_t j = 0; j < lt->fw_deps.count; ++j) {
            RgFw *fw = rg_find_fw(g, lt->fw_deps.items[j]);
            if (!fw) {
                rg_set_error(g, "link %s references unknown framework %s",
                             lt->name, lt->fw_deps.items[j]);
                return false;
            }
            if (!rg_push_idx_uniq(g, &lt->all_fw_deps, &lt->all_fw_count, &fw_cap, (size_t)(fw - g->fws)))
                return false;
        }
        if (lt->output_path[0] == '/') {
            lt->resolved_output = lt->output_path;
        } else {
            lt->resolved_output = rg_fmt(g, "%s%s%s", g->o.output_dir,
                                         g->o.output_dir[strlen(g->o.output_dir) - 1] == '/' ? "" : "/",
                                         lt->output_path);
            if (!lt->resolved_output) return false;
        }
    }
    return true;
}

static bool rg_resolve_graph(RgGraph *g) {
    size_t n = g->sw_count;
    if (!n && !g->res_count && !(g->c_count && g->link_count)) {
        rg_set_error(g, "graph contains no Swift targets");
        return false;
    }
    if (!n) return rg_resolve_links(g);
    for (size_t i = 0; i < n; ++i) {
        RgSwTarget *t = &g->sw_targets[i];
        size_t cap = 0;
        for (size_t j = 0; j < t->sw_deps.count; ++j) {
            RgSwTarget *dep = rg_find_sw(g, t->sw_deps.items[j]);
            if (!dep) { rg_set_error(g, "%s references unknown sw_target %s", t->name, t->sw_deps.items[j]); return false; }
            size_t di = (size_t)(dep - g->sw_targets);
            if (di == i) { rg_set_error(g, "self-dependency on %s", t->name); return false; }
            if (!rg_push_idx_uniq(g, &t->direct_deps, &t->direct_count, &cap, di)) return false;
        }
        t->remaining_deps = t->direct_count;
    }

    unsigned char *vis = rg_alloc(g, n);
    if (!vis) return false;
    for (size_t i = 0; i < n; ++i) {
        memset(vis, 0, n);
        vis[i] = 1;
        size_t sw_cap = 0, c_cap = 0, fw_cap = 0;
        RgSwTarget *t = &g->sw_targets[i];
        if (!rg_dfs_deps(g, i, vis, &t->all_sw_deps, &t->all_sw_count, &sw_cap,
                         &t->all_c_deps, &t->all_c_count, &c_cap,
                         &t->all_fw_deps, &t->all_fw_count, &fw_cap))
            return false;
    }

    /* Build reverse adjacency list to compute critical-path depth. */
    size_t *child_cnt = rg_alloc(g, n * sizeof(*child_cnt));
    size_t *child_off = rg_alloc(g, (n + 1) * sizeof(*child_off));
    if (!child_cnt || !child_off) return false;
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j < g->sw_targets[i].direct_count; ++j)
            child_cnt[g->sw_targets[i].direct_deps[j]]++;
    size_t total_edges = 0;
    for (size_t i = 0; i < n; ++i) {
        child_off[i] = total_edges;
        total_edges += child_cnt[i];
        child_cnt[i] = 0;
    }
    child_off[n] = total_edges;
    size_t *children = rg_alloc(g, (total_edges ? total_edges : 1) * sizeof(*children));
    size_t *memo = rg_alloc(g, n * sizeof(*memo));
    size_t *critical_path_memo = rg_alloc(g, n * sizeof(*critical_path_memo));
    if (!children || !memo || !critical_path_memo) return false;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < g->sw_targets[i].direct_count; ++j) {
            size_t d = g->sw_targets[i].direct_deps[j];
            children[child_off[d] + child_cnt[d]++] = i;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        g->sw_targets[i].down_depth = rg_compute_depth(g, i, memo, critical_path_memo,
                                                       child_off, children);
        g->sw_targets[i].critical_path_files = critical_path_memo[i];
    }
    return rg_resolve_links(g);
}

static bool rg_spawn_bg(const char *const *argv, size_t argc, const char *out_path,
                        const char *err_path, pid_t *pid_out) {
    char **mut = calloc(argc + 1, sizeof(*mut));
    if (!mut) return false;
    for (size_t i = 0; i < argc; ++i) mut[i] = (char *)argv[i];
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    int rc = posix_spawn_file_actions_init(&fa);
    if (rc) { free(mut); return false; }
    rc = posix_spawnattr_init(&attr);
    if (rc) { posix_spawn_file_actions_destroy(&fa); free(mut); return false; }
    rc = posix_spawnattr_setpgroup(&attr, 0);
    if (!rc) rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    if (!rc && out_path)
        rc = posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, out_path,
                                              O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (!rc && err_path)
        rc = posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, err_path,
                                              O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t pid = -1;
    if (!rc) rc = posix_spawnp(&pid, mut[0], &fa, &attr, mut, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    free(mut);
    if (rc) return false;
    *pid_out = pid;
    return true;
}

/* TRACK 1: Parallel C / ObjC / C++ / ASM static libraries */

typedef struct RgCJob {
    size_t target_idx;
    const char *src;
    const char *obj;
    const char *err_log;
    const char *compiler;
    const char *lang_mode; /* c, m, mm, cpp, S */
} RgCJob;

typedef struct RgCRun {
    pid_t pid;
    size_t job_idx;
    double deadline;
} RgCRun;

static const char *rg_c_lang_kind(const char *path) {
    const char *ext = strrchr(path, '.');
    if (!ext) return "c";
    if (!strcmp(ext, ".m")) return "m";
    if (!strcmp(ext, ".mm")) return "mm";
    if (!strcmp(ext, ".cpp") || !strcmp(ext, ".cc")) return "cpp";
    if (!strcmp(ext, ".S")) return "S";
    return "c";
}

static bool rg_archive_c_target(RgGraph *g, RgCTarget *ct, const char *obj_dir, const char *lib_dir) {
    const char *lib_path = rg_fmt(g, "%s/lib%s.a", lib_dir, ct->name);
    if (!lib_path) return false;
    unlink(lib_path);
    const char *ar = g->o.ar ? g->o.ar : "/usr/bin/ar";
    RgStrs args = {0};
    if (!rg_push_str(g, &args, ar) || !rg_push_str(g, &args, "rcs") ||
        !rg_push_str(g, &args, lib_path))
        return false;
    for (size_t i = 0; i < ct->files.count; ++i) {
        const char *src = ct->files.items[i];
        size_t base_len = strlen(ct->src_root);
        const char *rel = rd_under(src, ct->src_root) ? src + base_len : rb_leaf(src);
        while (*rel == '/') ++rel;
        char *flat = rg_strdup(g, rel);
        if (!flat) return false;
        for (char *p = flat; *p; ++p) if (*p == '/') *p = '_';
        const char *obj = rg_fmt(g, "%s/%s.o", obj_dir, flat);
        if (!obj || !rg_push_str(g, &args, obj)) return false;
    }
    const char *err_log = rg_fmt(g, "%s/ar.err", obj_dir);
    pid_t pid = -1;
    if (!err_log || !rg_spawn_bg(args.items, args.count, "/dev/null", err_log, &pid)) {
        rg_set_error(g, "cannot spawn ar for %s", ct->name);
        return false;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || !rg_file_nonempty(lib_path)) {
        char snip[384];
        rg_read_snippet(err_log, snip, sizeof(snip));
        rg_set_error(g, "ar failed for %s: %s", ct->name, snip);
        return false;
    }
    ct->lib_path = lib_path;
    ct->archived = true;
    return true;
}

/* Weight ready targets by file count and downstream critical-path work. */
static size_t rg_target_weight(const RgSwTarget *t) {
    size_t files = t->src_count ? t->src_count : 1;
    return t->down_depth > 1 ? files * 2 + (t->critical_path_files / 4) : files;
}

static unsigned rg_host_cpus(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n <= 0) return 8;
    if (n < 2) return 2;
    if (n > 64) return 64;
    return (unsigned)n;
}

static void *rg_run_c_track(void *arg) {
    RgGraph *g = arg;
    double t0 = rb_now();
    const char *c_obj_root = rg_fmt(g, "%s/c/obj", g->o.output_dir);
    const char *c_lib_root = rg_fmt(g, "%s/c/lib", g->o.output_dir);
    if (!c_obj_root || !c_lib_root || !rg_mkdir_p(c_obj_root) || !rg_mkdir_p(c_lib_root)) {
        rg_set_error(g, "cannot create C output directories under %s", g->o.output_dir);
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        g->c_ms = rb_now() - t0;
        return NULL;
    }

    size_t total_jobs = 0, active_targets = 0;
    for (size_t i = 0; i < g->c_count; ++i) {
        if (!g->c_targets[i].skip_compile && g->c_targets[i].files.count) {
            total_jobs += g->c_targets[i].files.count;
            active_targets++;
        }
    }
    g->c_files_total = total_jobs;
    if (!total_jobs) {
        g->c_ms = rb_now() - t0;
        return NULL;
    }

    RgCJob *jobs = calloc(total_jobs, sizeof(*jobs));
    const char **obj_dirs = calloc(g->c_count ? g->c_count : 1, sizeof(*obj_dirs));
    if (!jobs || !obj_dirs) {
        free(jobs);
        free(obj_dirs);
        rg_set_error(g, "out of memory preparing C jobs");
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        g->c_ms = rb_now() - t0;
        return NULL;
    }

    const char *cc = g->o.cc ? g->o.cc : "/usr/bin/clang";
    const char *cxx = g->o.cxx ? g->o.cxx : "/usr/bin/clang++";
    const char *triple = (g->o.target_triple && strstr(g->o.target_triple, "arm64-apple-"))
        ? g->o.target_triple
        : (g->o.target_triple && strstr(g->o.target_triple, "macos"))
            ? rg_fmt(g, "arm64-apple-macos%s", g->o.minimum_os)
            : (g->o.target_triple && strstr(g->o.target_triple, "ios") &&
               !strstr(g->o.target_triple, "simulator"))
                ? rg_fmt(g, "arm64-apple-ios%s", g->o.minimum_os)
                : rg_fmt(g, "arm64-apple-ios%s-simulator", g->o.minimum_os);
    size_t nj = 0;
    size_t ok_files = 0, libs_ok = 0, c_cached = 0;
    /* Hash shared C/ObjC toolchain settings once instead of repeating per target. */
    BCDigest shared_c_key = bc_sha256("rg-c-v1", 7);
    {
        char tool_stamp[192] = "";
        const char *archiver_path = g->o.ar ? g->o.ar : "/usr/bin/ar";
        if (rb_stat_stamp(cc, tool_stamp)) { rb_mix(&shared_c_key, cc); rb_mix(&shared_c_key, tool_stamp); }
        if (rb_stat_stamp(cxx, tool_stamp)) { rb_mix(&shared_c_key, cxx); rb_mix(&shared_c_key, tool_stamp); }
        if (rb_stat_stamp(archiver_path, tool_stamp)) { rb_mix(&shared_c_key, archiver_path); rb_mix(&shared_c_key, tool_stamp); }
        rb_mix(&shared_c_key, g->o.sdk ? g->o.sdk : "");
        rb_mix(&shared_c_key, g->o.minimum_os ? g->o.minimum_os : "");
        rb_mix(&shared_c_key, triple ? triple : "");
        rb_mix(&shared_c_key, g->o.release ? "rel1" : "rel0");
        for (size_t k = 0; k < g->c_defines.count; ++k) rb_mix(&shared_c_key, g->c_defines.items[k]);
        for (size_t k = 0; k < g->c_flags.count; ++k) rb_mix(&shared_c_key, g->c_flags.items[k]);
    }
    for (size_t i = 0; i < g->c_count; ++i) {
        RgCTarget *ct = &g->c_targets[i];
        if (ct->skip_compile || !ct->files.count) continue;
        obj_dirs[i] = rg_fmt(g, "%s/%s", c_obj_root, ct->name);
        if (!obj_dirs[i] || !rg_mkdir_p(obj_dirs[i])) {
            rg_set_error(g, "cannot create C obj dir %s", ct->name);
            if (!g->o.keep_going) atomic_store(&g->stop, 1);
            goto cleanup;
        }
        /* Compute per-target C cache key using APFS generation stamps. */
        bool ckey_ok = true;
        BCDigest ck = shared_c_key;
        rb_mix(&ck, ct->name);
        for (size_t k = 0; k < ct->cflags.count; ++k) rb_mix(&ck, ct->cflags.items[k]);
        uint8_t gd[32];
        if (ct->modulemap) {
            if (fs_gen_path(ct->modulemap, gd)) {
                BCDigest p[2] = {ck, {0}}; memcpy(p[1].bytes, gd, 32); ck = bc_sha256(p, sizeof(p));
            } else ckey_ok = false;
        }
        if (ckey_ok && ct->src_root) {
            if (fs_gen_source(ct->src_root, gd)) {
                BCDigest p[2] = {ck, {0}}; memcpy(p[1].bytes, gd, 32); ck = bc_sha256(p, sizeof(p));
            } else ckey_ok = false;
        }
        for (size_t k = 0; ckey_ok && k < ct->incs.count; ++k) {
            if (fs_gen_source(ct->incs.items[k], gd)) {
                BCDigest p[2] = {ck, {0}}; memcpy(p[1].bytes, gd, 32); ck = bc_sha256(p, sizeof(p));
            } else ckey_ok = false;
        }
        for (size_t j = 0; ckey_ok && j < ct->files.count; ++j) {
            if (fs_gen_path(ct->files.items[j], gd)) {
                BCDigest p[2] = {ck, {0}}; memcpy(p[1].bytes, gd, 32); ck = bc_sha256(p, sizeof(p));
            } else ckey_ok = false;
        }
        if (ckey_ok) {
            char hex[65];
            rb_digest_hex(ck.bytes, 32, hex);
            ct->cache_key = rg_strdup(g, hex);
            const char *key_p = rg_fmt(g, "%s/.key", obj_dirs[i]);
            const char *lib_p = rg_fmt(g, "%s/lib%s.a", c_lib_root, ct->name);
            char have[128];
            if (!g->o.cold && key_p && lib_p && rg_file_nonempty(lib_p) &&
                rb_read_small(key_p, have, sizeof(have)) && !strcmp(have, hex)) {
                ct->lib_path = lib_p;
                ct->done_count = ct->files.count;
                ok_files += ct->files.count;
                libs_ok++;
                c_cached++;
                pthread_mutex_lock(&g->state_mu);
                ct->archived = true;
                pthread_cond_broadcast(&g->state_cv);
                pthread_mutex_unlock(&g->state_mu);
                continue;
            }
        }
        for (size_t j = 0; j < ct->files.count; ++j) {
            const char *src = ct->files.items[j];
            size_t base_len = strlen(ct->src_root);
            const char *rel = rd_under(src, ct->src_root) ? src + base_len : rb_leaf(src);
            while (*rel == '/') ++rel;
            char *flat = rg_strdup(g, rel);
            if (!flat) { rg_set_error(g, "out of memory"); goto cleanup; }
            for (char *p = flat; *p; ++p) if (*p == '/') *p = '_';
            const char *kind = rg_c_lang_kind(src);
            bool is_cxx = !strcmp(kind, "cpp") || !strcmp(kind, "mm");
            jobs[nj++] = (RgCJob){
                .target_idx = i,
                .src = src,
                .obj = rg_fmt(g, "%s/%s.o", obj_dirs[i], flat),
                .err_log = rg_fmt(g, "%s/%s.err", obj_dirs[i], flat),
                .compiler = is_cxx ? cxx : cc,
                .lang_mode = kind,
            };
        }
    }

    size_t max_c = g->o.c_jobs ? g->o.c_jobs : rg_host_cpus();
    RgCRun *runs = calloc(max_c, sizeof(*runs));
    if (!runs) { rg_set_error(g, "out of memory"); goto cleanup; }
    size_t nrun = 0, next = 0;

    while ((next < nj || nrun > 0) && !(atomic_load(&g->stop) && !g->o.keep_going)) {
        while (next < nj && nrun < max_c && !atomic_load(&g->stop)) {
            const RgCJob *jb = &jobs[next];
            const RgCTarget *ct = &g->c_targets[jb->target_idx];
            RgStrs args = {0};
            bool ok = rg_push_str(g, &args, jb->compiler) &&
                      rg_push_str(g, &args, "-target") && rg_push_str(g, &args, triple) &&
                      rg_push_str(g, &args, "-isysroot") && rg_push_str(g, &args, g->o.sdk);
            for (size_t k = 0; ok && k < g->c_flags.count; ++k)
                ok = rg_push_str(g, &args, g->c_flags.items[k]);
            if (ok && !g->c_flags.count)
                ok = rg_push_str(g, &args, "-O2") && rg_push_str(g, &args, "-w");
            for (size_t k = 0; ok && k < g->c_defines.count; ++k) {
                const char *d = rg_fmt(g, "-D%s", g->c_defines.items[k]);
                ok = d && rg_push_str(g, &args, d);
            }
            if (ok && (!strcmp(jb->lang_mode, "m") || !strcmp(jb->lang_mode, "mm")))
                ok = rg_push_str(g, &args, "-fobjc-arc") && rg_push_str(g, &args, "-fmodules");
            if (ok && (!strcmp(jb->lang_mode, "cpp") || !strcmp(jb->lang_mode, "mm")))
                ok = rg_push_str(g, &args, "-std=c++17");
            for (size_t k = 0; ok && k < ct->incs.count; ++k) {
                const char *inc = rg_fmt(g, "-I%s", ct->incs.items[k]);
                ok = inc && rg_push_str(g, &args, inc);
            }
            for (size_t k = 0; ok && k < ct->cflags.count; ++k)
                ok = rg_push_str(g, &args, ct->cflags.items[k]);
            ok = ok && rg_push_str(g, &args, "-c") && rg_push_str(g, &args, jb->src) &&
                 rg_push_str(g, &args, "-o") && rg_push_str(g, &args, jb->obj);
            pid_t pid = -1;
            if (!ok || !rg_spawn_bg(args.items, args.count, "/dev/null", jb->err_log, &pid)) {
                rg_set_error(g, "cannot spawn C compiler for %s", jb->src);
                if (!g->o.keep_going) atomic_store(&g->stop, 1);
                break;
            }
            runs[nrun++] = (RgCRun){pid, next, rb_now() + (double)g->o.timeout_sec * 1000.0};
            next++;
        }

        if (!nrun) break;
        double now = rb_now();
        bool reaped = false;
        for (size_t i = 0; i < nrun;) {
            int status = 0;
            pid_t r = waitpid(runs[i].pid, &status, WNOHANG);
            if (r == 0) {
                if (now >= runs[i].deadline) {
                    kill(-runs[i].pid, SIGKILL);
                    while (waitpid(runs[i].pid, &status, 0) < 0 && errno == EINTR) {}
                    r = runs[i].pid;
                    status = -1;
                } else {
                    ++i;
                    continue;
                }
            }
            reaped = true;
            const RgCJob *jb = &jobs[runs[i].job_idx];
            RgCTarget *ct = &g->c_targets[jb->target_idx];
            bool ok = r > 0 && status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
                      rg_file_nonempty(jb->obj);
            if (ok) {
                ok_files++;
                ct->done_count++;
                if (ct->done_count == ct->files.count && !ct->fail_count) {
                    if (rg_archive_c_target(g, ct, obj_dirs[jb->target_idx], c_lib_root)) {
                        if (ct->cache_key) {
                            const char *key_p = rg_fmt(g, "%s/.key", obj_dirs[jb->target_idx]);
                            if (key_p) rb_write_atomic_text(key_p, ct->cache_key);
                        }
                        libs_ok++;
                        pthread_mutex_lock(&g->state_mu);
                        ct->archived = true;
                        pthread_cond_broadcast(&g->state_cv);
                        pthread_mutex_unlock(&g->state_mu);
                    } else {
                        pthread_mutex_lock(&g->state_mu);
                        ct->fail_count++;
                        if (!g->o.keep_going) atomic_store(&g->stop, 1);
                        pthread_cond_broadcast(&g->state_cv);
                        pthread_mutex_unlock(&g->state_mu);
                    }
                }
            } else {
                pthread_mutex_lock(&g->state_mu);
                ct->fail_count++;
                if (!g->o.keep_going) atomic_store(&g->stop, 1);
                pthread_cond_broadcast(&g->state_cv);
                pthread_mutex_unlock(&g->state_mu);
                char snip[384];
                rg_read_snippet(jb->err_log, snip, sizeof(snip));
                rg_set_error(g, "C compile failed (%s): %s: %s", ct->name, jb->src, snip);
            }
            runs[i] = runs[--nrun];
        }
        if (!reaped) {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, NULL);
        }
    }

    if (atomic_load(&g->stop) && !g->o.keep_going) {
        for (size_t i = 0; i < nrun; ++i) {
            kill(-runs[i].pid, SIGKILL);
            int st = 0;
            while (waitpid(runs[i].pid, &st, 0) < 0 && errno == EINTR) {}
        }
    }
    free(runs);
    g->c_files_ok = ok_files;
    g->c_libs_ok = libs_ok;
    g->c_targets_cached = c_cached;
    g->c_ms = rb_now() - t0;
    pthread_mutex_lock(&g->io_mu);
    printf("TRACK1_C_DONE %zu/%zu files, %zu/%zu .a libs (cached=%zu), wall=%.2fs\n",
           ok_files, total_jobs, libs_ok, active_targets, c_cached, g->c_ms / 1000.0);
    fflush(stdout);
    pthread_mutex_unlock(&g->io_mu);
cleanup:
    free(jobs);
    free(obj_dirs);
    pthread_mutex_lock(&g->state_mu);
    g->c_track_done = true;
    pthread_cond_broadcast(&g->state_cv);
    pthread_mutex_unlock(&g->state_mu);
    return NULL;
}

/* TRACK 2: Parallel critical-path Swift DAG scheduler */

typedef struct RgSwRun {
    pid_t pid;
    size_t target_idx;
    unsigned j;
    double t_start;
    double deadline;
} RgSwRun;

static bool rg_write_bundle_accessor(RgGraph *g, const RgSwTarget *t, const char *path) {
    const char *text = rg_fmt(
        g,
        "import Foundation\n"
        "private class BundleFinder {}\n"
        "extension Foundation.Bundle {\n"
        "    static nonisolated let module: Bundle = {\n"
        "        let candidates = [Bundle.main.resourceURL, Bundle(for: BundleFinder.self).resourceURL, Bundle.main.bundleURL]\n"
        "        for candidate in candidates {\n"
        "            let path = candidate?.appendingPathComponent(\"%s.bundle\")\n"
        "            if let bundle = path.flatMap(Bundle.init(url:)) { return bundle }\n"
        "        }\n"
        "        fatalError(\"no bundle\")\n"
        "    }()\n"
        "}\n",
        t->bundle_name ? t->bundle_name : t->name);
    return text && rg_write_file(path, text, strlen(text));
}

static bool rg_launch_swift(RgGraph *g, size_t idx, unsigned j, const char *rmi_dir,
                            const char *swift_root, RgSwRun *run_out) {
    RgSwTarget *t = &g->sw_targets[idx];
    const char *work = rg_fmt(g, "%s/%s/%s", swift_root, t->role, t->name);
    const char *rmi = rg_fmt(g, "%s/%s.rmi", rmi_dir, t->name);
    const char *ready_marker = rg_fmt(g, "%s/%s.rmi.ready", rmi_dir, t->name);
    if (!work || !rmi || !ready_marker || !rg_mkdir_p(work)) {
        rg_set_error(g, "cannot create work dir for %s", t->name);
        return false;
    }
    unlink(rmi);
    unlink(ready_marker);
    t->work_dir = work;
    t->rmi_path = rmi;
    t->rmi_ready_marker = ready_marker;
    t->rmi_ready = false;
    t->has_rmi_digest = false;
    t->dependents_unblocked = false;

    RgStrs batch_files = {0};
    for (size_t i = 0; i < t->files.count; ++i)
        if (!rg_push_str(g, &batch_files, t->files.items[i])) return false;
    if (t->has_resources) {
        const char *acc = rg_fmt(g, "%s/bundle_accessor.swift", work);
        if (!acc || !rg_write_bundle_accessor(g, t, acc) || !rg_push_str(g, &batch_files, acc)) {
            rg_set_error(g, "cannot write bundle_accessor.swift for %s", t->name);
            return false;
        }
    }
    t->all_count = batch_files.count;

    size_t tsv_len = 0;
    for (size_t i = 0; i < batch_files.count; ++i) {
        int obj_path_len = snprintf(NULL, 0, "%s/%zu.o", work, i);
        if (obj_path_len < 0) return false;
        tsv_len += strlen(batch_files.items[i]) + 1 + (size_t)obj_path_len + 1;
    }
    char *tsv = rg_alloc(g, tsv_len + 1);
    if (!tsv) return false;
    char *pos = tsv;
    for (size_t i = 0; i < batch_files.count; ++i) {
        const char *src = batch_files.items[i];
        int w = sprintf(pos, "%s\t%s/%zu.o\n", src, work, i);
        if (w < 0) return false;
        pos += w;
    }
    const char *btsv = rg_fmt(g, "%s/b.tsv", work);
    if (!btsv || !rg_write_file(btsv, tsv, (size_t)(pos - tsv))) {
        rg_set_error(g, "cannot write batch TSV for %s", t->name);
        return false;
    }

    RgStrs args = {0};
    const char *one_mode = g->o.one_mode ? g->o.one_mode : "only";
    const char *one_open = g->o.one_open ? g->o.one_open : "all";
    const char *triple = g->o.target_triple ? g->o.target_triple : "ios-simulator";
    bool ok = rg_push_str(g, &args, g->o.compiler) &&
              (!is_rapid_bin(g->o.compiler) || rg_push_str(g, &args, "compile")) &&
              rg_push_str(g, &args, "--batch") && rg_push_str(g, &args, btsv) &&
              rg_push_str(g, &args, "--target") && rg_push_str(g, &args, triple) &&
              rg_push_str(g, &args, "--minos") && rg_push_str(g, &args, g->o.minimum_os) &&
              rg_push_str(g, &args, "--sdk") && rg_push_str(g, &args, g->o.sdk_version) &&
              rg_push_str(g, &args, "-sdk") && rg_push_str(g, &args, g->o.sdk) &&
              rg_push_str(g, &args, "--module-name") && rg_push_str(g, &args, t->name) &&
              rg_push_str(g, &args, "-swift-version") && rg_push_str(g, &args, t->lang) &&
              rg_push_str(g, &args, "-parse-as-library") &&
              rg_push_str(g, &args, "-j") && rg_push_str(g, &args, rg_fmt(g, "%u", j)) &&
              rg_push_str(g, &args, "--emit-module-image") && rg_push_str(g, &args, rmi);
    if (ok && g->o.sdk_table)
        ok = rg_push_str(g, &args, "--sdk-table") && rg_push_str(g, &args, g->o.sdk_table);
    if (ok && g->o.sdk_image)
        ok = rg_push_str(g, &args, "--sdk-image") && rg_push_str(g, &args, g->o.sdk_image);
    if (ok)
        ok = rg_push_str(g, &args, rg_fmt(g, "--one=%s", one_mode));
    if (ok && strcmp(one_mode, "off")) {
        ok = rg_push_str(g, &args, rg_fmt(g, "--one-open=%s", one_open)) &&
             rg_push_str(g, &args, rg_fmt(g, "--one-report=%s/one.tsv", work));
    }
    if (ok && g->o.release) {
        bool has_opt = false;
        for (size_t i = 0; i < g->sw_flags.count; ++i)
            if (!strcmp(g->sw_flags.items[i], "-O") ||
                !strcmp(g->sw_flags.items[i], "-Onone") ||
                !strcmp(g->sw_flags.items[i], "-Osize")) { has_opt = true; break; }
        for (size_t i = 0; !has_opt && i < t->flags.count; ++i)
            if (!strcmp(t->flags.items[i], "-O") ||
                !strcmp(t->flags.items[i], "-Onone") ||
                !strcmp(t->flags.items[i], "-Osize")) { has_opt = true; break; }
        if (!has_opt) ok = rg_push_str(g, &args, "-O");
    }
    for (size_t i = 0; ok && i < g->sw_flags.count; ++i)
        ok = rg_push_str(g, &args, g->sw_flags.items[i]);
    for (size_t i = 0; ok && i < g->defines.count; ++i)
        ok = rg_push_str(g, &args, "-D") && rg_push_str(g, &args, g->defines.items[i]);
    if (ok && t->pkg)
        ok = rg_push_str(g, &args, "-package-name") && rg_push_str(g, &args, t->pkg);
    for (size_t i = 0; ok && i < t->flags.count; ++i)
        ok = rg_push_str(g, &args, t->flags.items[i]);

    /* Clang modulemaps and -I header paths (transitive C deps + direct sw_modulemap). */
    RgStrs seen_mm = {0}, seen_inc = {0}, seen_fw = {0};
    for (size_t i = 0; ok && i < t->all_c_count; ++i) {
        const RgCTarget *ct = &g->c_targets[t->all_c_deps[i]];
        if (ct->modulemap) {
            bool dup = false;
            for (size_t k = 0; k < seen_mm.count; ++k)
                if (!strcmp(seen_mm.items[k], ct->modulemap)) { dup = true; break; }
            if (!dup)
                ok = rg_push_str(g, &seen_mm, ct->modulemap) &&
                     rg_push_str(g, &args, "--clang-modulemap") &&
                     rg_push_str(g, &args, ct->modulemap);
        }
        const RgStrs *incs = ct->sw_incs.count ? &ct->sw_incs : &ct->incs;
        for (size_t k = 0; ok && k < incs->count; ++k) {
            const char *inc = incs->items[k];
            bool dup = false;
            for (size_t m = 0; m < seen_inc.count; ++m)
                if (!strcmp(seen_inc.items[m], inc)) { dup = true; break; }
            if (!dup)
                ok = rg_push_str(g, &seen_inc, inc) &&
                     rg_push_str(g, &args, "-I") &&
                     rg_push_str(g, &args, inc);
        }
    }
    for (size_t i = 0; ok && i < t->modmaps.count; ++i) {
        const char *mm = t->modmaps.items[i].map_path;
        const char *inc = t->modmaps.items[i].inc_dir;
        bool dup = false;
        for (size_t k = 0; k < seen_mm.count; ++k)
            if (!strcmp(seen_mm.items[k], mm)) { dup = true; break; }
        if (!dup)
            ok = rg_push_str(g, &seen_mm, mm) &&
                 rg_push_str(g, &args, "--clang-modulemap") &&
                 rg_push_str(g, &args, mm);
        dup = false;
        for (size_t k = 0; k < seen_inc.count; ++k)
            if (!strcmp(seen_inc.items[k], inc)) { dup = true; break; }
        if (ok && !dup)
            ok = rg_push_str(g, &seen_inc, inc) &&
                 rg_push_str(g, &args, "-I") &&
                 rg_push_str(g, &args, inc);
    }

    /* Binary framework slices (-F). */
    for (size_t i = 0; ok && i < t->all_fw_count; ++i) {
        const char *dir = g->fws[t->all_fw_deps[i]].dir;
        bool dup = false;
        for (size_t k = 0; k < seen_fw.count; ++k)
            if (!strcmp(seen_fw.items[k], dir)) { dup = true; break; }
        if (!dup)
            ok = rg_push_str(g, &seen_fw, dir) &&
                 rg_push_str(g, &args, "-F") &&
                 rg_push_str(g, &args, dir);
    }
    for (size_t i = 0; ok && i < t->fw_dirs.count; ++i) {
        const char *dir = t->fw_dirs.items[i];
        bool dup = false;
        for (size_t k = 0; k < seen_fw.count; ++k)
            if (!strcmp(seen_fw.items[k], dir)) { dup = true; break; }
        if (!dup)
            ok = rg_push_str(g, &seen_fw, dir) &&
                 rg_push_str(g, &args, "-F") &&
                 rg_push_str(g, &args, dir);
    }

    /* External macro plugins (-load-plugin-executable / -load-plugin-library / -plugin-path). */
    for (size_t i = 0; ok && i < t->plugin_execs.count; ++i)
        ok = rg_push_str(g, &args, "-load-plugin-executable") &&
             rg_push_str(g, &args, t->plugin_execs.items[i]);
    for (size_t i = 0; ok && i < t->plugin_libs.count; ++i)
        ok = rg_push_str(g, &args, "-load-plugin-library") &&
             rg_push_str(g, &args, t->plugin_libs.items[i]);
    for (size_t i = 0; ok && i < t->plugin_paths.count; ++i)
        ok = rg_push_str(g, &args, "-plugin-path") &&
             rg_push_str(g, &args, t->plugin_paths.items[i]);
    for (size_t i = 0; ok && i < g->o.plugin_paths.count; ++i) {
        const char *pp = g->o.plugin_paths.items[i];
        ok = rg_push_str(g, &args, rd_suffix(pp, ".dylib") ? "-load-plugin-library" : "-plugin-path") &&
             rg_push_str(g, &args, pp);
    }

    /* Transitive Swift dependency module images (--module-image). */
    for (size_t i = 0; ok && i < t->all_sw_count; ++i) {
        const RgSwTarget *dep = &g->sw_targets[t->all_sw_deps[i]];
        if (dep->rmi_path && (dep->rmi_ready || rg_file_nonempty(dep->rmi_path)))
            ok = rg_push_str(g, &args, "--module-image") && rg_push_str(g, &args, dep->rmi_path);
    }

    const char *out_log = rg_fmt(g, "%s/out", work);
    const char *err_log = rg_fmt(g, "%s/err", work);
    const char *cmd_log = rg_fmt(g, "%s/cmd.txt", work);
    if (!ok || !out_log || !err_log || !cmd_log) {
        rg_set_error(g, "out of memory building args for %s", t->name);
        return false;
    }
    size_t clen = 0;
    for (size_t i = 0; i < args.count; ++i) clen += strlen(args.items[i]) + 1;
    char *cmd_buf = rg_alloc(g, clen + 1);
    if (cmd_buf) {
        char *cp = cmd_buf;
        for (size_t i = 0; i < args.count; ++i) {
            size_t l = strlen(args.items[i]);
            memcpy(cp, args.items[i], l);
            cp += l;
            *cp++ = '\n';
        }
        rg_write_file(cmd_log, cmd_buf, (size_t)(cp - cmd_buf));
    }
    if (g->o.verbose) {
        pthread_mutex_lock(&g->io_mu);
        printf("  LAUNCH %-26s j=%2u files=%4zu lang=%s\n", t->name, j, t->src_count, t->lang);
        fflush(stdout);
        pthread_mutex_unlock(&g->io_mu);
    }
    pid_t pid = -1;
    if (!rg_spawn_bg(args.items, args.count, out_log, err_log, &pid)) {
        rg_set_error(g, "cannot spawn compiler %s for %s: %s", g->o.compiler, t->name, strerror(errno));
        return false;
    }
    double now = rb_now();
    *run_out = (RgSwRun){pid, idx, j, now, now + (double)g->o.timeout_sec * 1000.0};
    t->state = 1;
    return true;
}

static const RgGraph *rg_sort_ctx;
static int rg_ready_cmp(const void *a, const void *b) {
    size_t ia = *(const size_t *)a, ib = *(const size_t *)b;
    const RgSwTarget *ta = &rg_sort_ctx->sw_targets[ia];
    const RgSwTarget *tb = &rg_sort_ctx->sw_targets[ib];
    if (ta->critical_path_files != tb->critical_path_files)
        return ta->critical_path_files > tb->critical_path_files ? -1 : 1;
    if (ta->down_depth != tb->down_depth) return ta->down_depth > tb->down_depth ? -1 : 1;
    if (ta->src_count != tb->src_count) return ta->src_count > tb->src_count ? -1 : 1;
    return strcmp(ta->name, tb->name);
}

/* Hash a finished module interface (.rmi) once so downstream cache keys reuse it. */
static bool rg_cache_swift_rmi(RgSwTarget *target) {
    if (!target->rmi_path || !rg_file_nonempty(target->rmi_path)) {
        target->rmi_ready = false;
        target->has_rmi_digest = false;
        return false;
    }
    target->rmi_ready = true;
    BCDigest digest = {{0}};
    rb_hash_file_digest(target->rmi_path, &digest);
    memcpy(target->rmi_digest, digest.bytes, 32);
    target->has_rmi_digest = true;
    return true;
}

/* Decrement remaining_deps for every pending Swift target waiting directly on finished_idx. */
static void rg_unblock_swift_dependents(RgGraph *graph, size_t finished_idx) {
    RgSwTarget *finished = &graph->sw_targets[finished_idx];
    if (finished->dependents_unblocked) return;
    finished->dependents_unblocked = true;
    for (size_t i = 0; i < graph->sw_count; ++i) {
        RgSwTarget *dependent = &graph->sw_targets[i];
        if (dependent->state != 0) continue;
        for (size_t dep_idx = 0; dep_idx < dependent->direct_count; ++dep_idx) {
            if (dependent->direct_deps[dep_idx] == finished_idx && dependent->remaining_deps > 0) {
                dependent->remaining_deps--;
                break;
            }
        }
    }
}

static void rg_run_swift_dag(RgGraph *g) {
    double ts0 = rb_now();
    const char *rmi_dir = rg_fmt(g, "%s/rmi", g->o.output_dir);
    const char *swift_root = rg_fmt(g, "%s/swift", g->o.output_dir);
    if (!rmi_dir || !swift_root || !rg_mkdir_p(rmi_dir) || !rg_mkdir_p(swift_root)) {
        rg_set_error(g, "cannot create Swift output directories under %s", g->o.output_dir);
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        g->swift_ms = rb_now() - ts0;
        return;
    }

    size_t n = g->sw_count;
    size_t max_procs = g->o.max_procs ? g->o.max_procs : (rg_host_cpus() >= 4 ? rg_host_cpus() / 2 : 2);
    unsigned budget = g->o.budget ? g->o.budget : rg_host_cpus();
    RgSwRun *runs = calloc(max_procs, sizeof(*runs));
    size_t *ready = calloc(n, sizeof(*ready));
    if (!runs || !ready) {
        free(runs);
        free(ready);
        rg_set_error(g, "out of memory starting Swift DAG");
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        g->swift_ms = rb_now() - ts0;
        return;
    }

    for (size_t i = 0; i < n; ++i) g->sw_files_total += g->sw_targets[i].src_count;

    /* Hash shared Swift toolchain settings once instead of repeating per target. */
    BCDigest shared_swift_key = bc_sha256("rg-sw-v1", 8);
    {
        char tool_stamp[192];
        if (g->o.compiler && rb_stat_stamp(g->o.compiler, tool_stamp)) { rb_mix(&shared_swift_key, g->o.compiler); rb_mix(&shared_swift_key, tool_stamp); }
        if (g->o.sdk_image && rb_stat_stamp(g->o.sdk_image, tool_stamp)) { rb_mix(&shared_swift_key, g->o.sdk_image); rb_mix(&shared_swift_key, tool_stamp); }
        if (g->o.sdk_table && rb_stat_stamp(g->o.sdk_table, tool_stamp)) { rb_mix(&shared_swift_key, g->o.sdk_table); rb_mix(&shared_swift_key, tool_stamp); }
        rb_mix(&shared_swift_key, g->o.sdk ? g->o.sdk : "");
        rb_mix(&shared_swift_key, g->o.sdk_version ? g->o.sdk_version : "");
        rb_mix(&shared_swift_key, g->o.minimum_os ? g->o.minimum_os : "");
        rb_mix(&shared_swift_key, g->o.target_triple ? g->o.target_triple : "");
        rb_mix(&shared_swift_key, g->o.release ? "rel1" : "rel0");
        for (size_t k = 0; k < g->defines.count; ++k) rb_mix(&shared_swift_key, g->defines.items[k]);
        for (size_t k = 0; k < g->sw_flags.count; ++k) rb_mix(&shared_swift_key, g->sw_flags.items[k]);
    }

    size_t pending = n, nrun = 0;
    while ((pending > 0 || nrun > 0) && !(atomic_load(&g->stop) && !g->o.keep_going)) {
        /* Poll running processes. */
        double now = rb_now();
        for (size_t i = 0; i < nrun;) {
            int status = 0;
            pid_t r = waitpid(runs[i].pid, &status, WNOHANG);
            if (r == 0) {
                size_t running_idx = runs[i].target_idx;
                RgSwTarget *running_target = &g->sw_targets[running_idx];
                if (!running_target->dependents_unblocked && running_target->rmi_ready_marker &&
                    access(running_target->rmi_ready_marker, F_OK) == 0 &&
                    rg_cache_swift_rmi(running_target)) {
                    rg_unblock_swift_dependents(g, running_idx);
                    if (g->o.verbose) {
                        pthread_mutex_lock(&g->io_mu);
                        printf("  rmi %-26s READY @%5.2fs (pipelined)\n",
                               running_target->name, (rb_now() - ts0) / 1000.0);
                        fflush(stdout);
                        pthread_mutex_unlock(&g->io_mu);
                    }
                }
                if (now >= runs[i].deadline) {
                    kill(-runs[i].pid, SIGKILL);
                    while (waitpid(runs[i].pid, &status, 0) < 0 && errno == EINTR) {}
                    r = runs[i].pid;
                    status = -1;
                } else {
                    ++i;
                    continue;
                }
            }
            size_t ti = runs[i].target_idx;
            RgSwTarget *t = &g->sw_targets[ti];
            double t_end = rb_now();
            double dt_ms = t_end - runs[i].t_start;
            g->swift_sum_ms += dt_ms;
            size_t written = 0;
            char obj_path[PATH_MAX];
            for (size_t k = 0; k < t->src_count; ++k) {
                int obj_path_len = snprintf(obj_path, sizeof(obj_path), "%s/%zu.o", t->work_dir, k);
                if (obj_path_len > 0 && (size_t)obj_path_len < sizeof(obj_path) &&
                    rg_file_nonempty(obj_path))
                    written++;
            }
            bool has_rmi = t->rmi_ready ? true : rg_cache_swift_rmi(t);
            int rc = (r > 0 && status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
            bool ok = (rc == 0 && written == t->src_count && has_rmi);
            g->sw_files_ok += written;
            if (has_rmi) g->sw_rmis_ok++;
            if (ok) {
                if (t->cache_key && t->work_dir) {
                    const char *key_p = rg_fmt(g, "%s/.key", t->work_dir);
                    if (key_p) rb_write_atomic_text(key_p, t->cache_key);
                }
                pthread_mutex_lock(&g->state_mu);
                t->state = 2;
                pthread_cond_broadcast(&g->state_cv);
                pthread_mutex_unlock(&g->state_mu);
                g->sw_targets_ok++;
            } else {
                pthread_mutex_lock(&g->state_mu);
                t->state = 3;
                if (!g->o.keep_going) atomic_store(&g->stop, 1);
                pthread_cond_broadcast(&g->state_cv);
                pthread_mutex_unlock(&g->state_mu);
                char snip[384];
                rg_read_snippet(rg_fmt(g, "%s/err", t->work_dir), snip, sizeof(snip));
                rg_set_error(g, "swift target %s failed (rc=%d, %zu/%zu, rmi=%s): %s",
                             t->name, rc, written, t->src_count, has_rmi ? "yes" : "no", snip);
            }
            /* Release dependents (no-op if already released via .rmi.ready). Under --keep-going, transitively skip pending dependents if dep failed. */
            if (ok) {
                rg_unblock_swift_dependents(g, ti);
            } else if (g->o.keep_going) {
                size_t *skipq = ready; /* reuse scratch buffer; rebuilt below */
                size_t sq_h = 0, sq_t = 0;
                skipq[sq_t++] = ti;
                pthread_mutex_lock(&g->state_mu);
                while (sq_h < sq_t) {
                    size_t failed_id = skipq[sq_h++];
                    for (size_t k = 0; k < n; ++k) {
                        RgSwTarget *other = &g->sw_targets[k];
                        if (other->state != 0) continue;
                        for (size_t d = 0; d < other->direct_count; ++d) {
                            if (other->direct_deps[d] == failed_id) {
                                other->state = 3;
                                pending--;
                                skipq[sq_t++] = k;
                                pthread_mutex_lock(&g->io_mu);
                                printf("  %-3s %-26s SKIP (dep %s failed)\n",
                                       other->role, other->name, g->sw_targets[failed_id].name);
                                fflush(stdout);
                                pthread_mutex_unlock(&g->io_mu);
                                break;
                            }
                        }
                    }
                }
                pthread_cond_broadcast(&g->state_cv);
                pthread_mutex_unlock(&g->state_mu);
            }
            pthread_mutex_lock(&g->io_mu);
            printf("  %-3s %-26s j=%2u %4zu/%4zu  rc=%3d  rmi=%-3s  %6.2fs  [@%5.2f->%5.2fs]\n",
                   t->role, t->name, runs[i].j, written, t->src_count, rc,
                   has_rmi ? "yes" : "no", dt_ms / 1000.0,
                   (runs[i].t_start - ts0) / 1000.0, (t_end - ts0) / 1000.0);
            fflush(stdout);
            pthread_mutex_unlock(&g->io_mu);
            runs[i] = runs[--nrun];
        }

        if (atomic_load(&g->stop) && !g->o.keep_going) break;

        /* Collect ready targets and dispatch in critical-path priority order. */
        size_t nready = 0;
        for (size_t i = 0; i < n; ++i)
            if (g->sw_targets[i].state == 0 && g->sw_targets[i].remaining_deps == 0)
                ready[nready++] = i;
        if (nready > 1) {
            rg_sort_ctx = g;
            qsort(ready, nready, sizeof(*ready), rg_ready_cmp);
        }
        size_t rpos = 0;
        while (rpos < nready && nrun < max_procs && !atomic_load(&g->stop)) {
            unsigned active_j = 0;
            size_t pipelined_running = 0;
            for (size_t i = 0; i < nrun; ++i) {
                active_j += runs[i].j;
                if (g->sw_targets[runs[i].target_idx].dependents_unblocked) pipelined_running++;
            }
            int avail = (int)budget - (int)active_j;
            /* Let newly unblocked downstream targets start with 1 worker while upstream finishes .o codegen. */
            bool allow_pipeline_overlap = (avail < 1 && pipelined_running > 0);
            if (nrun > 0 && avail < 1 && !allow_pipeline_overlap) break;
            size_t slots = max_procs - nrun;
            size_t left = nready - rpos;
            size_t window = left < slots ? left : slots;
            size_t ti = ready[rpos++];
            const RgSwTarget *target = &g->sw_targets[ti];

            unsigned heavy_worker_floor = 1;
            if (budget >= 8 && target->src_count >= 32)
                heavy_worker_floor = (target->src_count >= 96 && budget >= 12) ? 4u : 2u;
            unsigned j = 1;
            if (allow_pipeline_overlap) {
                /* Keep parallel workers on heavy targets even when launched via .rmi.ready overlap,
                 * so they are not locked to j=1 for their entire lifetime (bound transient overshoot). */
                if (heavy_worker_floor > 1 && active_j + heavy_worker_floor <= budget + budget / 2)
                    j = heavy_worker_floor;
            } else {
                j = budget;
                if (window > 1 || nrun > 0) {
                    size_t my_weight = rg_target_weight(target);
                    size_t total_weight = 0;
                    for (size_t k = 0; k < window; ++k)
                        total_weight += rg_target_weight(&g->sw_targets[ready[rpos - 1 + k]]);

                    size_t available_workers = (size_t)avail;
                    unsigned share = (unsigned)((available_workers * my_weight + total_weight / 2) / total_weight);
                    if (heavy_worker_floor > 1) {
                        /* Keep enough workers on heavy targets to use parallel decls and codegen,
                         * instead of crushing them to j=1 when many small leaves become ready together. */
                        j = share > heavy_worker_floor ? share : heavy_worker_floor;
                        unsigned max_workers = (unsigned)available_workers;
                        if (pipelined_running > 0 && max_workers < heavy_worker_floor &&
                            active_j + heavy_worker_floor <= budget + budget / 2)
                            max_workers = heavy_worker_floor;
                        if (j > max_workers) j = max_workers;
                    } else {
                        unsigned max_for_target = available_workers > window ? (unsigned)(available_workers - window + 1) : 1;
                        j = share < max_for_target ? share : max_for_target;
                    }
                }
                /* Cap non-critical targets when a longer critical-path target is still waiting on deps,
                 * without dropping heavy targets below their parallel-worker floor when budget allows. */
                size_t longest_blocked_path = 0;
                for (size_t k = 0; k < n; ++k) {
                    const RgSwTarget *blocked_target = &g->sw_targets[k];
                    if (blocked_target->state == 0 && blocked_target->remaining_deps > 0 &&
                        blocked_target->critical_path_files > longest_blocked_path)
                        longest_blocked_path = blocked_target->critical_path_files;
                }
                if (longest_blocked_path > target->critical_path_files && max_procs > 1) {
                    unsigned worker_cap = (nrun + window < max_procs)
                        ? (budget + (unsigned)max_procs - 1) / (unsigned)max_procs
                        : budget / 2;
                    if (worker_cap < heavy_worker_floor) worker_cap = heavy_worker_floor;
                    if (worker_cap < 1) worker_cap = 1;
                    if (j > worker_cap) j = worker_cap;
                }
            }
            unsigned file_cap = target->src_count ? (unsigned)target->src_count : 1;
            if (j > file_cap) j = file_cap;
            if (j < 1) j = 1;
            /* Compute per-target Swift cache key using source stamps + transitive dep .rmi digests. */
            {
                RgSwTarget *st = &g->sw_targets[ti];
                const char *work = rg_fmt(g, "%s/%s/%s", swift_root, st->role, st->name);
                const char *rmi = rg_fmt(g, "%s/%s.rmi", rmi_dir, st->name);
                bool skey_ok = (work && rmi);
                BCDigest sk = shared_swift_key;
                rb_mix(&sk, st->name);
                rb_mix(&sk, st->lang ? st->lang : "");
                rb_mix(&sk, st->has_resources ? "res1" : "res0");
                rb_mix(&sk, st->bundle_name ? st->bundle_name : "");
                for (size_t k = 0; k < st->flags.count; ++k) rb_mix(&sk, st->flags.items[k]);
                for (size_t k = 0; k < st->plugin_execs.count; ++k) rb_mix(&sk, st->plugin_execs.items[k]);
                for (size_t k = 0; k < st->plugin_libs.count; ++k) rb_mix(&sk, st->plugin_libs.items[k]);
                for (size_t k = 0; k < st->plugin_paths.count; ++k) rb_mix(&sk, st->plugin_paths.items[k]);
                for (size_t k = 0; k < g->o.plugin_paths.count; ++k) rb_mix(&sk, g->o.plugin_paths.items[k]);
                uint8_t gd[32];
                for (size_t k = 0; skey_ok && k < st->files.count; ++k) {
                    if (fs_gen_path(st->files.items[k], gd)) {
                        BCDigest p[2] = {sk, {0}}; memcpy(p[1].bytes, gd, 32); sk = bc_sha256(p, sizeof(p));
                    } else skey_ok = false;
                }
                for (size_t k = 0; skey_ok && k < st->all_sw_count; ++k) {
                    RgSwTarget *dep = &g->sw_targets[st->all_sw_deps[k]];
                    if (!dep->has_rmi_digest && !rg_cache_swift_rmi(dep)) { skey_ok = false; break; }
                    rb_mix(&sk, dep->name);
                    BCDigest hash_pair[2] = {sk, {0}};
                    memcpy(hash_pair[1].bytes, dep->rmi_digest, 32);
                    sk = bc_sha256(hash_pair, sizeof(hash_pair));
                }
                for (size_t k = 0; skey_ok && k < st->all_c_count; ++k) {
                    RgCTarget *c_dep = &g->c_targets[st->all_c_deps[k]];
                    if (!c_dep->has_header_digest) {
                        BCDigest c_dep_digest = bc_sha256("rg-cdep-v1", 10);
                        rb_mix(&c_dep_digest, c_dep->name);
                        bool c_dep_valid = true;
                        uint8_t dir_digest[32];
                        if (c_dep->modulemap) {
                            if (fs_gen_path(c_dep->modulemap, dir_digest)) {
                                BCDigest hash_pair[2] = {c_dep_digest, {0}};
                                memcpy(hash_pair[1].bytes, dir_digest, 32);
                                c_dep_digest = bc_sha256(hash_pair, sizeof(hash_pair));
                            } else c_dep_valid = false;
                        }
                        for (size_t inc = 0; c_dep_valid && inc < c_dep->incs.count; ++inc) {
                            if (fs_gen_source(c_dep->incs.items[inc], dir_digest)) {
                                BCDigest hash_pair[2] = {c_dep_digest, {0}};
                                memcpy(hash_pair[1].bytes, dir_digest, 32);
                                c_dep_digest = bc_sha256(hash_pair, sizeof(hash_pair));
                            } else c_dep_valid = false;
                        }
                        memcpy(c_dep->header_digest, c_dep_digest.bytes, 32);
                        c_dep->header_digest_valid = c_dep_valid;
                        c_dep->has_header_digest = true;
                    }
                    if (!c_dep->header_digest_valid) { skey_ok = false; break; }
                    BCDigest hash_pair[2] = {sk, {0}};
                    memcpy(hash_pair[1].bytes, c_dep->header_digest, 32);
                    sk = bc_sha256(hash_pair, sizeof(hash_pair));
                }
                for (size_t k = 0; skey_ok && k < st->modmaps.count; ++k) {
                    rb_mix(&sk, st->modmaps.items[k].map_path);
                    rb_mix(&sk, st->modmaps.items[k].inc_dir);
                    if (fs_gen_path(st->modmaps.items[k].map_path, gd)) {
                        BCDigest p[2] = {sk, {0}}; memcpy(p[1].bytes, gd, 32); sk = bc_sha256(p, sizeof(p));
                    } else skey_ok = false;
                }
                if (skey_ok) {
                    char hex[65], have[128];
                    rb_digest_hex(sk.bytes, 32, hex);
                    st->cache_key = rg_strdup(g, hex);
                    char key_path[PATH_MAX], obj_path[PATH_MAX];
                    int key_path_len = snprintf(key_path, sizeof(key_path), "%s/.key", work);
                    size_t expect_objs = st->files.count + (st->has_resources ? 1 : 0);
                    bool objs_ok = !g->o.cold && key_path_len > 0 &&
                                   (size_t)key_path_len < sizeof(key_path) &&
                                   rg_file_nonempty(rmi) &&
                                   rb_read_small(key_path, have, sizeof(have)) && !strcmp(have, hex);
                    for (size_t k = 0; objs_ok && k < expect_objs; ++k) {
                        int obj_path_len = snprintf(obj_path, sizeof(obj_path), "%s/%zu.o", work, k);
                        if (obj_path_len <= 0 || (size_t)obj_path_len >= sizeof(obj_path) ||
                            !rg_file_nonempty(obj_path))
                            objs_ok = false;
                    }
                    if (objs_ok) {
                        st->work_dir = work;
                        st->rmi_path = rmi;
                        st->all_count = expect_objs;
                        rg_cache_swift_rmi(st);
                        pthread_mutex_lock(&g->state_mu);
                        st->state = 2;
                        pthread_cond_broadcast(&g->state_cv);
                        pthread_mutex_unlock(&g->state_mu);
                        g->sw_targets_ok++;
                        g->sw_rmis_ok++;
                        g->sw_files_ok += st->src_count;
                        g->sw_targets_cached++;
                        rg_unblock_swift_dependents(g, ti);
                        pending--;
                        /* Newly unlocked zero-dep targets will be picked up next iteration. */
                        pthread_mutex_lock(&g->io_mu);
                        printf("  %-3s %-26s CACHE HIT (%zu files)\n", st->role, st->name, st->src_count);
                        fflush(stdout);
                        pthread_mutex_unlock(&g->io_mu);
                        continue;
                    }
                }
            }
            pthread_mutex_lock(&g->state_mu);
            if (!rg_launch_swift(g, ti, j, rmi_dir, swift_root, &runs[nrun])) {
                g->sw_targets[ti].state = 3;
                if (!g->o.keep_going) atomic_store(&g->stop, 1);
                pthread_cond_broadcast(&g->state_cv);
                pthread_mutex_unlock(&g->state_mu);
                pending--;
                if (!g->o.keep_going) break;
                continue;
            }
            pthread_mutex_unlock(&g->state_mu);
            pending--;
            nrun++;
        }

        if (nrun > 0) {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, NULL);
        } else if (pending > 0) {
            /* Re-check if cache hits unlocked newly ready targets. */
            bool any_ready = false;
            for (size_t i = 0; i < n; ++i)
                if (g->sw_targets[i].state == 0 && g->sw_targets[i].remaining_deps == 0)
                    { any_ready = true; break; }
            if (!any_ready) break;
        }
    }

    if (atomic_load(&g->stop) && !g->o.keep_going) {
        for (size_t i = 0; i < nrun; ++i) {
            kill(-runs[i].pid, SIGKILL);
            int st = 0;
            while (waitpid(runs[i].pid, &st, 0) < 0 && errno == EINTR) {}
        }
    }
    free(runs);
    free(ready);
    pthread_mutex_lock(&g->state_mu);
    g->swift_track_done = true;
    pthread_cond_broadcast(&g->state_cv);
    pthread_mutex_unlock(&g->state_mu);
    g->swift_ms = rb_now() - ts0;
    pthread_mutex_lock(&g->io_mu);
    printf("TRACK2_SWIFT_DONE %zu/%zu targets, wall=%.2fs\n",
           g->sw_targets_ok, n, g->swift_ms / 1000.0);
    fflush(stdout);
    pthread_mutex_unlock(&g->io_mu);
}

/* TRACK 3: Parallel rapid-ld linker invocation as each link target's deps finish */

static bool rg_parent_dir_mkdir(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) return true;
    size_t len = (size_t)(slash - path);
    char *dir = malloc(len + 1);
    if (!dir) return false;
    memcpy(dir, path, len);
    dir[len] = 0;
    bool ok = rg_mkdir_p(dir);
    free(dir);
    return ok;
}

static bool rg_dirname_copy(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    if (!slash) return false;
    size_t len = (size_t)(slash - path);
    if (!len) len = 1;
    if (len >= cap) return false;
    memcpy(out, path, len);
    out[len] = 0;
    return true;
}

static const char *rg_resolve_linker(RgGraph *g) {
    if (g->o.linker && *g->o.linker) return g->o.linker;
    char self_buf[PATH_MAX];
    if (rapid_self_path(self_buf, sizeof(self_buf)))
        return rg_fmt(g, "%s", self_buf);
    char exe[PATH_MAX], real[PATH_MAX], dir[PATH_MAX];
    uint32_t sz = (uint32_t)sizeof(exe);
    const char *self = NULL;
    if (_NSGetExecutablePath(exe, &sz) == 0) {
        self = realpath(exe, real) ? real : exe;
    } else if (g->o.self_path && *g->o.self_path) {
        self = realpath(g->o.self_path, real) ? real : g->o.self_path;
    }
    if (self && rg_dirname_copy(self, dir, sizeof(dir))) {
        const char *c1 = rg_fmt(g, "%s/rapid-ld", dir);
        if (c1 && access(c1, X_OK) == 0) return c1;
        const char *c2 = rg_fmt(g, "%s/../linker/rapid-ld", dir);
        if (c2 && access(c2, X_OK) == 0) return c2;
    }
    if (access("linker/rapid-ld", X_OK) == 0) return "linker/rapid-ld";
    rg_set_error(g, "cannot find rapid-ld (pass --linker PATH; checked sibling rapid-ld, ../linker/rapid-ld, linker/rapid-ld)");
    return NULL;
}

static bool rg_verify_macho_file(const char *path, CsStatus *status_out, size_t *size_out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (status_out) *status_out = CS_BAD_MACHO;
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        close(fd);
        if (status_out) *status_out = CS_BAD_MACHO;
        return false;
    }
    size_t size = (size_t)st.st_size;
    if (size_out) *size_out = size;
    void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        if (status_out) *status_out = CS_NO_MEMORY;
        return false;
    }
    CsStatus cs = cs_verify_macho((CsBytes){(const uint8_t *)map, size}, (CsBytes){0}, NULL);
    munmap(map, size);
    if (status_out) *status_out = cs;
    return cs == CS_OK;
}

static const char *rg_link_platform(const RgGraph *g, const RgLinkTarget *lt) {
    if (lt->platform && *lt->platform) return lt->platform;
    if (g->o.target_triple && strstr(g->o.target_triple, "macos")) return "macos";
    if (g->o.target_triple && strstr(g->o.target_triple, "ios") &&
        !strstr(g->o.target_triple, "simulator")) return "ios";
    return "ios-simulator";
}

typedef struct RgLinkRun {
    pid_t pid;
    size_t link_idx;
    size_t objs;
    size_t libs;
    const char *err_log;
    double t_start;
    double deadline;
} RgLinkRun;

static bool rg_wait_tool(const char *const *argv, size_t argc, const char *err_log,
                         unsigned timeout_sec, int *rc_out);

static bool rg_build_rapid_deps(RgGraph *g, RgLinkTarget *lt, const char *platform,
                                const char *minos, const char *sdk_ver,
                                const char *syslibroot, unsigned threads,
                                const char *work) {
    lt->rapid_deps_dylib = NULL;
    lt->rapid_deps_hit = false;
    if (!g->o.dynamic_deps || g->o.release || lt->dylib ||
        !platform || !strstr(platform, "simulator") || !g->cache_dir)
        return true;

    RgStrs dep_inputs = {0};
    BCDigest key = bc_sha256("rapid-deps-v1", 13);
    char lstamp[192] = "";
    rb_stat_stamp(g->resolved_linker, lstamp);
    rb_mix(&key, g->resolved_linker);
    rb_mix(&key, lstamp);
    rb_mix(&key, platform);
    rb_mix(&key, minos);
    rb_mix(&key, sdk_ver);
    rb_mix(&key, syslibroot);
    for (size_t i = 0; i < lt->all_sw_count; ++i) {
        const RgSwTarget *st = &g->sw_targets[lt->all_sw_deps[i]];
        if (strcmp(st->role, "dep") != 0) continue;
        rb_mix(&key, st->name);
        char obj_path[PATH_MAX];
        for (size_t k = 0; k < st->all_count; ++k) {
            int obj_path_len = snprintf(obj_path, sizeof(obj_path), "%s/%zu.o", st->work_dir, k);
            if (obj_path_len <= 0 || (size_t)obj_path_len >= sizeof(obj_path) ||
                !rg_file_nonempty(obj_path))
                continue;
            const char *obj = rg_strdup(g, obj_path);
            if (!obj || !rg_push_str(g, &dep_inputs, obj)) return false;
            rb_hash_file_digest(obj_path, &key);
        }
    }
    for (size_t i = 0; i < lt->all_c_count; ++i) {
        const RgCTarget *ct = &g->c_targets[lt->all_c_deps[i]];
        if (ct->skip_compile || !ct->lib_path || !rg_file_nonempty(ct->lib_path)) continue;
        if (!rg_push_str(g, &dep_inputs, ct->lib_path)) return false;
        rb_hash_file_digest(ct->lib_path, &key);
    }
    for (size_t i = 0; i < lt->inputs.count; ++i) {
        const char *inp = lt->inputs.items[i];
        if (!inp || !rg_file_nonempty(inp)) continue;
        rb_mix(&key, inp);
        rb_hash_file_digest(inp, &key);
    }
    if (dep_inputs.count == 0) return true;

    char h16[17];
    rb_digest_hex(key.bytes, 8, h16);
    const char *dylib_dir = rg_fmt(g, "%s/dylibs", g->cache_dir);
    const char *cached = rg_fmt(g, "%s/RapidDeps.%s.dylib", dylib_dir, h16);
    if (!dylib_dir || !cached || !rb_mkdir_tree(dylib_dir)) {
        rg_set_error(g, "cannot create dylib cache dir for %s", lt->name);
        return false;
    }
    if (rg_file_nonempty(cached)) {
        lt->rapid_deps_dylib = cached;
        lt->rapid_deps_hit = true;
        return true;
    }

    size_t flen = 0;
    for (size_t i = 0; i < dep_inputs.count; ++i) flen += strlen(dep_inputs.items[i]) + 1;
    char *fbuf = rg_alloc(g, flen + 1);
    if (!fbuf) return false;
    char *fp = fbuf;
    for (size_t i = 0; i < dep_inputs.count; ++i) {
        size_t l = strlen(dep_inputs.items[i]);
        memcpy(fp, dep_inputs.items[i], l);
        fp += l;
        *fp++ = '\n';
    }
    const char *dep_list = rg_fmt(g, "%s/deps.filelist", work);
    const char *tmp = rg_fmt(g, "%s/RapidDeps.%s.tmp.%ld.dylib", dylib_dir, h16, (long)getpid());
    const char *err_log = rg_fmt(g, "%s/deps.err", work);
    if (!dep_list || !tmp || !err_log || !rg_write_file(dep_list, fbuf, (size_t)(fp - fbuf))) {
        rg_set_error(g, "cannot write deps filelist for %s", lt->name);
        return false;
    }

    RgStrs args = {0};
    bool ok = rg_push_str(g, &args, g->resolved_linker) &&
              (!is_rapid_bin(g->resolved_linker) || rg_push_str(g, &args, "link")) &&
              rg_push_str(g, &args, "--platform") && rg_push_str(g, &args, platform) &&
              rg_push_str(g, &args, "--minos") && rg_push_str(g, &args, minos) &&
              rg_push_str(g, &args, "--sdk") && rg_push_str(g, &args, sdk_ver) &&
              rg_push_str(g, &args, "-syslibroot") && rg_push_str(g, &args, syslibroot) &&
              rg_push_str(g, &args, "--identifier") && rg_push_str(g, &args, "RapidDeps") &&
              rg_push_str(g, &args, "-j") && rg_push_str(g, &args, rg_fmt(g, "%u", threads)) &&
              rg_push_str(g, &args, "-uuid") && rg_push_str(g, &args, "-dylib") &&
              rg_push_str(g, &args, "-install_name") && rg_push_str(g, &args, "@rpath/RapidDeps.dylib") &&
              rg_push_str(g, &args, "-all_load") &&
              rg_push_str(g, &args, "-filelist") && rg_push_str(g, &args, dep_list) &&
              rg_push_str(g, &args, "-L/usr/lib/swift") && rg_push_str(g, &args, "-lSystem") &&
              rg_push_str(g, &args, "-lswiftCore") &&
              rg_push_str(g, &args, "-rpath") && rg_push_str(g, &args, "/usr/lib/swift") &&
              rg_push_str(g, &args, "-rpath") && rg_push_str(g, &args, "@loader_path");
    for (size_t i = 0; ok && i < lt->all_fw_count; ++i)
        ok = rg_push_str(g, &args, "-F") && rg_push_str(g, &args, g->fws[lt->all_fw_deps[i]].dir);
    for (size_t i = 0; ok && i < lt->fw_dirs.count; ++i)
        ok = rg_push_str(g, &args, "-F") && rg_push_str(g, &args, lt->fw_dirs.items[i]);
    for (size_t i = 0; ok && i < lt->lib_dirs.count; ++i)
        ok = rg_push_str(g, &args, "-L") && rg_push_str(g, &args, lt->lib_dirs.items[i]);
    for (size_t i = 0; ok && i < lt->libs.count; ++i) {
        const char *lib = lt->libs.items[i];
        ok = rg_push_str(g, &args, (lib[0] == '-' && lib[1] == 'l') ? lib : rg_fmt(g, "-l%s", lib));
    }
    for (size_t i = 0; ok && i < lt->inputs.count; ++i)
        ok = rg_push_str(g, &args, lt->inputs.items[i]);
    for (size_t i = 0; ok && i < lt->fw_deps.count; ++i)
        ok = rg_push_str(g, &args, "-framework") && rg_push_str(g, &args, lt->fw_deps.items[i]);
    for (size_t i = 0; ok && i < lt->frameworks.count; ++i)
        ok = rg_push_str(g, &args, "-framework") && rg_push_str(g, &args, lt->frameworks.items[i]);
    for (size_t i = 0; ok && i < lt->weak_frameworks.count; ++i)
        ok = rg_push_str(g, &args, "-weak_framework") && rg_push_str(g, &args, lt->weak_frameworks.items[i]);
    ok = ok && rg_push_str(g, &args, "-o") && rg_push_str(g, &args, tmp);

    int rc = 0;
    if (!ok || !rg_wait_tool(args.items, args.count, err_log, g->o.timeout_sec, &rc) ||
        !rg_file_nonempty(tmp)) {
        char snip[384] = "";
        rg_read_snippet(err_log, snip, sizeof(snip));
        unlink(tmp);
        rg_set_error(g, "RapidDeps.dylib link failed for %s (rc=%d): %s", lt->name, rc, snip);
        return false;
    }
    if (rename(tmp, cached) != 0) {
        unlink(tmp);
        rg_set_error(g, "cannot cache RapidDeps.dylib: %s", strerror(errno));
        return false;
    }
    lt->rapid_deps_dylib = cached;
    return true;
}

static bool rg_append_line(char **buf, size_t *len, size_t *cap,
                           const char *line, size_t line_len) {
    if (*len + line_len + 2 > *cap) {
        size_t new_cap = *cap ? *cap * 2 : 16384;
        while (new_cap < *len + line_len + 2) new_cap *= 2;
        char *grown = realloc(*buf, new_cap);
        if (!grown) return false;
        *buf = grown;
        *cap = new_cap;
    }
    memcpy(*buf + *len, line, line_len);
    *len += line_len;
    (*buf)[(*len)++] = '\n';
    return true;
}

static bool rg_launch_link(RgGraph *g, size_t idx, const char *link_root, RgLinkRun *run_out) {
    RgLinkTarget *lt = &g->links[idx];
    const char *work = rg_fmt(g, "%s/%s", link_root, lt->name);
    if (!work || !rg_mkdir_p(work) || !rg_parent_dir_mkdir(lt->resolved_output)) {
        rg_set_error(g, "cannot create output directory for link %s", lt->name);
        return false;
    }

    const char *platform = rg_link_platform(g, lt);
    const char *minos = (lt->minos && *lt->minos) ? lt->minos : g->o.minimum_os;
    const char *sdk_ver = (lt->sdk_version && *lt->sdk_version) ? lt->sdk_version : g->o.sdk_version;
    const char *syslibroot = (lt->syslibroot && *lt->syslibroot) ? lt->syslibroot : g->o.sdk;
    if (!minos || !sdk_ver || !syslibroot) {
        rg_set_error(g, "link %s missing minos, sdk_version, or syslibroot", lt->name);
        return false;
    }

    unsigned threads = lt->threads ? lt->threads : (g->o.budget ? g->o.budget : rg_host_cpus());
    if (!rg_build_rapid_deps(g, lt, platform, minos, sdk_ver, syslibroot, threads, work))
        return false;

    /* Collect all object files from Swift deps and archive paths from C deps directly into filelist buffer. */
    size_t obj_count = 0, lib_count = 0;
    size_t filelist_len = 0, filelist_cap = 0;
    char *filelist_buf = NULL;
    char obj_path[PATH_MAX];
    for (size_t i = 0; i < lt->all_sw_count; ++i) {
        const RgSwTarget *st = &g->sw_targets[lt->all_sw_deps[i]];
        if (lt->rapid_deps_dylib && strcmp(st->role, "dep") == 0) continue;
        for (size_t k = 0; k < st->all_count; ++k) {
            int obj_path_len = snprintf(obj_path, sizeof(obj_path), "%s/%zu.o", st->work_dir, k);
            if (obj_path_len <= 0 || (size_t)obj_path_len >= sizeof(obj_path) ||
                !rg_file_nonempty(obj_path)) {
                if (k < st->src_count) {
                    free(filelist_buf);
                    rg_set_error(g, "link %s missing object %s for %s", lt->name,
                                 (obj_path_len > 0 && (size_t)obj_path_len < sizeof(obj_path)) ? obj_path : "?",
                                 st->name);
                    return false;
                }
                continue;
            }
            if (!rg_append_line(&filelist_buf, &filelist_len, &filelist_cap,
                                obj_path, (size_t)obj_path_len)) {
                free(filelist_buf);
                return false;
            }
            obj_count++;
        }
    }
    if (!lt->rapid_deps_dylib) {
        for (size_t i = 0; i < lt->all_c_count; ++i) {
            const RgCTarget *ct = &g->c_targets[lt->all_c_deps[i]];
            if (ct->skip_compile) continue;
            if (!ct->lib_path || !rg_file_nonempty(ct->lib_path)) {
                free(filelist_buf);
                rg_set_error(g, "link %s missing archive for c_target %s", lt->name, ct->name);
                return false;
            }
            if (!rg_append_line(&filelist_buf, &filelist_len, &filelist_cap,
                                ct->lib_path, strlen(ct->lib_path))) {
                free(filelist_buf);
                return false;
            }
            lib_count++;
        }
    }

    const char *filelist_path = NULL;
    if (filelist_len > 0) {
        filelist_buf[filelist_len] = '\0';
        filelist_path = rg_fmt(g, "%s/inputs.filelist", work);
        bool wrote = filelist_path && rg_write_file(filelist_path, filelist_buf, filelist_len);
        free(filelist_buf);
        if (!wrote) {
            rg_set_error(g, "cannot write filelist for link %s", lt->name);
            return false;
        }
    } else {
        free(filelist_buf);
    }

    RgStrs args = {0};
    bool ok = rg_push_str(g, &args, g->resolved_linker) &&
              (!is_rapid_bin(g->resolved_linker) || rg_push_str(g, &args, "link")) &&
              rg_push_str(g, &args, "--platform") && rg_push_str(g, &args, platform) &&
              rg_push_str(g, &args, "--minos") && rg_push_str(g, &args, minos) &&
              rg_push_str(g, &args, "--sdk") && rg_push_str(g, &args, sdk_ver) &&
              rg_push_str(g, &args, "-syslibroot") && rg_push_str(g, &args, syslibroot) &&
              rg_push_str(g, &args, "--identifier") && rg_push_str(g, &args, lt->identifier ? lt->identifier : lt->name) &&
              rg_push_str(g, &args, "-j") && rg_push_str(g, &args, rg_fmt(g, "%u", threads));
    const char *ent = lt->entitlements ? lt->entitlements : g->o.entitlements;
    if (ok && ent)
        ok = rg_push_str(g, &args, "--entitlements") && rg_push_str(g, &args, ent);
    if (ok && g->o.release) {
        bool has_ds = false;
        for (size_t i = 0; i < lt->flags.count; ++i)
            if (!strcmp(lt->flags.items[i], "-dead_strip")) { has_ds = true; break; }
        if (!has_ds) ok = rg_push_str(g, &args, "-dead_strip");
    }
    if (ok && lt->sign_page)
        ok = rg_push_str(g, &args, "--codesign-page-size") && rg_push_str(g, &args, rg_fmt(g, "%u", lt->sign_page));
    if (ok && lt->symmap)
        ok = rg_push_str(g, &args, "--symmap") && rg_push_str(g, &args, lt->symmap);
    if (ok && lt->dylib)
        ok = rg_push_str(g, &args, "-dylib");
    if (ok && lt->install_name)
        ok = rg_push_str(g, &args, "-install_name") && rg_push_str(g, &args, lt->install_name);
    if (ok && lt->entry)
        ok = rg_push_str(g, &args, "-e") && rg_push_str(g, &args, lt->entry);
    if (ok && lt->map_path) {
        const char *mpath = lt->map_path[0] == '/' ? lt->map_path
                            : rg_fmt(g, "%s%s%s", g->o.output_dir,
                                     g->o.output_dir[strlen(g->o.output_dir) - 1] == '/' ? "" : "/",
                                     lt->map_path);
        ok = mpath && rg_parent_dir_mkdir(mpath) &&
             rg_push_str(g, &args, "-map") && rg_push_str(g, &args, mpath);
    }
    if (ok && filelist_path)
        ok = rg_push_str(g, &args, "-filelist") && rg_push_str(g, &args, filelist_path);
    if (ok && lt->rapid_deps_dylib)
        ok = rg_push_str(g, &args, lt->rapid_deps_dylib) &&
             rg_push_str(g, &args, "-rpath") &&
             rg_push_str(g, &args, "@executable_path/Frameworks");
    for (size_t i = 0; ok && i < lt->inputs.count; ++i)
        ok = rg_push_str(g, &args, lt->inputs.items[i]);
    for (size_t i = 0; ok && i < lt->filelists.count; ++i)
        ok = rg_push_str(g, &args, "-filelist") && rg_push_str(g, &args, lt->filelists.items[i]);

    RgStrs seen_fw_dir = {0}, seen_fw = {0}, seen_weak_fw = {0}, seen_lib_dir = {0}, seen_rpath = {0};
    for (size_t i = 0; ok && i < lt->all_fw_count; ++i) {
        const char *dir = g->fws[lt->all_fw_deps[i]].dir;
        size_t before = seen_fw_dir.count;
        ok = rg_push_str_uniq(g, &seen_fw_dir, dir);
        if (ok && seen_fw_dir.count > before)
            ok = rg_push_str(g, &args, "-F") && rg_push_str(g, &args, dir);
    }
    for (size_t i = 0; ok && i < lt->fw_dirs.count; ++i) {
        const char *dir = lt->fw_dirs.items[i];
        size_t before = seen_fw_dir.count;
        ok = rg_push_str_uniq(g, &seen_fw_dir, dir);
        if (ok && seen_fw_dir.count > before)
            ok = rg_push_str(g, &args, "-F") && rg_push_str(g, &args, dir);
    }
    for (size_t i = 0; ok && i < lt->lib_dirs.count; ++i) {
        const char *dir = lt->lib_dirs.items[i];
        size_t before = seen_lib_dir.count;
        ok = rg_push_str_uniq(g, &seen_lib_dir, dir);
        if (ok && seen_lib_dir.count > before)
            ok = rg_push_str(g, &args, "-L") && rg_push_str(g, &args, dir);
    }
    for (size_t i = 0; ok && i < lt->libs.count; ++i) {
        const char *lib = lt->libs.items[i];
        const char *flag = (lib[0] == '-' && lib[1] == 'l') ? lib : rg_fmt(g, "-l%s", lib);
        ok = flag && rg_push_str(g, &args, flag);
    }
    for (size_t i = 0; ok && i < lt->inputs.count; ++i)
        ok = rg_push_str(g, &args, lt->inputs.items[i]);
    for (size_t i = 0; ok && i < lt->fw_deps.count; ++i) {
        const char *fw = lt->fw_deps.items[i];
        size_t before = seen_fw.count;
        ok = rg_push_str_uniq(g, &seen_fw, fw);
        if (ok && seen_fw.count > before)
            ok = rg_push_str(g, &args, "-framework") && rg_push_str(g, &args, fw);
    }
    for (size_t i = 0; ok && i < lt->frameworks.count; ++i) {
        const char *fw = lt->frameworks.items[i];
        size_t before = seen_fw.count;
        ok = rg_push_str_uniq(g, &seen_fw, fw);
        if (ok && seen_fw.count > before)
            ok = rg_push_str(g, &args, "-framework") && rg_push_str(g, &args, fw);
    }
    for (size_t i = 0; ok && i < lt->weak_frameworks.count; ++i) {
        const char *fw = lt->weak_frameworks.items[i];
        size_t before = seen_weak_fw.count;
        ok = rg_push_str_uniq(g, &seen_weak_fw, fw);
        if (ok && seen_weak_fw.count > before)
            ok = rg_push_str(g, &args, "-weak_framework") && rg_push_str(g, &args, fw);
    }
    for (size_t i = 0; ok && i < lt->rpaths.count; ++i) {
        const char *rp = lt->rpaths.items[i];
        size_t before = seen_rpath.count;
        ok = rg_push_str_uniq(g, &seen_rpath, rp);
        if (ok && seen_rpath.count > before)
            ok = rg_push_str(g, &args, "-rpath") && rg_push_str(g, &args, rp);
    }
    for (size_t i = 0; ok && i < lt->flags.count; ++i)
        ok = rg_push_str(g, &args, lt->flags.items[i]);
    if (ok)
        ok = rg_push_str(g, &args, "-o") && rg_push_str(g, &args, lt->resolved_output);

    const char *out_log = rg_fmt(g, "%s/out", work);
    const char *err_log = rg_fmt(g, "%s/err", work);
    const char *cmd_log = rg_fmt(g, "%s/cmd.txt", work);
    if (!ok || !out_log || !err_log || !cmd_log) {
        rg_set_error(g, "out of memory building link args for %s", lt->name);
        return false;
    }
    size_t clen = 0;
    for (size_t i = 0; i < args.count; ++i) clen += strlen(args.items[i]) + 1;
    char *cmd_buf = rg_alloc(g, clen + 1);
    if (cmd_buf) {
        char *cp = cmd_buf;
        for (size_t i = 0; i < args.count; ++i) {
            size_t l = strlen(args.items[i]);
            memcpy(cp, args.items[i], l);
            cp += l;
            *cp++ = '\n';
        }
        rg_write_file(cmd_log, cmd_buf, (size_t)(cp - cmd_buf));
    }
    if (g->o.verbose) {
        pthread_mutex_lock(&g->io_mu);
        printf("  LINK   %-26s objs=%zu libs=%zu -> %s\n",
               lt->name, obj_count, lib_count, lt->resolved_output);
        fflush(stdout);
        pthread_mutex_unlock(&g->io_mu);
    }
    pid_t pid = -1;
    if (!rg_spawn_bg(args.items, args.count, out_log, err_log, &pid)) {
        rg_set_error(g, "cannot spawn linker %s for %s: %s", g->resolved_linker, lt->name, strerror(errno));
        return false;
    }
    double now = rb_now();
    *run_out = (RgLinkRun){pid, idx, obj_count, lib_count, err_log, now, now + (double)g->o.timeout_sec * 1000.0};
    lt->state = 1;
    return true;
}

/* Return: 1=ready, 0=waiting, -1=dependency failed */
static int rg_link_dep_status(const RgGraph *g, const RgLinkTarget *lt, const char **failed_name) {
    for (size_t i = 0; i < lt->all_sw_count; ++i) {
        const RgSwTarget *st = &g->sw_targets[lt->all_sw_deps[i]];
        if (st->state == 3) { if (failed_name) *failed_name = st->name; return -1; }
        if (st->state != 2) {
            if (g->swift_track_done) { if (failed_name) *failed_name = st->name; return -1; }
            return 0;
        }
    }
    for (size_t i = 0; i < lt->all_c_count; ++i) {
        const RgCTarget *ct = &g->c_targets[lt->all_c_deps[i]];
        if (ct->skip_compile) continue;
        if (ct->fail_count > 0) { if (failed_name) *failed_name = ct->name; return -1; }
        if (!ct->archived) {
            if (g->c_track_done) { if (failed_name) *failed_name = ct->name; return -1; }
            return 0;
        }
    }
    return 1;
}

static void *rg_run_link_track(void *arg) {
    RgGraph *g = arg;
    double t0 = rb_now();
    const char *link_root = rg_fmt(g, "%s/link", g->o.output_dir);
    if (!link_root || !rg_mkdir_p(link_root)) {
        rg_set_error(g, "cannot create link output directory under %s", g->o.output_dir);
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        g->link_ms = rb_now() - t0;
        return NULL;
    }

    size_t n = g->link_count;
    size_t max_concurrent_links = g->o.max_procs ? g->o.max_procs : rg_host_cpus();
    if (max_concurrent_links > n) max_concurrent_links = n;
    RgLinkRun *runs = calloc(max_concurrent_links ? max_concurrent_links : 1, sizeof(*runs));
    if (!runs) {
        rg_set_error(g, "out of memory starting link track");
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        g->link_ms = rb_now() - t0;
        return NULL;
    }

    size_t pending = n, nrun = 0, ok_links = 0;
    double first_start = 0.0, last_end = 0.0, total_link_ms = 0.0, longest_link_ms = 0.0;
    while ((pending > 0 || nrun > 0) && !(atomic_load(&g->stop) && !g->o.keep_going)) {
        /* Reap finished linker processes. */
        double now = rb_now();
        for (size_t i = 0; i < nrun;) {
            int status = 0;
            pid_t r = waitpid(runs[i].pid, &status, WNOHANG);
            if (r == 0) {
                if (now >= runs[i].deadline) {
                    kill(-runs[i].pid, SIGKILL);
                    while (waitpid(runs[i].pid, &status, 0) < 0 && errno == EINTR) {}
                    r = runs[i].pid;
                    status = -1;
                } else {
                    ++i;
                    continue;
                }
            }
            size_t li = runs[i].link_idx;
            RgLinkTarget *lt = &g->links[li];
            double t_end = rb_now();
            double dt_ms = t_end - runs[i].t_start;
            last_end = t_end;
            total_link_ms += dt_ms;
            if (dt_ms > longest_link_ms) longest_link_ms = dt_ms;
            int rc = (r > 0 && status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
            bool ok = (rc == 0 && rg_file_nonempty(lt->resolved_output));
            size_t out_sz = 0;
            const char *sig_str = "skip";
            if (ok && lt->sign) {
                CsStatus cs = CS_OK;
                if (rg_verify_macho_file(lt->resolved_output, &cs, &out_sz)) {
                    sig_str = "ok";
                } else {
                    ok = false;
                    sig_str = "FAIL";
                    rg_set_error(g, "link %s signature verification failed: %s",
                                 lt->name, cs_status_string(cs));
                }
            } else if (ok) {
                struct stat st;
                if (!stat(lt->resolved_output, &st)) out_sz = (size_t)st.st_size;
            }
            if (ok) {
                lt->state = 2;
                ok_links++;
            } else {
                lt->state = 3;
                if (rc != 0 || !rg_file_nonempty(lt->resolved_output)) {
                    char snip[384];
                    rg_read_snippet(runs[i].err_log, snip, sizeof(snip));
                    rg_set_error(g, "link %s failed (rc=%d): %s", lt->name, rc, snip);
                }
                if (!g->o.keep_going) atomic_store(&g->stop, 1);
            }
            pthread_mutex_lock(&g->io_mu);
            printf("  lnk %-26s objs=%4zu libs=%2zu  rc=%3d  sig=%-4s  bytes=%zu  %6.2fs  [@%5.2f->%5.2fs]\n",
                   lt->name, runs[i].objs, runs[i].libs, rc, sig_str, out_sz,
                   dt_ms / 1000.0, (runs[i].t_start - t0) / 1000.0, (t_end - t0) / 1000.0);
            fflush(stdout);
            pthread_mutex_unlock(&g->io_mu);
            runs[i] = runs[--nrun];
        }

        if (atomic_load(&g->stop) && !g->o.keep_going) break;

        /* Check pending links under state_mu for newly satisfied deps. */
        bool spawned = false;
        pthread_mutex_lock(&g->state_mu);
        for (size_t i = 0; i < n && nrun < max_concurrent_links && !atomic_load(&g->stop); ++i) {
            RgLinkTarget *lt = &g->links[i];
            if (lt->state != 0) continue;
            const char *failed_dep = NULL;
            int ds = rg_link_dep_status(g, lt, &failed_dep);
            if (ds == -1) {
                lt->state = 3;
                pending--;
                pthread_mutex_lock(&g->io_mu);
                printf("  lnk %-26s SKIP (dep %s failed)\n", lt->name, failed_dep ? failed_dep : "?");
                fflush(stdout);
                pthread_mutex_unlock(&g->io_mu);
                continue;
            }
            if (ds == 1) {
                pthread_mutex_unlock(&g->state_mu);
                if (!rg_launch_link(g, i, link_root, &runs[nrun])) {
                    lt->state = 3;
                    pending--;
                    if (!g->o.keep_going) atomic_store(&g->stop, 1);
                } else {
                    if (first_start == 0.0) first_start = runs[nrun].t_start;
                    pending--;
                    nrun++;
                    spawned = true;
                }
                pthread_mutex_lock(&g->state_mu);
            }
        }
        bool wait_for_deps = (nrun == 0 && pending > 0 && !spawned &&
                              !(atomic_load(&g->stop) && !g->o.keep_going));
        if (wait_for_deps) {
            if (g->c_track_done && g->swift_track_done) {
                pthread_mutex_unlock(&g->state_mu);
                break;
            }
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 50000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g->state_cv, &g->state_mu, &ts);
        }
        pthread_mutex_unlock(&g->state_mu);

        if (nrun > 0) {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, NULL);
        }
    }

    if (atomic_load(&g->stop) && !g->o.keep_going) {
        for (size_t i = 0; i < nrun; ++i) {
            kill(-runs[i].pid, SIGKILL);
            int st = 0;
            while (waitpid(runs[i].pid, &st, 0) < 0 && errno == EINTR) {}
        }
    }
    free(runs);
    g->links_ok = ok_links;
    g->link_ms = (first_start > 0.0 && last_end >= first_start) ? (last_end - first_start) : 0.0;
    pthread_mutex_lock(&g->io_mu);
    if (n > 1)
        printf("TRACK3_LINK_DONE %zu/%zu targets, wall=%.2fs sum=%.2fs max=%.2fs\n",
               ok_links, n, g->link_ms / 1000.0, total_link_ms / 1000.0, longest_link_ms / 1000.0);
    else
        printf("TRACK3_LINK_DONE %zu/%zu targets, wall=%.2fs\n",
               ok_links, n, g->link_ms / 1000.0);
    fflush(stdout);
    pthread_mutex_unlock(&g->io_mu);
    return NULL;
}

/* RESOURCE TRACK, RELEASE PACKAGING, AND APP VALIDATOR */

/* Pure-C23 helpers to extract top-level string keys from XML or bplist00 Info.plist. */
static uint64_t va_be_u(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}

static uint32_t va_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t va_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

typedef struct VaBplist {
    const uint8_t *data;
    size_t size;
    unsigned off_sz, ref_sz;
    uint64_t num_obj, top_obj, off_tbl;
} VaBplist;

static bool va_bp_obj_off(const VaBplist *bp, uint64_t idx, size_t *out) {
    if (idx >= bp->num_obj) return false;
    if (idx > (bp->size - bp->off_tbl) / bp->off_sz) return false;
    uint64_t off = va_be_u(bp->data + bp->off_tbl + idx * bp->off_sz, bp->off_sz);
    if (off < 8 || off >= bp->off_tbl) return false;
    *out = (size_t)off;
    return true;
}

static bool va_bp_len(const VaBplist *bp, size_t pos, uint64_t *len_out, size_t *body_out) {
    if (pos >= bp->off_tbl) return false;
    uint8_t lo = bp->data[pos] & 0x0f;
    pos++;
    if (lo < 0x0f) { *len_out = lo; *body_out = pos; return true; }
    if (pos >= bp->off_tbl || (bp->data[pos] & 0xf0) != 0x10) return false;
    unsigned nlog = bp->data[pos] & 0x0f;
    if (nlog > 3) return false;
    unsigned nbytes = 1u << nlog;
    pos++;
    if (nbytes > bp->off_tbl - pos) return false;
    *len_out = va_be_u(bp->data + pos, nbytes);
    *body_out = pos + nbytes;
    return true;
}

static bool va_bp_string(const VaBplist *bp, uint64_t idx, char *out, size_t cap) {
    size_t pos = 0;
    if (!va_bp_obj_off(bp, idx, &pos)) return false;
    uint8_t tag = bp->data[pos] & 0xf0;
    uint64_t len = 0;
    size_t body = 0;
    if (!va_bp_len(bp, pos, &len, &body)) return false;
    if (tag == 0x50) {
        if (len > bp->off_tbl - body || len >= cap) return false;
        memcpy(out, bp->data + body, (size_t)len);
        out[len] = 0;
        return true;
    }
    if (tag == 0x60) {
        if (len > (bp->off_tbl - body) / 2) return false;
        size_t o = 0;
        for (uint64_t i = 0; i < len; ++i) {
            uint32_t cp = (uint32_t)va_be_u(bp->data + body + i * 2, 2);
            if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < len) {
                uint32_t lo = (uint32_t)va_be_u(bp->data + body + (i + 1) * 2, 2);
                if (lo >= 0xdc00 && lo <= 0xdfff) {
                    cp = 0x10000u + (((cp - 0xd800u) << 10) | (lo - 0xdc00u));
                    ++i;
                }
            }
            if (cp < 0x80) {
                if (o + 2 > cap) return false;
                out[o++] = (char)cp;
            } else if (cp < 0x800) {
                if (o + 3 > cap) return false;
                out[o++] = (char)(0xc0 | (cp >> 6));
                out[o++] = (char)(0x80 | (cp & 0x3f));
            } else if (cp < 0x10000) {
                if (o + 4 > cap) return false;
                out[o++] = (char)(0xe0 | (cp >> 12));
                out[o++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                out[o++] = (char)(0x80 | (cp & 0x3f));
            } else {
                if (o + 5 > cap) return false;
                out[o++] = (char)(0xf0 | (cp >> 18));
                out[o++] = (char)(0x80 | ((cp >> 12) & 0x3f));
                out[o++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                out[o++] = (char)(0x80 | (cp & 0x3f));
            }
        }
        if (o >= cap) return false;
        out[o] = 0;
        return true;
    }
    return false;
}

static bool va_bp_get_string(const uint8_t *data, size_t size, const char *key,
                             char *out, size_t cap) {
    if (size < 40 || memcmp(data, "bplist00", 8) != 0 || !cap) return false;
    const uint8_t *tr = data + size - 32;
    VaBplist bp = {
        .data = data, .size = size,
        .off_sz = tr[6], .ref_sz = tr[7],
        .num_obj = va_be_u(tr + 8, 8),
        .top_obj = va_be_u(tr + 16, 8),
        .off_tbl = va_be_u(tr + 24, 8),
    };
    if ((bp.off_sz != 1 && bp.off_sz != 2 && bp.off_sz != 4 && bp.off_sz != 8) ||
        (bp.ref_sz != 1 && bp.ref_sz != 2 && bp.ref_sz != 4 && bp.ref_sz != 8) ||
        bp.off_tbl < 8 || bp.off_tbl > size - 32 ||
        bp.num_obj == 0 || bp.top_obj >= bp.num_obj ||
        bp.num_obj > (size - 32 - bp.off_tbl) / bp.off_sz)
        return false;
    size_t pos = 0;
    if (!va_bp_obj_off(&bp, bp.top_obj, &pos)) return false;
    if ((data[pos] & 0xf0) != 0xd0) return false;
    uint64_t count = 0;
    size_t body = 0;
    if (!va_bp_len(&bp, pos, &count, &body)) return false;
    if (count > (bp.off_tbl - body) / (2u * bp.ref_sz)) return false;
    char kbuf[512];
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t kref = va_be_u(data + body + i * bp.ref_sz, bp.ref_sz);
        uint64_t vref = va_be_u(data + body + (count + i) * bp.ref_sz, bp.ref_sz);
        if (va_bp_string(&bp, kref, kbuf, sizeof(kbuf)) && !strcmp(kbuf, key))
            return va_bp_string(&bp, vref, out, cap);
    }
    return false;
}

static size_t va_xml_unescape(const char *src, size_t len, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < len && o + 1 < cap;) {
        if (src[i] == '&') {
            if (len - i >= 5 && !memcmp(src + i, "&amp;", 5)) { out[o++] = '&'; i += 5; continue; }
            if (len - i >= 4 && !memcmp(src + i, "&lt;", 4)) { out[o++] = '<'; i += 4; continue; }
            if (len - i >= 4 && !memcmp(src + i, "&gt;", 4)) { out[o++] = '>'; i += 4; continue; }
            if (len - i >= 6 && !memcmp(src + i, "&quot;", 6)) { out[o++] = '"'; i += 6; continue; }
            if (len - i >= 6 && !memcmp(src + i, "&apos;", 6)) { out[o++] = '\''; i += 6; continue; }
        }
        out[o++] = src[i++];
    }
    if (cap) out[o] = 0;
    return o;
}

static bool va_xml_get_string(const uint8_t *data, size_t size, const char *key,
                              char *out, size_t cap) {
    if (!cap || !size) return false;
    const char *p = (const char *)data, *end = p + size;
    int depth = 0;
    bool have_key = false, key_match = false;
    char kbuf[512];
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) break;
        if (end - lt >= 4 && !memcmp(lt, "<!--", 4)) {
            const char *c_end = strstr(lt + 4, "-->");
            if (!c_end || c_end >= end) break;
            p = c_end + 3;
            continue;
        }
        if (end - lt >= 2 && (lt[1] == '?' || lt[1] == '!')) {
            const char *gt = memchr(lt + 2, '>', (size_t)(end - lt - 2));
            if (!gt) break;
            p = gt + 1;
            continue;
        }
        const char *gt = memchr(lt + 1, '>', (size_t)(end - lt - 1));
        if (!gt) break;
        const char *tn = lt + 1;
        bool closing = (*tn == '/');
        if (closing) ++tn;
        const char *te = tn;
        while (te < gt && !isspace((unsigned char)*te) && *te != '/') ++te;
        size_t tlen = (size_t)(te - tn);
        bool self_close = (gt > tn && gt[-1] == '/');
        p = gt + 1;
        if (tlen == 4 && !memcmp(tn, "dict", 4)) {
            if (closing) {
                if (depth > 0) --depth;
                if (depth == 0) break;
            } else if (!self_close) {
                if (depth == 1 && have_key) { have_key = false; key_match = false; }
                ++depth;
            }
            continue;
        }
        if (depth != 1) continue;
        if (!closing && !self_close && tlen == 3 && !memcmp(tn, "key", 3)) {
            const char *close_k = memchr(p, '<', (size_t)(end - p));
            if (!close_k || end - close_k < 6 || memcmp(close_k, "</key>", 6)) return false;
            va_xml_unescape(p, (size_t)(close_k - p), kbuf, sizeof(kbuf));
            have_key = true;
            key_match = !strcmp(kbuf, key);
            p = close_k + 6;
            continue;
        }
        if (have_key) {
            if (key_match) {
                if (tlen == 6 && !memcmp(tn, "string", 6) && !closing) {
                    if (self_close) { out[0] = 0; return true; }
                    const char *close_s = memchr(p, '<', (size_t)(end - p));
                    if (!close_s || end - close_s < 9 || memcmp(close_s, "</string>", 9))
                        return false;
                    va_xml_unescape(p, (size_t)(close_s - p), out, cap);
                    return true;
                }
                return false;
            }
            have_key = false;
            key_match = false;
        }
    }
    return false;
}

static bool va_plist_get_string(const uint8_t *data, size_t size, const char *key,
                                char *out, size_t cap) {
    if (size >= 8 && !memcmp(data, "bplist00", 8))
        return va_bp_get_string(data, size, key, out, cap);
    return va_xml_get_string(data, size, key, out, cap);
}

static bool va_read_file_malloc(const char *path, uint8_t **out_buf, size_t *out_sz) {
    *out_buf = NULL;
    *out_sz = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uintmax_t)st.st_size > (size_t)256u * 1024u * 1024u) {
        close(fd);
        return false;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = malloc(sz ? sz : 1);
    if (!buf) { close(fd); return false; }
    size_t pos = 0;
    while (pos < sz) {
        ssize_t n = read(fd, buf + pos, sz - pos > 1048576 ? 1048576 : sz - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { free(buf); close(fd); return false; }
        pos += (size_t)n;
    }
    close(fd);
    *out_buf = buf;
    *out_sz = sz;
    return true;
}

static bool va_ci_contains(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    if (!nl) return true;
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == nl) return true;
    }
    return false;
}

static bool rg_copy_file(const char *src, const char *dst, mode_t mode) {
    if (!rg_parent_dir_mkdir(dst)) return false;
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, (mode & 0111) ? 0755 : 0644);
    if (out < 0) { close(in); return false; }
    uint8_t *buf = malloc(65536);
    if (!buf) { close(in); close(out); return false; }
    bool ok = true;
    for (;;) {
        ssize_t r = read(in, buf, 65536);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { ok = false; break; }
        if (r == 0) break;
        size_t pos = 0;
        while (pos < (size_t)r) {
            ssize_t w = write(out, buf + pos, (size_t)r - pos);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { ok = false; break; }
            pos += (size_t)w;
        }
        if (!ok) break;
    }
    free(buf);
    if (close(out)) ok = false;
    close(in);
    if (ok) chmod(dst, (mode & 0111) ? 0755 : 0644);
    return ok;
}

static bool rg_copy_tree(const char *src, const char *dst, size_t *files_copied, unsigned depth) {
    if (depth > 64) return false;
    struct stat st;
    if (lstat(src, &st)) return false;
    if (S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t len = readlink(src, target, sizeof(target) - 1);
        if (len < 0) return false;
        target[len] = 0;
        if (!rg_parent_dir_mkdir(dst)) return false;
        unlink(dst);
        if (symlink(target, dst)) return false;
        if (files_copied) (*files_copied)++;
        return true;
    }
    if (S_ISREG(st.st_mode)) {
        if (!rg_copy_file(src, dst, st.st_mode)) return false;
        if (files_copied) (*files_copied)++;
        return true;
    }
    if (!S_ISDIR(st.st_mode)) return false;
    if (!rg_mkdir_p(dst)) return false;
    DIR *dp = opendir(src);
    if (!dp) return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(dp)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        size_t sl = strlen(src) + strlen(ent->d_name) + 2;
        size_t dl = strlen(dst) + strlen(ent->d_name) + 2;
        char *sc = malloc(sl), *dc = malloc(dl);
        if (!sc || !dc) { free(sc); free(dc); ok = false; break; }
        snprintf(sc, sl, "%s/%s", src, ent->d_name);
        snprintf(dc, dl, "%s/%s", dst, ent->d_name);
        ok = rg_copy_tree(sc, dc, files_copied, depth + 1);
        free(sc);
        free(dc);
    }
    closedir(dp);
    return ok;
}

static bool rg_count_files(const char *path, size_t *count, unsigned depth) {
    if (depth > 64) return false;
    struct stat st;
    if (lstat(path, &st)) return false;
    if (!S_ISDIR(st.st_mode)) { (*count)++; return true; }
    DIR *dp = opendir(path);
    if (!dp) return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(dp)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        size_t n = strlen(path) + strlen(ent->d_name) + 2;
        char *child = malloc(n);
        if (!child) { ok = false; break; }
        snprintf(child, n, "%s/%s", path, ent->d_name);
        ok = rg_count_files(child, count, depth + 1);
        free(child);
    }
    closedir(dp);
    return ok;
}

typedef struct RgAbList {
    AbFile *items;
    size_t count, cap;
} RgAbList;

static bool rg_ab_push(RgAbList *list, const char *rel, uint8_t *data, size_t sz, uint32_t mode) {
    if (list->count == list->cap) {
        size_t ncap = list->cap ? list->cap * 2 : 32;
        AbFile *n = realloc(list->items, ncap * sizeof(*n));
        if (!n) return false;
        list->items = n;
        list->cap = ncap;
    }
    char *p = strdup(rel);
    if (!p) return false;
    list->items[list->count++] = (AbFile){p, {data, sz}, mode};
    return true;
}

static void rg_ab_free_list(RgAbList *list) {
    for (size_t i = 0; i < list->count; ++i) {
        free((void *)list->items[i].path);
        free((void *)list->items[i].data.data);
    }
    free(list->items);
    *list = (RgAbList){0};
}

static bool rg_collect_bundle_files(const char *root, const char *rel, RgAbList *out,
                                    const RgStrs *skips, unsigned depth) {
    if (depth > 64) return false;
    size_t fl = strlen(root) + (rel[0] ? strlen(rel) + 1 : 0) + 1;
    char *full = malloc(fl);
    if (!full) return false;
    if (rel[0]) snprintf(full, fl, "%s/%s", root, rel);
    else snprintf(full, fl, "%s", root);
    struct stat st;
    if (lstat(full, &st)) { free(full); return false; }
    if (S_ISDIR(st.st_mode)) {
        DIR *dp = opendir(full);
        free(full);
        if (!dp) return false;
        bool ok = true;
        struct dirent *ent;
        while (ok && (ent = readdir(dp)) != NULL) {
            if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
            size_t rl = (rel[0] ? strlen(rel) + 1 : 0) + strlen(ent->d_name) + 1;
            char *crel = malloc(rl);
            if (!crel) { ok = false; break; }
            if (rel[0]) snprintf(crel, rl, "%s/%s", rel, ent->d_name);
            else snprintf(crel, rl, "%s", ent->d_name);
            ok = rg_collect_bundle_files(root, crel, out, skips, depth + 1);
            free(crel);
        }
        closedir(dp);
        return ok;
    }
    if (skips) {
        for (size_t i = 0; i < skips->count; ++i) {
            if (!strcmp(rel, skips->items[i])) {
                free(full);
                return true;
            }
        }
    }
    if (S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t len = readlink(full, target, sizeof(target) - 1);
        free(full);
        if (len < 0) return false;
        uint8_t *buf = malloc((size_t)len);
        if (!buf && len > 0) return false;
        if (len > 0) memcpy(buf, target, (size_t)len);
        if (!rg_ab_push(out, rel, buf, (size_t)len, AB_SYMLINK | 0777)) { free(buf); return false; }
        return true;
    }
    if (S_ISREG(st.st_mode)) {
        uint8_t *buf = NULL;
        size_t sz = 0;
        bool ok = va_read_file_malloc(full, &buf, &sz);
        free(full);
        if (!ok) return false;
        uint32_t mode = (st.st_mode & 0111) ? 0755 : 0644;
        if (!rg_ab_push(out, rel, buf, sz, mode)) { free(buf); return false; }
        return true;
    }
    free(full);
    return false;
}

static const char *rg_actool_platform(const RgGraph *g) {
    if (g->o.target_triple) {
        if (strstr(g->o.target_triple, "macos")) return "macosx";
        if (strstr(g->o.target_triple, "ios") && !strstr(g->o.target_triple, "simulator"))
            return "iphoneos";
    }
    return "iphonesimulator";
}

typedef struct RgResRun {
    pid_t pid;
    size_t res_idx;
    const size_t *group_idxs;
    size_t group_count;
    const char *err_log;
    const char *out_target;
    const char *method;
    double t_start;
    double deadline;
} RgResRun;

static const char *rg_norm_res_dest(RgGraph *g, const char *dest) {
    if (!dest || !*dest) return "";
    while (dest[0] == '.' && dest[1] == '/') dest += 2;
    size_t len = strlen(dest);
    while (len > 0 && dest[len - 1] == '/') len--;
    if (!len || (len == 1 && dest[0] == '.')) return "";
    char *s = rg_alloc(g, len + 1);
    if (!s) return NULL;
    memcpy(s, dest, len);
    s[len] = 0;
    return s;
}

static bool rg_res_stem(RgGraph *g, const char *path, const char **out) {
    const char *leaf = rb_leaf(path);
    const char *ext = strrchr(leaf, '.');
    size_t len = ext ? (size_t)(ext - leaf) : strlen(leaf);
    if (!len) len = strlen(leaf);
    char *s = rg_alloc(g, len + 1);
    if (!s) return false;
    memcpy(s, leaf, len);
    s[len] = 0;
    *out = s;
    return true;
}

static bool rg_run_res_xcstrings_c23(RgGraph *g, RgResource *r, const char *out_dir) {
    uint8_t *in_buf = NULL;
    size_t in_sz = 0;
    if (!va_read_file_malloc(r->src, &in_buf, &in_sz)) {
        rg_set_error(g, "cannot read string catalog %s", r->src);
        return false;
    }
    const char *table = r->extra;
    if (!table && !rg_res_stem(g, r->src, &table)) { free(in_buf); return false; }
    AcOutputs outputs = {0};
    AcError err = {0};
    bool ok = ac_xcstrings_compile(in_buf, in_sz, table, &outputs, &err);
    free(in_buf);
    if (!ok) {
        rg_set_error(g, "xcstrings compile failed (%s:%u:%u): %s", r->src,
                     err.line ? (unsigned)err.line : 1u, err.column ? (unsigned)err.column : 1u,
                     err.message);
        return false;
    }
    for (size_t i = 0; i < outputs.count; ++i) {
        const AcOutput *item = &outputs.items[i];
        const char *dst = rg_fmt(g, "%s/%s", out_dir, item->path);
        if (!dst || !rg_parent_dir_mkdir(dst) ||
            !rg_write_file(dst, (const char *)item->contents.data, item->contents.size)) {
            rg_set_error(g, "cannot write compiled catalog output %s", dst ? dst : item->path);
            ok = false;
            break;
        }
    }
    r->files_out = outputs.count;
    ac_outputs_free(&outputs);
    return ok;
}

static bool rg_launch_res_tool(RgGraph *g, const size_t *idxs, size_t count,
                               const char *stage_dir, const char *log_dir, RgResRun *run_out) {
    size_t idx = idxs[0];
    RgResource *r = &g->resources[idx];
    const char *norm_dest = rg_norm_res_dest(g, r->dest);
    if (!norm_dest) {
        rg_set_error(g, "out of memory normalizing destination for %s", r->src);
        return false;
    }
    const char *out_dir = norm_dest[0] ? rg_fmt(g, "%s/%s", stage_dir, norm_dest) : stage_dir;
    if (!out_dir || !rg_mkdir_p(out_dir)) {
        rg_set_error(g, "cannot create resource output dir for %s", r->src);
        return false;
    }
    RgStrs args = {0};
    const char *method = "xcrun";
    const char *out_target = out_dir;
    bool ok = true;
    if (r->kind == RG_RES_XCASSETS) {
        method = "actool";
        const char *plat = rg_actool_platform(g);
        const char *minos = g->o.minimum_os ? g->o.minimum_os : "17.0";
        ok = rg_push_str(g, &args, "xcrun") && rg_push_str(g, &args, "actool") &&
             rg_push_str(g, &args, "--compile") && rg_push_str(g, &args, out_dir) &&
             rg_push_str(g, &args, "--platform") && rg_push_str(g, &args, plat) &&
             rg_push_str(g, &args, "--minimum-deployment-target") && rg_push_str(g, &args, minos) &&
             rg_push_str(g, &args, "--output-format") && rg_push_str(g, &args, "human-readable-text") &&
             rg_push_str(g, &args, "--notices") && rg_push_str(g, &args, "--warnings") &&
             rg_push_str(g, &args, "--errors");
        for (size_t k = 0; ok && k < count; ++k)
            ok = rg_push_str(g, &args, g->resources[idxs[k]].src);
    } else if (r->kind == RG_RES_XCSTRINGS) {
        method = "xcstringstool";
        ok = rg_push_str(g, &args, "xcrun") && rg_push_str(g, &args, "xcstringstool") &&
             rg_push_str(g, &args, "compile") &&
             rg_push_str(g, &args, "--serialization-format") && rg_push_str(g, &args, "binary") &&
             rg_push_str(g, &args, "-o") && rg_push_str(g, &args, out_dir) &&
             rg_push_str(g, &args, r->src);
    } else if (r->kind == RG_RES_COREML) {
        method = "coremlc";
        ok = rg_push_str(g, &args, "xcrun") && rg_push_str(g, &args, "coremlc") &&
             rg_push_str(g, &args, "compile") && rg_push_str(g, &args, r->src) &&
             rg_push_str(g, &args, out_dir);
    } else if (r->kind == RG_RES_IB) {
        method = "ibtool";
        const char *stem = NULL;
        const char *ext = strrchr(rb_leaf(r->src), '.');
        bool is_sb = ext && !strcasecmp(ext, ".storyboard");
        ok = rg_res_stem(g, r->src, &stem);
        const char *compiled = ok ? rg_fmt(g, "%s/%s.%s", out_dir, stem, is_sb ? "storyboardc" : "nib") : NULL;
        out_target = compiled;
        const char *minos = g->o.minimum_os ? g->o.minimum_os : "17.0";
        ok = compiled && rg_push_str(g, &args, "xcrun") && rg_push_str(g, &args, "ibtool") &&
             rg_push_str(g, &args, "--errors") && rg_push_str(g, &args, "--warnings") &&
             rg_push_str(g, &args, "--notices") &&
             rg_push_str(g, &args, "--minimum-deployment-target") && rg_push_str(g, &args, minos) &&
             rg_push_str(g, &args, "--compile") && rg_push_str(g, &args, compiled) &&
             rg_push_str(g, &args, r->src);
    } else {
        return false;
    }
    const char *out_log = rg_fmt(g, "%s/%zu.out", log_dir, idx);
    const char *err_log = rg_fmt(g, "%s/%zu.err", log_dir, idx);
    if (!ok || !out_log || !err_log) {
        rg_set_error(g, "out of memory preparing resource command for %s", r->src);
        return false;
    }
    pid_t pid = -1;
    if (!rg_spawn_bg(args.items, args.count, out_log, err_log, &pid)) {
        rg_set_error(g, "cannot spawn %s for %s: %s", method, r->src, strerror(errno));
        return false;
    }
    double now = rb_now();
    *run_out = (RgResRun){pid, idx, idxs, count, err_log, out_target, method, now,
                          now + (double)g->o.timeout_sec * 1000.0};
    for (size_t k = 0; k < count; ++k) g->resources[idxs[k]].state = 1;
    return true;
}

static void rg_reap_res_run(RgGraph *g, const RgResRun *run, pid_t p, int st,
                            size_t *ok_res, size_t *total_files) {
    int rc = (p > 0 && st != -1 && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;
    bool ok = (rc == 0);
    size_t cnt = 0;
    if (ok) {
        if (run->out_target) rg_count_files(run->out_target, &cnt, 0);
        *total_files += cnt;
        for (size_t k = 0; k < run->group_count; ++k) {
            RgResource *rr = &g->resources[run->group_idxs[k]];
            rr->files_out = k == 0 ? cnt : 0;
            rr->state = 2;
            (*ok_res)++;
        }
    } else {
        char snip[384];
        rg_read_snippet(run->err_log, snip, sizeof(snip));
        RgResource *lead = &g->resources[run->res_idx];
        for (size_t k = 0; k < run->group_count; ++k)
            g->resources[run->group_idxs[k]].state = 3;
        g->res_failed = true;
        rg_set_error(g, "resource %s failed (%s, rc=%d): %s",
                     lead->src, run->method, rc, snip);
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
    }
    double elapsed = (rb_now() - run->t_start) / 1000.0;
    pthread_mutex_lock(&g->io_mu);
    for (size_t k = 0; k < run->group_count; ++k) {
        RgResource *rr = &g->resources[run->group_idxs[k]];
        printf("  res %-14s %-26s method=%-13s files=%zu rc=%d %.2fs\n",
               rg_res_kind_name(rr->kind, rr->use_tool), rb_leaf(rr->src), run->method,
               rr->files_out, rc, elapsed);
    }
    fflush(stdout);
    pthread_mutex_unlock(&g->io_mu);
}

static bool rg_reap_res_slot(RgGraph *g, RgResRun *runs, size_t *nrun,
                             size_t *ok_res, size_t *total_files) {
    double now = rb_now();
    bool reaped = false;
    for (size_t k = 0; k < *nrun;) {
        int st = 0;
        pid_t p = waitpid(runs[k].pid, &st, WNOHANG);
        if (p == 0) {
            if (now >= runs[k].deadline) {
                kill(-runs[k].pid, SIGKILL);
                while (waitpid(runs[k].pid, &st, 0) < 0 && errno == EINTR) {}
                p = runs[k].pid;
                st = -1;
            } else { ++k; continue; }
        }
        reaped = true;
        rg_reap_res_run(g, &runs[k], p, st, ok_res, total_files);
        runs[k] = runs[--(*nrun)];
    }
    return reaped;
}

static void *rg_run_resource_track(void *arg) {
    RgGraph *g = arg;
    double t0 = rb_now();
    const char *stage_dir = rg_fmt(g, "%s/resources/stage", g->o.output_dir);
    const char *log_dir = rg_fmt(g, "%s/resources/logs", g->o.output_dir);
    g->res_stage_dir = stage_dir;
    if (!stage_dir || !log_dir || !rg_mkdir_p(stage_dir) || !rg_mkdir_p(log_dir)) {
        rg_set_error(g, "cannot create resource stage directories under %s", g->o.output_dir);
        pthread_mutex_lock(&g->state_mu);
        g->res_failed = true;
        g->res_track_done = true;
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        pthread_cond_broadcast(&g->state_cv);
        pthread_mutex_unlock(&g->state_mu);
        g->res_ms = rb_now() - t0;
        return NULL;
    }

    size_t n = g->res_count, ok_res = 0, total_files = 0;
    uint8_t *xc_grouped = n ? calloc(n, sizeof(*xc_grouped)) : NULL;
    if (n && !xc_grouped) {
        rg_set_error(g, "out of memory preparing resource grouping");
        pthread_mutex_lock(&g->state_mu);
        g->res_failed = true;
        g->res_track_done = true;
        if (!g->o.keep_going) atomic_store(&g->stop, 1);
        pthread_cond_broadcast(&g->state_cv);
        pthread_mutex_unlock(&g->state_mu);
        g->res_ms = rb_now() - t0;
        return NULL;
    }
    RgResRun runs[4];
    size_t nrun = 0;

    /* Pass 1: spawn external xcrun actions first (up to 4 in parallel) so slow tools like
     * actool/ibtoold start immediately. Multiple asset catalogs targeting the same normalized
     * destination are passed to a single actool invocation so they merge into one Assets.car. */
    for (size_t i = 0; i < n && !(atomic_load(&g->stop) && !g->o.keep_going); ++i) {
        if (xc_grouped[i]) continue;
        RgResource *r = &g->resources[i];
        bool is_local = (r->kind == RG_RES_COPY) ||
                        (r->kind == RG_RES_XCSTRINGS && !r->use_tool);
        if (is_local) continue;

        size_t *group = rg_alloc(g, n * sizeof(*group));
        if (!group) {
            r->state = 3;
            g->res_failed = true;
            rg_set_error(g, "out of memory preparing resource group for %s", r->src);
            if (!g->o.keep_going) atomic_store(&g->stop, 1);
            break;
        }
        size_t gcount = 0;
        group[gcount++] = i;
        if (r->kind == RG_RES_XCASSETS) {
            xc_grouped[i] = 1;
            const char *key = rg_norm_res_dest(g, r->dest);
            if (!key) {
                r->state = 3;
                g->res_failed = true;
                rg_set_error(g, "out of memory normalizing destination for %s", r->src);
                if (!g->o.keep_going) atomic_store(&g->stop, 1);
                break;
            }
            for (size_t j = i + 1; j < n; ++j) {
                if (xc_grouped[j] || g->resources[j].kind != RG_RES_XCASSETS) continue;
                const char *k2 = rg_norm_res_dest(g, g->resources[j].dest);
                if (k2 && !strcmp(key, k2)) {
                    xc_grouped[j] = 1;
                    group[gcount++] = j;
                }
            }

            const char *disable_env = getenv("RAPIDC_DISABLE_NATIVE_CAR");
            bool use_native = !(disable_env && !strcmp(disable_env, "1"));
            if (use_native) {
                const char *out_dir = key[0] ? rg_fmt(g, "%s/%s", stage_dir, key) : stage_dir;
                const char *out_car = out_dir ? rg_fmt(g, "%s/Assets.car", out_dir) : NULL;
                const char **dirs = rg_alloc(g, gcount * sizeof(*dirs));
                if (!out_dir || !out_car || !dirs || !rg_mkdir_p(out_dir)) {
                    for (size_t k = 0; k < gcount; ++k) g->resources[group[k]].state = 3;
                    g->res_failed = true;
                    rg_set_error(g, "cannot prepare native CAR output for %s", r->src);
                    if (!g->o.keep_going) atomic_store(&g->stop, 1);
                    continue;
                }
                for (size_t k = 0; k < gcount; ++k) dirs[k] = g->resources[group[k]].src;
                CarCompileOptions car_opts = {
                    .platform = rg_actool_platform(g),
                    .minimum_os = g->o.minimum_os ? g->o.minimum_os : "17.0",
                    .compress_bitmaps = true,
                };
                CarCompileStats car_stats = {0};
                char car_err[512] = {0};
                double t_car = rb_now();
                bool ok = car_compile_catalogs(dirs, gcount, out_car, &car_opts,
                                               &car_stats, car_err, sizeof(car_err));
                double elapsed = (rb_now() - t_car) / 1000.0;
                if (ok) {
                    total_files += 1;
                    pthread_mutex_lock(&g->io_mu);
                    for (size_t k = 0; k < gcount; ++k) {
                        RgResource *rr = &g->resources[group[k]];
                        rr->files_out = k == 0 ? 1 : 0;
                        rr->state = 2;
                        ok_res++;
                        printf("  res %-14s %-26s method=%-13s files=%zu rc=0 %.2fs\n",
                               rg_res_kind_name(rr->kind, rr->use_tool), rb_leaf(rr->src),
                               "native-car", rr->files_out, elapsed);
                    }
                    fflush(stdout);
                    pthread_mutex_unlock(&g->io_mu);
                } else {
                    for (size_t k = 0; k < gcount; ++k) g->resources[group[k]].state = 3;
                    g->res_failed = true;
                    rg_set_error(g, "resource %s failed (native-car): %s",
                                 r->src, car_err[0] ? car_err :
                                 (car_stats.fallback_reason[0] ? car_stats.fallback_reason : "unsupported asset"));
                    if (!g->o.keep_going) atomic_store(&g->stop, 1);
                }
                continue;
            }
        }

        while (nrun >= 4 && !(atomic_load(&g->stop) && !g->o.keep_going)) {
            if (!rg_reap_res_slot(g, runs, &nrun, &ok_res, &total_files)) {
                struct timespec ts = {0, 1000000};
                nanosleep(&ts, NULL);
            }
        }
        if (atomic_load(&g->stop) && !g->o.keep_going) break;
        if (!rg_launch_res_tool(g, group, gcount, stage_dir, log_dir, &runs[nrun])) {
            for (size_t k = 0; k < gcount; ++k) g->resources[group[k]].state = 3;
            g->res_failed = true;
            if (!g->o.keep_going) atomic_store(&g->stop, 1);
        } else {
            nrun++;
        }
    }

    /* Pass 2: run pure-C23 actions and copies inline while external tools execute in parallel. */
    for (size_t i = 0; i < n && !(atomic_load(&g->stop) && !g->o.keep_going); ++i) {
        RgResource *resource = &g->resources[i];
        bool runs_in_process = (resource->kind == RG_RES_COPY) ||
                               (resource->kind == RG_RES_XCSTRINGS && !resource->use_tool);
        if (!runs_in_process) continue;
        double start_ms = rb_now();
        bool succeeded = false;
        const char *method = "copy";
        if (resource->kind == RG_RES_COPY) {
            const char *dest_path = NULL;
            if (!resource->dest) {
                dest_path = rg_fmt(g, "%s/%s", stage_dir, rb_leaf(resource->src));
            } else {
                struct stat src_stat;
                bool is_file = !stat(resource->src, &src_stat) && S_ISREG(src_stat.st_mode);
                bool dir_dest = !strcmp(resource->dest, ".") || !resource->dest[0] ||
                                resource->dest[strlen(resource->dest) - 1] == '/';
                const char *normalized_dest = rg_norm_res_dest(g, resource->dest);
                if (!normalized_dest) dest_path = NULL;
                else if (is_file && dir_dest)
                    dest_path = normalized_dest[0]
                        ? rg_fmt(g, "%s/%s/%s", stage_dir, normalized_dest, rb_leaf(resource->src))
                        : rg_fmt(g, "%s/%s", stage_dir, rb_leaf(resource->src));
                else
                    dest_path = normalized_dest[0]
                        ? rg_fmt(g, "%s/%s", stage_dir, normalized_dest)
                        : stage_dir;
            }
            size_t copied = 0;
            succeeded = dest_path && rg_copy_tree(resource->src, dest_path, &copied, 0);
            resource->files_out = copied;
            if (!succeeded)
                rg_set_error(g, "resource copy failed: %s -> %s",
                             resource->src, dest_path ? dest_path : "?");
        } else {
            method = "pure-c23";
            const char *normalized_dest = rg_norm_res_dest(g, resource->dest);
            const char *out_dir = (normalized_dest && normalized_dest[0])
                ? rg_fmt(g, "%s/%s", stage_dir, normalized_dest)
                : (normalized_dest ? stage_dir : NULL);
            succeeded = out_dir && rg_mkdir_p(out_dir) &&
                        rg_run_res_xcstrings_c23(g, resource, out_dir);
        }
        if (succeeded) {
            resource->state = 2;
            ok_res++;
            total_files += resource->files_out;
        } else {
            resource->state = 3;
            g->res_failed = true;
            if (!g->o.keep_going) atomic_store(&g->stop, 1);
        }
        pthread_mutex_lock(&g->io_mu);
        printf("  res %-14s %-26s method=%-13s files=%zu rc=%d %.2fs\n",
               rg_res_kind_name(resource->kind, resource->use_tool), rb_leaf(resource->src), method,
               resource->files_out, succeeded ? 0 : 1, (rb_now() - start_ms) / 1000.0);
        fflush(stdout);
        pthread_mutex_unlock(&g->io_mu);
    }

    while (nrun > 0) {
        if (atomic_load(&g->stop) && !g->o.keep_going) {
            for (size_t k = 0; k < nrun; ++k) {
                kill(-runs[k].pid, SIGKILL);
                int st = 0;
                while (waitpid(runs[k].pid, &st, 0) < 0 && errno == EINTR) {}
            }
            break;
        }
        if (!rg_reap_res_slot(g, runs, &nrun, &ok_res, &total_files)) {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, NULL);
        }
    }
    free(xc_grouped);

    g->res_ok = ok_res;
    g->res_files_out = total_files;
    g->res_ms = rb_now() - t0;
    pthread_mutex_lock(&g->io_mu);
    printf("TRACK_RES_DONE %zu/%zu actions, files=%zu, wall=%.2fs\n",
           ok_res, n, total_files, g->res_ms / 1000.0);
    fflush(stdout);
    pthread_mutex_unlock(&g->io_mu);
    pthread_mutex_lock(&g->state_mu);
    g->res_track_done = true;
    pthread_cond_broadcast(&g->state_cv);
    pthread_mutex_unlock(&g->state_mu);
    return NULL;
}

static bool rg_same_realpath(const char *a, const char *b) {
    char ra[PATH_MAX], rb[PATH_MAX];
    return realpath(a, ra) && realpath(b, rb) && !strcmp(ra, rb);
}

static bool rg_macho_filetype(const char *path, uint32_t *type_out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct mach_header_64 h;
    ssize_t n = read(fd, &h, sizeof(h));
    close(fd);
    if (n != (ssize_t)sizeof(h) || h.magic != MH_MAGIC_64) return false;
    if (type_out) *type_out = h.filetype;
    return true;
}

static bool rg_is_macho_exec(const char *path) {
    uint32_t ft = 0;
    return rg_macho_filetype(path, &ft) && ft == MH_EXECUTE;
}

typedef struct RgNested {
    const RgLinkTarget *lt;
    AbKind kind;
    const char *rel_path;  /* e.g. PlugIns/W.appex, Frameworks/F.framework, Frameworks/libY.dylib */
    const char *exe_name;  /* executable basename (or dylib leaf) */
    const char *exe_rel;   /* full relative path of binary inside app_dir */
    const char *dst_dir;   /* app_dir/<rel_path> for bundles; NULL for dylib */
    const char *exe_dst;   /* app_dir/<exe_rel> */
    const char *plist_dst; /* app_dir/<rel_path>/Info.plist for bundles; NULL for dylib */
    size_t depth;          /* slash count in rel_path */
} RgNested;

static const char *rg_nested_kind_name(AbKind kind) {
    if (kind == AB_EXTENSION) return "appex";
    if (kind == AB_FRAMEWORK) return "framework";
    if (kind == AB_DYLIB) return "dylib";
    return "app";
}

static size_t rg_slash_count(const char *s) {
    size_t n = 0;
    for (; s && *s; ++s) if (*s == '/') ++n;
    return n;
}

static int rg_nested_cmp(const void *a, const void *b) {
    const RgNested *na = a, *nb = b;
    if (na->depth != nb->depth) return na->depth > nb->depth ? -1 : 1;
    int oa = na->kind == AB_DYLIB ? 0 : na->kind == AB_FRAMEWORK ? 1 : 2;
    int ob = nb->kind == AB_DYLIB ? 0 : nb->kind == AB_FRAMEWORK ? 1 : 2;
    if (oa != ob) return oa - ob;
    return strcmp(na->rel_path, nb->rel_path);
}

static const char *rg_last_substr(const char *hay, const char *needle) {
    const char *found = NULL, *p = hay;
    size_t nl = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) {
        found = p;
        p += nl;
    }
    return found;
}

static bool rg_classify_nested(RgGraph *g, const RgLinkTarget *sub, const char *app_dir,
                               const char *lt_app_prefix, size_t lt_app_prefix_len,
                               RgNested *out) {
    const char *src = sub->resolved_output;
    if (!src || !*src) return false;
    const char *rel_full = NULL;
    size_t app_dir_len = strlen(app_dir);
    if (!strncmp(src, app_dir, app_dir_len) && src[app_dir_len] == '/') {
        rel_full = src + app_dir_len + 1;
    } else if (lt_app_prefix && !strncmp(src, lt_app_prefix, lt_app_prefix_len)) {
        rel_full = src + lt_app_prefix_len;
    } else {
        const char *ext = rg_last_substr(src, ".appex/");
        const char *fw = rg_last_substr(src, ".framework/");
        const char *best = (ext && (!fw || ext > fw)) ? ext : fw;
        if (best) {
            bool is_ext = (best == ext);
            size_t slen = is_ext ? 6 : 10;
            const char *exe_part = best + slen + 1;
            if (!exe_part[0] || strchr(exe_part, '/')) return false;
            const char *bstart = best;
            while (bstart > src && bstart[-1] != '/') --bstart;
            const char *parent = is_ext ? "PlugIns" : "Frameworks";
            rel_full = rg_fmt(g, "%s/%.*s/%s", parent,
                              (int)((best + slen) - bstart), bstart, exe_part);
        } else if (sub->dylib && rd_suffix(rb_leaf(src), ".dylib") && strstr(src, "/Frameworks/")) {
            rel_full = rg_fmt(g, "Frameworks/%s", rb_leaf(src));
        }
    }
    if (!rel_full || !*rel_full) return false;

    const char *ext = rg_last_substr(rel_full, ".appex/");
    const char *fw = rg_last_substr(rel_full, ".framework/");
    AbKind kind;
    const char *rel_path = NULL, *exe_name = NULL;
    if (ext && (!fw || ext > fw)) {
        kind = AB_EXTENSION;
        exe_name = ext + 7;
        if (!exe_name[0] || strchr(exe_name, '/')) return false;
        rel_path = rg_fmt(g, "%.*s.appex", (int)(ext - rel_full), rel_full);
    } else if (fw) {
        kind = AB_FRAMEWORK;
        exe_name = fw + 11;
        if (!exe_name[0] || strchr(exe_name, '/')) return false;
        rel_path = rg_fmt(g, "%.*s.framework", (int)(fw - rel_full), rel_full);
    } else if (sub->dylib || rd_suffix(rel_full, ".dylib")) {
        if (!rd_suffix(rel_full, ".dylib")) return false;
        kind = AB_DYLIB;
        rel_path = rel_full;
        exe_name = rb_leaf(rel_full);
    } else {
        return false;
    }
    if (!rel_path || !exe_name) return false;
    const char *dst_dir = (kind == AB_DYLIB) ? NULL : rg_fmt(g, "%s/%s", app_dir, rel_path);
    const char *exe_dst = rg_fmt(g, "%s/%s", app_dir, rel_full);
    const char *plist_dst = (kind == AB_DYLIB) ? NULL : rg_fmt(g, "%s/Info.plist", dst_dir);
    if (!exe_dst || (kind != AB_DYLIB && (!dst_dir || !plist_dst))) return false;
    *out = (RgNested){
        .lt = sub, .kind = kind, .rel_path = rel_path, .exe_name = exe_name,
        .exe_rel = rel_full, .dst_dir = dst_dir, .exe_dst = exe_dst,
        .plist_dst = plist_dst, .depth = rg_slash_count(rel_path),
    };
    return true;
}

static bool rg_write_bundle_plist(RgGraph *g, const RgLinkTarget *lt, AbKind kind,
                                  const char *exe_name, const char *bundle_leaf,
                                  const char *plist_dst) {
    const char *plist_src = lt->info_plist ? lt->info_plist
                          : (kind == AB_APP ? g->o.info_plist : NULL);
    if (plist_src) {
        uint8_t *pb = NULL;
        size_t psz = 0;
        if (!va_read_file_malloc(plist_src, &pb, &psz)) {
            rg_set_error(g, "cannot read Info.plist %s", plist_src);
            return false;
        }
        AcBuffer bin = {0};
        AcError aerr = {0};
        bool ok = ac_plist_compile(pb, psz, AC_INPUT_AUTO, &bin, &aerr);
        free(pb);
        if (!ok) {
            rg_set_error(g, "invalid Info.plist %s:%u:%u: %s", plist_src,
                         aerr.line ? (unsigned)aerr.line : 1u,
                         aerr.column ? (unsigned)aerr.column : 1u, aerr.message);
            return false;
        }
        ok = rg_write_file(plist_dst, (const char *)bin.data, bin.size);
        ac_buffer_free(&bin);
        if (!ok) { rg_set_error(g, "cannot write %s", plist_dst); return false; }
        return true;
    }
    if (access(plist_dst, F_OK) == 0) return true;
    const char *plat = rg_link_platform(g, lt);
    bool is_sim = strstr(plat, "simulator") != NULL;
    const char *minos = lt->minos ? lt->minos : g->o.minimum_os;
    AbTarget tgt = {
        .kind = kind, .path = kind == AB_APP ? "" : bundle_leaf,
        .executable = exe_name,
        .identifier = lt->identifier ? lt->identifier : lt->name,
    };
    AbOptions abo = {
        .name = bundle_leaf, .targets = &tgt, .target_count = 1,
        .simulator = is_sim, .minimum_os = minos,
    };
    CsBytes gen = {0};
    AbStatus abs = ab_info_plist(&abo, &tgt, &gen);
    if (abs != AB_OK) {
        rg_set_error(g, "cannot generate Info.plist for %s: %s",
                     bundle_leaf, ab_status_string(abs));
        return false;
    }
    AcBuffer bin = {0};
    AcError aerr = {0};
    bool ok = ac_plist_compile(gen.data, gen.size, AC_INPUT_AUTO, &bin, &aerr);
    free((void *)gen.data);
    if (!ok || !rg_write_file(plist_dst, (const char *)bin.data, bin.size)) {
        ac_buffer_free(&bin);
        rg_set_error(g, "cannot write generated Info.plist for %s: %s",
                     bundle_leaf, aerr.message);
        return false;
    }
    ac_buffer_free(&bin);
    return true;
}

static bool rg_collect_extra_sign_items(RgGraph *g, const char *app_dir, const char *rel_dir,
                                        const RgNested *known, size_t known_count,
                                        RgNested **extras, size_t *extra_count, size_t *extra_cap,
                                        unsigned depth) {
    if (depth > 16) return true;
    const char *full_dir = rel_dir[0] ? rg_fmt(g, "%s/%s", app_dir, rel_dir) : app_dir;
    if (!full_dir) return false;
    DIR *dp = opendir(full_dir);
    if (!dp) return true;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(dp)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        const char *crel = rel_dir[0] ? rg_fmt(g, "%s/%s", rel_dir, ent->d_name)
                                      : rg_strdup(g, ent->d_name);
        const char *cfull = rg_fmt(g, "%s/%s", app_dir, crel);
        if (!crel || !cfull) { ok = false; break; }
        struct stat st;
        if (lstat(cfull, &st)) continue;
        bool is_appex = S_ISDIR(st.st_mode) && rd_suffix(ent->d_name, ".appex");
        bool is_fw = S_ISDIR(st.st_mode) && rd_suffix(ent->d_name, ".framework");
        bool is_dylib = S_ISREG(st.st_mode) && rd_suffix(ent->d_name, ".dylib");
        if (is_appex || is_fw) {
            if (!rg_collect_extra_sign_items(g, app_dir, crel, known, known_count,
                                             extras, extra_count, extra_cap, depth + 1)) {
                ok = false;
                break;
            }
        } else if (S_ISDIR(st.st_mode) &&
                   (!strcmp(ent->d_name, "Frameworks") || !strcmp(ent->d_name, "PlugIns"))) {
            if (!rg_collect_extra_sign_items(g, app_dir, crel, known, known_count,
                                             extras, extra_count, extra_cap, depth + 1)) {
                ok = false;
                break;
            }
            continue;
        }
        if (!is_appex && !is_fw && !is_dylib) continue;
        bool dup = false;
        for (size_t i = 0; i < known_count; ++i)
            if (!strcmp(known[i].rel_path, crel)) { dup = true; break; }
        for (size_t i = 0; !dup && i < *extra_count; ++i)
            if (!strcmp((*extras)[i].rel_path, crel)) { dup = true; break; }
        if (dup) continue;
        if (is_dylib) {
            uint32_t ft = 0;
            if (!rg_macho_filetype(cfull, &ft) || ft != MH_DYLIB) continue;
        } else {
            char stem[PATH_MAX];
            size_t slen = strlen(ent->d_name) - (is_appex ? 6 : 10);
            if (slen >= sizeof(stem)) continue;
            memcpy(stem, ent->d_name, slen);
            stem[slen] = 0;
            const char *cand = rg_fmt(g, "%s/%s", cfull, stem);
            uint32_t ft = 0;
            uint32_t want = is_appex ? MH_EXECUTE : MH_DYLIB;
            if (!cand || !rg_macho_filetype(cand, &ft) || ft != want) continue;
        }
        if (*extra_count == *extra_cap) {
            size_t ncap = *extra_cap ? *extra_cap * 2 : 8;
            RgNested *n = realloc(*extras, ncap * sizeof(*n));
            if (!n) { ok = false; break; }
            *extras = n;
            *extra_cap = ncap;
        }
        (*extras)[(*extra_count)++] = (RgNested){
            .lt = NULL,
            .kind = is_appex ? AB_EXTENSION : is_fw ? AB_FRAMEWORK : AB_DYLIB,
            .rel_path = crel,
            .dst_dir = is_dylib ? NULL : cfull,
            .exe_dst = cfull,
            .depth = rg_slash_count(crel),
        };
    }
    closedir(dp);
    return ok;
}

static bool rg_wait_tool(const char *const *argv, size_t argc, const char *err_log,
                         unsigned timeout_sec, int *rc_out) {
    pid_t pid = -1;
    if (!rg_spawn_bg(argv, argc, "/dev/null", err_log, &pid)) return false;
    double deadline = rb_now() + (double)timeout_sec * 1000.0;
    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) return false;
        if (rb_now() >= deadline) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            if (rc_out) *rc_out = -1;
            return false;
        }
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, NULL);
    }
    int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (rc_out) *rc_out = rc;
    return rc == 0;
}

static bool rg_package_xml_escape(const char *s, char *out, size_t cap) {
    size_t o = 0;
    for (const char *p = s; *p; ++p) {
        const char *rep = NULL;
        if (*p == '&') rep = "&amp;";
        else if (*p == '<') rep = "&lt;";
        else if (*p == '>') rep = "&gt;";
        if (rep) {
            size_t rl = strlen(rep);
            if (o + rl + 1 > cap) return false;
            memcpy(out + o, rep, rl);
            o += rl;
        } else {
            if (o + 2 > cap) return false;
            out[o++] = *p;
        }
    }
    if (o >= cap) return false;
    out[o] = 0;
    return true;
}

static bool rg_need_packaging(const RgGraph *g) {
    if (!g->o.enable_link || !g->link_count) return false;
    if (g->o.provisioning_profile || g->o.emit_dsym || g->o.archive_path ||
        g->o.ipa_path || g->o.sign_identity || g->o.sign_p12 ||
        g->o.sign_cert || g->o.sign_key || g->o.app_bundle_path || g->o.info_plist)
        return true;
    for (size_t i = 0; i < g->link_count; ++i) {
        const RgLinkTarget *lt = &g->links[i];
        if (!lt->dylib && (lt->info_plist || lt->app_bundle || lt->emit_dsym ||
            (g->res_count > 0 && strstr(lt->resolved_output, ".app/"))))
            return true;
    }
    return false;
}

static RgLinkTarget *rg_primary_link(RgGraph *g) {
    RgLinkTarget *lt = NULL;
    for (size_t i = 0; i < g->link_count; ++i) {
        RgLinkTarget *cand = &g->links[i];
        if (cand->dylib) continue;
        const char *p = cand->resolved_output;
        if (p && (strstr(p, ".appex/") || strstr(p, ".framework/"))) continue;
        if (cand->app_bundle) return cand;
        const char *da = p ? strstr(p, ".app/") : NULL;
        if (da && !strchr(da + 5, '/')) return cand;
        if (!lt) lt = cand;
    }
    return lt;
}

static const char *rg_resolve_app_dir(RgGraph *g, const RgLinkTarget *lt, const char **exe_name_out) {
    const char *app_dir = NULL;
    const char *exe_name = rb_leaf(lt->resolved_output);
    const char *dot_app = strstr(lt->resolved_output, ".app/");
    if (g->o.app_bundle_path && g->o.app_bundle_path[0]) {
        app_dir = g->o.app_bundle_path;
    } else if (lt->app_bundle && lt->app_bundle[0]) {
        app_dir = lt->app_bundle[0] == '/' ? lt->app_bundle
                : rg_fmt(g, "%s/%s", g->o.output_dir, lt->app_bundle);
    } else if (dot_app) {
        app_dir = rg_fmt(g, "%.*s.app", (int)(dot_app - lt->resolved_output), lt->resolved_output);
        exe_name = dot_app + 5;
    } else {
        app_dir = rg_fmt(g, "%s/pkg/%s.app", g->o.output_dir, exe_name);
    }
    if (exe_name_out) *exe_name_out = exe_name;
    return app_dir;
}

static bool rg_compute_fast_key(RgGraph *g) {
    g->have_fast_key = false;
    uint8_t graph_gen[32];
    if (!fs_gen_path(g->o.graph_path, graph_gen)) return false;
    BCDigest k = bc_sha256("graph-fast-v1", 13);
    BCDigest pair[2] = {k, {0}};
    memcpy(pair[1].bytes, graph_gen, 32);
    k = bc_sha256(pair, sizeof(pair));
    char stamp[192];
    if (g->o.compiler && rb_stat_stamp(g->o.compiler, stamp)) { rb_mix(&k, g->o.compiler); rb_mix(&k, stamp); }
    if (g->resolved_linker && rb_stat_stamp(g->resolved_linker, stamp)) { rb_mix(&k, g->resolved_linker); rb_mix(&k, stamp); }
    if (g->o.sdk_image && rb_stat_stamp(g->o.sdk_image, stamp)) { rb_mix(&k, g->o.sdk_image); rb_mix(&k, stamp); }
    rb_mix(&k, g->o.sdk ? g->o.sdk : "");
    rb_mix(&k, g->o.sdk_version ? g->o.sdk_version : "");
    rb_mix(&k, g->o.minimum_os ? g->o.minimum_os : "");
    rb_mix(&k, g->o.release ? "rel1" : "rel0");
    rb_mix(&k, g->o.dynamic_deps ? "dyn1" : "dyn0");
    rb_mix(&k, g->o.emit_dsym ? "dsym1" : "dsym0");
    rb_mix(&k, g->o.sign_identity ? g->o.sign_identity : "");
    rb_mix(&k, g->o.archive_path ? g->o.archive_path : "");
    rb_mix(&k, g->o.ipa_path ? g->o.ipa_path : "");
    const char *opt_paths[3] = {g->o.info_plist, g->o.entitlements, g->o.provisioning_profile};
    for (size_t i = 0; i < 3; ++i) {
        if (!opt_paths[i]) continue;
        uint8_t pg[32];
        if (!fs_gen_path(opt_paths[i], pg)) return false;
        pair[0] = k; memcpy(pair[1].bytes, pg, 32);
        k = bc_sha256(pair, sizeof(pair));
    }
    RgStrs seen = {0};
    for (size_t i = 0; i < g->sw_count; ++i) {
        if (g->sw_targets[i].dirs.count > 0) {
            for (size_t j = 0; j < g->sw_targets[i].dirs.count; ++j) {
                const char *dir = g->sw_targets[i].dirs.items[j];
                size_t before = seen.count;
                if (!rg_push_str_uniq(g, &seen, dir)) return false;
                if (seen.count == before) continue;
                uint8_t dg[32];
                if (!fs_gen_source(dir, dg)) return false;
                pair[0] = k; memcpy(pair[1].bytes, dg, 32);
                k = bc_sha256(pair, sizeof(pair));
            }
        } else {
            for (size_t j = 0; j < g->sw_targets[i].files.count; ++j) {
                const char *fp = g->sw_targets[i].files.items[j];
                uint8_t fg[32];
                if (!fs_gen_path(fp, fg)) return false;
                pair[0] = k; memcpy(pair[1].bytes, fg, 32);
                k = bc_sha256(pair, sizeof(pair));
            }
        }
    }
    for (size_t i = 0; i < g->c_count; ++i) {
        if (g->c_targets[i].skip_compile) continue;
        if (g->c_targets[i].src_root) {
            const char *dir = g->c_targets[i].src_root;
            size_t before = seen.count;
            if (!rg_push_str_uniq(g, &seen, dir)) return false;
            if (seen.count > before) {
                uint8_t dg[32];
                if (!fs_gen_source(dir, dg)) return false;
                pair[0] = k; memcpy(pair[1].bytes, dg, 32);
                k = bc_sha256(pair, sizeof(pair));
            }
        } else {
            for (size_t j = 0; j < g->c_targets[i].files.count; ++j) {
                const char *fp = g->c_targets[i].files.items[j];
                uint8_t fg[32];
                if (!fs_gen_path(fp, fg)) return false;
                pair[0] = k; memcpy(pair[1].bytes, fg, 32);
                k = bc_sha256(pair, sizeof(pair));
            }
        }
    }
    for (size_t i = 0; i < g->res_count; ++i) {
        if (!g->resources[i].src) continue;
        uint8_t rg_d[32];
        if (!fs_gen_path(g->resources[i].src, rg_d)) return false;
        pair[0] = k; memcpy(pair[1].bytes, rg_d, 32);
        k = bc_sha256(pair, sizeof(pair));
    }
    g->fast_key = k;
    g->have_fast_key = true;
    return true;
}

static bool rg_package_release(RgGraph *g) {
    double t0 = rb_now();
    /* Pick the primary app link target: prefer explicit app_bundle or a direct <App>.app/<Exe>
     * executable, never a nested .appex/.framework bundle that happens to live under .app/. */
    RgLinkTarget *lt = rg_primary_link(g);
    if (!lt) {
        rg_set_error(g, "release packaging requires a non-dylib application link target");
        return false;
    }

    const char *pkg_log = rg_fmt(g, "%s/pkg/logs", g->o.output_dir);
    if (!pkg_log || !rg_mkdir_p(pkg_log)) {
        rg_set_error(g, "cannot create packaging log directory");
        return false;
    }

    const char *exe_name = NULL;
    const char *dot_app = strstr(lt->resolved_output, ".app/");
    const char *final_app_dir = rg_resolve_app_dir(g, lt, &exe_name);
    if (!final_app_dir || !rd_suffix(rb_leaf(final_app_dir), ".app")) {
        rg_set_error(g, "app bundle path must end in .app: %s", final_app_dir ? final_app_dir : "(null)");
        return false;
    }
    if (!rg_parent_dir_mkdir(final_app_dir)) {
        rg_set_error(g, "cannot create parent directory for %s", final_app_dir);
        return false;
    }
    const char *app_leaf = rb_leaf(final_app_dir);
    const char *final_parent = rg_fmt(g, "%s", final_app_dir);
    char *slash = final_parent ? strrchr((char *)final_parent, '/') : NULL;
    if (slash) *slash = '\0'; else final_parent = ".";
    char *stage_tmpl = rg_fmt(g, "%s/.%s.stage.XXXXXX", final_parent, app_leaf);
    if (!stage_tmpl || !mkdtemp(stage_tmpl)) {
        rg_set_error(g, "cannot create staging bundle next to %s", final_app_dir);
        return false;
    }
    const char *app_dir = stage_tmpl;
    const char *exe_dst = rg_fmt(g, "%s/%s", app_dir, exe_name);
    if (!exe_dst) { rb_remove(app_dir); return false; }

    /* Compute skeleton key over Info.plist, resources, provisioning profile, and RapidDeps.dylib. */
    bool skel_ready = false, skel_hit = false;
    char skel_app[PATH_MAX], skel_gen[PATH_MAX];
    if (g->cache_dir && !g->o.cold) {
        BCDigest sk = bc_sha256("rg-skel-v1", 10);
        rb_mix(&sk, app_leaf);
        rb_mix(&sk, lt->minos ? lt->minos : (g->o.minimum_os ? g->o.minimum_os : ""));
        if (lt->info_plist) rb_hash_file_digest(lt->info_plist, &sk);
        else if (g->o.info_plist) rb_hash_file_digest(g->o.info_plist, &sk);
        if (g->o.provisioning_profile) rb_hash_file_digest(g->o.provisioning_profile, &sk);
        if (lt->rapid_deps_dylib) rb_hash_file_digest(lt->rapid_deps_dylib, &sk);
        bool ok_gen = true;
        for (size_t i = 0; i < g->res_count; ++i) {
            if (!g->resources[i].src) continue;
            uint8_t rg_d[32];
            if (fs_gen_path(g->resources[i].src, rg_d)) {
                BCDigest sp[2] = {sk, {0}}; memcpy(sp[1].bytes, rg_d, 32);
                sk = bc_sha256(sp, sizeof(sp));
            } else {
                ok_gen = false;
                break;
            }
            if (g->resources[i].dest) rb_mix(&sk, g->resources[i].dest);
        }
        if (ok_gen && g->link_count == 1) {
            skel_ready = rb_skel_lookup(g->cache_dir, "rg", sk.bytes, skel_app, skel_gen, &skel_hit);
            if (skel_hit) {
                rmdir(app_dir);
                if (fs_clone_tree(skel_app, app_dir)) {
                    g->skeleton_hit = true;
                } else {
                    skel_hit = false;
                    rg_mkdir_p(app_dir);
                }
            }
        }
    }

    if (!rg_copy_file(lt->resolved_output, exe_dst, 0755)) {
        rb_remove(app_dir);
        rg_set_error(g, "cannot copy executable into %s", exe_dst);
        return false;
    }

    /* Info.plist: explicit -> existing -> generated via ab_info_plist, stored as binary plist. */
    const char *plist_dst = rg_fmt(g, "%s/Info.plist", app_dir);
    if (!skel_hit) {
        if (!plist_dst || !rg_write_bundle_plist(g, lt, AB_APP, exe_name, app_leaf, plist_dst)) {
            rb_remove(app_dir);
            return false;
        }
    }

    /* PkgInfo. */
    const char *pkginfo_dst = rg_fmt(g, "%s/PkgInfo", app_dir);
    if (!skel_hit && pkginfo_dst && access(pkginfo_dst, F_OK) != 0) {
        if (!rg_write_file(pkginfo_dst, "APPL????", 8)) {
            rb_remove(app_dir);
            rg_set_error(g, "cannot write %s", pkginfo_dst);
            return false;
        }
    }

    /* Copy staged Track-2 resource outputs into .app. */
    if (!skel_hit && g->res_stage_dir && g->res_count > 0) {
        struct stat st;
        if (!stat(g->res_stage_dir, &st) && S_ISDIR(st.st_mode)) {
            if (!rg_copy_tree(g->res_stage_dir, app_dir, NULL, 0)) {
                rb_remove(app_dir);
                rg_set_error(g, "cannot copy compiled resources from %s into %s",
                             g->res_stage_dir, app_dir);
                return false;
            }
        }
    }

    /* Embed RapidDeps.dylib when --dynamic-deps built one. */
    RgLinkTarget rd_synthetic = {0};
    size_t extra_rd = lt->rapid_deps_dylib ? 1 : 0;

    /* Assemble nested .appex (PlugIns), .framework and .dylib (Frameworks) link targets. */
    const char *lt_app_prefix = dot_app ? lt->resolved_output : NULL;
    size_t lt_app_prefix_len = dot_app ? (size_t)(dot_app - lt->resolved_output) + 5 : 0;
    size_t max_nested = (g->link_count > 1 ? g->link_count - 1 : 0) + extra_rd;
    RgNested *nested = max_nested ? calloc(max_nested, sizeof(*nested)) : NULL;
    size_t nested_count = 0;
    if (max_nested && !nested) {
        rb_remove(app_dir);
        rg_set_error(g, "out of memory assembling nested targets");
        return false;
    }
    if (lt->rapid_deps_dylib) {
        const char *rd_rel = "Frameworks/RapidDeps.dylib";
        const char *rd_dst = rg_fmt(g, "%s/%s", app_dir, rd_rel);
        if (!rd_dst || !rg_parent_dir_mkdir(rd_dst)) {
            free(nested);
            rb_remove(app_dir);
            rg_set_error(g, "cannot create Frameworks directory for RapidDeps.dylib");
            return false;
        }
        if (!skel_hit || access(rd_dst, F_OK) != 0) {
            if (!fs_clone_tree(lt->rapid_deps_dylib, rd_dst) &&
                !rg_copy_file(lt->rapid_deps_dylib, rd_dst, 0755)) {
                free(nested);
                rb_remove(app_dir);
                rg_set_error(g, "cannot embed RapidDeps.dylib into %s", rd_dst);
                return false;
            }
        }
        chmod(rd_dst, 0755);
        rd_synthetic = (RgLinkTarget){
            .name = "RapidDeps", .identifier = "RapidDeps", .dylib = true, .sign = lt->sign,
            .resolved_output = lt->rapid_deps_dylib,
        };
        nested[nested_count++] = (RgNested){
            .lt = &rd_synthetic, .kind = AB_DYLIB,
            .rel_path = rd_rel, .exe_rel = rd_rel, .exe_name = "RapidDeps.dylib",
            .exe_dst = rd_dst, .depth = 1,
        };
    }
    for (size_t i = 0; i < g->link_count; ++i) {
        const RgLinkTarget *sub = &g->links[i];
        if (sub == lt) continue;
        RgNested item = {0};
        if (!rg_classify_nested(g, sub, app_dir, lt_app_prefix, lt_app_prefix_len, &item))
            continue;
        for (size_t k = 0; k < nested_count; ++k) {
            if (!strcmp(nested[k].rel_path, item.rel_path)) {
                free(nested);
                rg_set_error(g, "duplicate nested bundle path: %s", item.rel_path);
                return false;
            }
        }
        if (item.dst_dir && !rg_mkdir_p(item.dst_dir)) {
            free(nested);
            rg_set_error(g, "cannot create nested bundle %s", item.dst_dir);
            return false;
        }
        if (!rg_same_realpath(sub->resolved_output, item.exe_dst)) {
            if (!rg_copy_file(sub->resolved_output, item.exe_dst, 0755)) {
                free(nested);
                rg_set_error(g, "cannot copy nested binary %s to %s",
                             sub->resolved_output, item.exe_dst);
                return false;
            }
        } else {
            chmod(item.exe_dst, 0755);
        }
        if (item.plist_dst) {
            if (!rg_write_bundle_plist(g, sub, item.kind, item.exe_name,
                                       rb_leaf(item.rel_path), item.plist_dst)) {
                free(nested);
                return false;
            }
        }
        printf("NESTED path=%s kind=%s\n", item.rel_path, rg_nested_kind_name(item.kind));
        fflush(stdout);
        nested[nested_count++] = item;
    }
    if (nested_count > 1) qsort(nested, nested_count, sizeof(*nested), rg_nested_cmp);

    /* Copy embedded.mobileprovision if --provisioning-profile was supplied. */
    if (g->o.provisioning_profile) {
        const char *mp_dst = rg_fmt(g, "%s/embedded.mobileprovision", app_dir);
        if (!mp_dst || !rg_copy_file(g->o.provisioning_profile, mp_dst, 0644)) {
            free(nested);
            rg_set_error(g, "cannot copy provisioning profile %s to %s",
                         g->o.provisioning_profile, mp_dst ? mp_dst : "?");
            return false;
        }
        printf("PROVISIONING path=%s\n", mp_dst);
        fflush(stdout);
    }

    /* Code signing:
     * - Default (no identity or "-") uses pure-C23 in-memory inside-out ad-hoc signing.
     * - Direct publisher credentials (--sign-p12, --sign-cert/--sign-key, or a .p12/.pfx
     *   path passed to --sign-identity) use pure-C23 in-memory inside-out CMS/PKCS#7
     *   signing via linker/codesign.c (ab_build) with zero /usr/bin/codesign subprocess.
     * - Keychain-only labels passed to --sign-identity retain the /usr/bin/codesign
     *   fallback because private keys in protected keychains cannot be exported directly. */
    const char *ent = lt->entitlements ? lt->entitlements : g->o.entitlements;
    const char *p12_path = g->o.sign_p12;
    bool id_is_p12 = false;
    if (!p12_path && g->o.sign_identity && g->o.sign_identity[0] &&
        strcmp(g->o.sign_identity, "-") != 0) {
        struct stat st;
        size_t idlen = strlen(g->o.sign_identity);
        bool ext = (idlen > 4 && (!strcasecmp(g->o.sign_identity + idlen - 4, ".p12") ||
                                  !strcasecmp(g->o.sign_identity + idlen - 4, ".pfx")));
        if (ext && stat(g->o.sign_identity, &st) == 0 && S_ISREG(st.st_mode)) {
            p12_path = g->o.sign_identity;
            id_is_p12 = true;
        }
    }
    bool use_cms_p12 = p12_path && p12_path[0];
    bool use_cms_der = (g->o.sign_cert && g->o.sign_cert[0]) || (g->o.sign_key && g->o.sign_key[0]);
    if (use_cms_p12 && use_cms_der) {
        free(nested);
        rg_set_error(g, "specify either --sign-p12 or --sign-cert/--sign-key, not both");
        return false;
    }
    if (use_cms_der && (!(g->o.sign_cert && g->o.sign_cert[0]) ||
                        !(g->o.sign_key && g->o.sign_key[0]))) {
        free(nested);
        rg_set_error(g, "--sign-cert and --sign-key must be supplied together");
        return false;
    }
    bool use_cms = use_cms_p12 || use_cms_der;
    bool non_adhoc = use_cms || (g->o.sign_identity && g->o.sign_identity[0] &&
                                 strcmp(g->o.sign_identity, "-") != 0);
    if (non_adhoc && !use_cms) {
        RgNested *extras = NULL;
        size_t extra_count = 0, extra_cap = 0;
        if (!rg_collect_extra_sign_items(g, app_dir, "", nested, nested_count,
                                         &extras, &extra_count, &extra_cap, 0)) {
            free(extras);
            free(nested);
            rg_set_error(g, "cannot scan nested bundles for signing");
            return false;
        }
        size_t total_nested = nested_count + extra_count;
        RgNested *sign_list = total_nested ? calloc(total_nested, sizeof(*sign_list)) : NULL;
        if (total_nested && !sign_list) {
            free(extras);
            free(nested);
            rg_set_error(g, "out of memory sorting nested sign targets");
            return false;
        }
        if (nested_count) memcpy(sign_list, nested, nested_count * sizeof(*sign_list));
        if (extra_count) memcpy(sign_list + nested_count, extras, extra_count * sizeof(*sign_list));
        free(extras);
        if (total_nested > 1) qsort(sign_list, total_nested, sizeof(*sign_list), rg_nested_cmp);

        for (size_t i = 0; i < total_nested; ++i) {
            const RgNested *n = &sign_list[i];
            const char *sign_path = n->dst_dir ? n->dst_dir : n->exe_dst;
            const char *nent = (n->lt && n->kind == AB_EXTENSION) ? n->lt->entitlements : NULL;
            RgStrs args = {0};
            bool ok = rg_push_str(g, &args, "/usr/bin/codesign") &&
                      rg_push_str(g, &args, "--force") &&
                      rg_push_str(g, &args, "--sign") &&
                      rg_push_str(g, &args, g->o.sign_identity) &&
                      rg_push_str(g, &args, "--timestamp=none");
            if (ok && nent)
                ok = rg_push_str(g, &args, "--entitlements") && rg_push_str(g, &args, nent);
            ok = ok && rg_push_str(g, &args, sign_path);
            const char *slog = rg_fmt(g, "%s/codesign.nested.%zu.err", pkg_log, i);
            int rc = 0;
            if (!ok || !slog || !rg_wait_tool(args.items, args.count, slog, g->o.timeout_sec, &rc)) {
                char snip[384];
                if (slog) rg_read_snippet(slog, snip, sizeof(snip));
                else snip[0] = 0;
                free(sign_list);
                free(nested);
                rg_set_error(g, "codesign nested %s failed (identity=%s, rc=%d): %s",
                             n->rel_path, g->o.sign_identity, rc, snip);
                return false;
            }
            printf("SIGN nested=%s kind=%s identity=%s method=codesign\n",
                   n->rel_path, rg_nested_kind_name(n->kind), g->o.sign_identity);
            fflush(stdout);
        }
        free(sign_list);

        RgStrs args = {0};
        bool ok = rg_push_str(g, &args, "/usr/bin/codesign") &&
                  rg_push_str(g, &args, "--force") &&
                  rg_push_str(g, &args, "--sign") &&
                  rg_push_str(g, &args, g->o.sign_identity) &&
                  rg_push_str(g, &args, "--timestamp=none");
        if (ok && ent)
            ok = rg_push_str(g, &args, "--entitlements") && rg_push_str(g, &args, ent);
        ok = ok && rg_push_str(g, &args, app_dir);
        const char *slog = rg_fmt(g, "%s/codesign.err", pkg_log);
        int rc = 0;
        if (!ok || !slog || !rg_wait_tool(args.items, args.count, slog, g->o.timeout_sec, &rc)) {
            char snip[384];
            if (slog) rg_read_snippet(slog, snip, sizeof(snip));
            else snip[0] = 0;
            free(nested);
            rg_set_error(g, "codesign failed (identity=%s, rc=%d): %s",
                         g->o.sign_identity, rc, snip);
            return false;
        }
        printf("SIGN app=%s identity=%s method=codesign\n", app_dir, g->o.sign_identity);
        fflush(stdout);
    } else if (lt->sign && rg_is_macho_exec(exe_dst)) {
        size_t max_targets = 1 + nested_count;
        AbTarget *targets = calloc(max_targets, sizeof(*targets));
        const char **write_paths = calloc(max_targets * 2, sizeof(*write_paths));
        bool *write_exec = calloc(max_targets * 2, sizeof(*write_exec));
        const RgNested **sign_nested = nested_count ? calloc(nested_count, sizeof(*sign_nested)) : NULL;
        uint8_t **alloc_bufs = calloc(max_targets * 3, sizeof(*alloc_bufs));
        size_t alloc_n = 0, target_n = 0, write_n = 0, sign_nested_n = 0;
        RgStrs skips = {0};
        RgAbList res = {0};
        if (!targets || !write_paths || !write_exec || (nested_count && !sign_nested) || !alloc_bufs) {
            free(targets); free(write_paths); free(write_exec); free(sign_nested); free(alloc_bufs);
            free(nested);
            rg_set_error(g, "out of memory preparing targets for ad-hoc signing");
            return false;
        }

        uint8_t *exe_buf = NULL, *pl_buf = NULL, *ent_buf = NULL;
        size_t exe_sz = 0, pl_sz = 0, ent_sz = 0;
        bool ok = va_read_file_malloc(exe_dst, &exe_buf, &exe_sz) &&
                  va_read_file_malloc(plist_dst, &pl_buf, &pl_sz) &&
                  (!ent || va_read_file_malloc(ent, &ent_buf, &ent_sz)) &&
                  rg_push_str(g, &skips, exe_name) &&
                  rg_push_str(g, &skips, "Info.plist") &&
                  rg_push_str(g, &skips, "PkgInfo") &&
                  rg_push_str(g, &skips, "_CodeSignature/CodeResources");
        if (exe_buf) alloc_bufs[alloc_n++] = exe_buf;
        if (pl_buf) alloc_bufs[alloc_n++] = pl_buf;
        if (ent_buf) alloc_bufs[alloc_n++] = ent_buf;
        if (ok) {
            targets[target_n++] = (AbTarget){
                .kind = AB_APP, .path = "", .executable = exe_name,
                .identifier = lt->identifier ? lt->identifier : lt->name,
                .binary = {exe_buf, exe_sz},
                .info_plist = {pl_buf, pl_sz},
                .entitlements_xml = {ent_buf, ent_sz},
            };
            write_paths[write_n] = exe_name; write_exec[write_n++] = true;
            write_paths[write_n] = "_CodeSignature/CodeResources"; write_exec[write_n++] = false;
        }

        for (size_t i = 0; ok && i < nested_count; ++i) {
            const RgNested *n = &nested[i];
            if (!n->lt->sign) continue;
            uint32_t ft = 0;
            uint32_t want = (n->kind == AB_DYLIB || n->kind == AB_FRAMEWORK) ? MH_DYLIB : MH_EXECUTE;
            if (!rg_macho_filetype(n->exe_dst, &ft) || ft != want) continue;
            uint8_t *nb = NULL, *np = NULL, *ne = NULL;
            size_t nbs = 0, nps = 0, nes = 0;
            ok = va_read_file_malloc(n->exe_dst, &nb, &nbs);
            if (nb) alloc_bufs[alloc_n++] = nb;
            if (ok && n->plist_dst) {
                ok = va_read_file_malloc(n->plist_dst, &np, &nps);
                if (np) alloc_bufs[alloc_n++] = np;
            }
            const char *nent = (n->kind == AB_EXTENSION) ? n->lt->entitlements : NULL;
            if (ok && nent) {
                ok = va_read_file_malloc(nent, &ne, &nes);
                if (ne) alloc_bufs[alloc_n++] = ne;
            }
            if (!ok) break;
            if (n->kind == AB_DYLIB) {
                ok = rg_push_str(g, &skips, n->exe_rel);
                write_paths[write_n] = n->exe_rel; write_exec[write_n++] = true;
            } else {
                const char *pl_rel = rg_fmt(g, "%s/Info.plist", n->rel_path);
                const char *seal_rel = rg_fmt(g, "%s/_CodeSignature/CodeResources", n->rel_path);
                ok = pl_rel && seal_rel &&
                     rg_push_str(g, &skips, n->exe_rel) &&
                     rg_push_str(g, &skips, pl_rel) &&
                     rg_push_str(g, &skips, seal_rel);
                if (ok) {
                    write_paths[write_n] = n->exe_rel; write_exec[write_n++] = true;
                    write_paths[write_n] = seal_rel; write_exec[write_n++] = false;
                }
            }
            if (!ok) break;
            targets[target_n++] = (AbTarget){
                .kind = n->kind,
                .path = n->rel_path,
                .executable = n->kind == AB_DYLIB ? NULL : n->exe_name,
                .identifier = n->lt->identifier ? n->lt->identifier : n->lt->name,
                .binary = {nb, nbs},
                .info_plist = {np, nps},
                .entitlements_xml = {ne, nes},
            };
            sign_nested[sign_nested_n++] = n;
        }
        if (ok) ok = rg_collect_bundle_files(app_dir, "", &res, &skips, 0);
        if (!ok) {
            for (size_t i = 0; i < alloc_n; ++i) free(alloc_bufs[i]);
            free(alloc_bufs); free(targets); free(write_paths); free(write_exec);
            free(sign_nested); free(nested);
            rg_ab_free_list(&res);
            rg_set_error(g, "cannot prepare bundle files for ad-hoc signing");
            return false;
        }
        const char *plat = rg_link_platform(g, lt);
        uint8_t *cms_p12 = NULL, *cms_cert = NULL, *cms_key = NULL;
        size_t cms_p12_sz = 0, cms_cert_sz = 0, cms_key_sz = 0;
        CsBytes *cms_chain = NULL;
        size_t cms_chain_n = 0;
        CsSigner cms_signer = {0};
        const CsSigner *signer_ptr = NULL;
        if (use_cms) {
            bool cok = true;
            if (use_cms_p12) {
                cok = va_read_file_malloc(p12_path, &cms_p12, &cms_p12_sz);
                const char *pw = g->o.sign_p12_password ? g->o.sign_p12_password
                                                        : getenv("RAPIDC_SIGN_P12_PASSWORD");
                cms_signer.p12 = (CsBytes){cms_p12, cms_p12_sz};
                cms_signer.p12_password = pw ? pw : "";
            } else {
                cok = va_read_file_malloc(g->o.sign_cert, &cms_cert, &cms_cert_sz) &&
                      va_read_file_malloc(g->o.sign_key, &cms_key, &cms_key_sz);
                cms_signer.cert_der = (CsBytes){cms_cert, cms_cert_sz};
                cms_signer.key_der = (CsBytes){cms_key, cms_key_sz};
            }
            if (cok && g->o.sign_chains.count) {
                cms_chain = calloc(g->o.sign_chains.count, sizeof(*cms_chain));
                if (!cms_chain) cok = false;
                for (size_t i = 0; cok && i < g->o.sign_chains.count; ++i) {
                    uint8_t *cb = NULL;
                    size_t cbs = 0;
                    if (!va_read_file_malloc(g->o.sign_chains.items[i], &cb, &cbs)) {
                        cok = false;
                        break;
                    }
                    cms_chain[cms_chain_n++] = (CsBytes){cb, cbs};
                }
                cms_signer.chain_der = cms_chain;
                cms_signer.chain_count = cms_chain_n;
            }
            if (!cok) {
                free(cms_p12); free(cms_cert); free(cms_key);
                for (size_t i = 0; i < cms_chain_n; ++i) free((void *)cms_chain[i].data);
                free(cms_chain);
                for (size_t i = 0; i < alloc_n; ++i) free(alloc_bufs[i]);
                free(alloc_bufs); free(targets); free(write_paths); free(write_exec);
                free(sign_nested); free(nested);
                rg_ab_free_list(&res);
                rg_set_error(g, "cannot load CMS signing credentials");
                return false;
            }
            signer_ptr = &cms_signer;
        }
        AbOptions abo = {
            .name = app_leaf, .targets = targets, .target_count = target_n,
            .resources = res.items, .resource_count = res.count,
            .page_size = lt->sign_page,
            .simulator = strstr(plat, "simulator") != NULL,
            .minimum_os = lt->minos ? lt->minos : g->o.minimum_os,
            .signer = signer_ptr,
        };
        AbBundle bundle = {0};
        AbStatus abs = ab_build(&abo, &bundle);
        free(cms_p12); free(cms_cert); free(cms_key);
        for (size_t i = 0; i < cms_chain_n; ++i) free((void *)cms_chain[i].data);
        free(cms_chain);
        for (size_t i = 0; i < alloc_n; ++i) free(alloc_bufs[i]);
        free(alloc_bufs); free(targets);
        rg_ab_free_list(&res);
        if (abs != AB_OK) {
            free(write_paths); free(write_exec); free(sign_nested); free(nested);
            rg_set_error(g, "pure-C23 %s sign failed: %s",
                         use_cms ? "CMS" : "ad-hoc", ab_status_string(abs));
            return false;
        }
        for (size_t i = 0; i < bundle.count; ++i) {
            const AbFile *f = &bundle.files[i];
            int match = -1;
            for (size_t w = 0; w < write_n; ++w) {
                if (!strcmp(f->path, write_paths[w])) { match = (int)w; break; }
            }
            if (match < 0) continue;
            const char *out_p = rg_fmt(g, "%s/%s", app_dir, f->path);
            if (!out_p || !rg_parent_dir_mkdir(out_p) ||
                !rg_write_file(out_p, (const char *)f->data.data, f->data.size)) {
                ab_free(&bundle);
                free(write_paths); free(write_exec); free(sign_nested); free(nested);
                rg_set_error(g, "cannot write signed output %s", f->path);
                return false;
            }
            if (write_exec[match]) chmod(out_p, 0755);
        }
        ab_free(&bundle);
        const char *id_label = use_cms ? (id_is_p12 ? g->o.sign_identity : "cms") : "adhoc";
        for (size_t i = 0; i < sign_nested_n; ++i) {
            printf("SIGN nested=%s kind=%s identity=%s method=pure-c23\n",
                   sign_nested[i]->rel_path, rg_nested_kind_name(sign_nested[i]->kind), id_label);
            fflush(stdout);
        }
        free(write_paths); free(write_exec); free(sign_nested);
        printf("SIGN app=%s identity=%s method=pure-c23\n", app_dir, id_label);
        fflush(stdout);
    } else {
        printf("SIGN app=%s identity=adhoc method=skip\n", app_dir);
        fflush(stdout);
    }
    free(nested);

    /* Save reusable skeleton (before swap) and atomically publish stage -> final_app_dir. */
    if (skel_ready && !skel_hit)
        rb_skel_store(app_dir, skel_app, skel_gen, exe_name);
    {
        struct stat dst_st;
        bool dst_exists = (lstat(final_app_dir, &dst_st) == 0);
        if (!fs_swap_or_rename(app_dir, final_app_dir, dst_exists)) {
            rb_remove(app_dir);
            rg_set_error(g, "cannot atomically publish %s to %s: %s",
                         app_dir, final_app_dir, strerror(errno));
            return false;
        }
        if (dst_exists) rb_remove(app_dir);
    }
    app_dir = final_app_dir;
    exe_dst = rg_fmt(g, "%s/%s", app_dir, exe_name);
    plist_dst = rg_fmt(g, "%s/Info.plist", app_dir);

    /* Optional --dsym: try pure-C23 dsym_emit first, fall back to dsymutil. */
    const char *dsym_path = rg_fmt(g, "%s.dSYM", app_dir);
    bool have_dsym = false;
    if (g->o.emit_dsym || lt->emit_dsym) {
        if (!dsym_path) return false;
        rb_remove(dsym_path);
        DsStatus ds = dsym_emit(exe_dst, dsym_path);
        if (ds == DS_OK) {
            have_dsym = true;
            printf("DSYM path=%s method=dsym_emit\n", dsym_path);
            fflush(stdout);
        } else {
            const char *dlog = rg_fmt(g, "%s/dsymutil.err", pkg_log);
            const char *du_args[] = {"dsymutil", exe_dst, "-o", dsym_path};
            int rc = 0;
            if (!dlog || !rg_wait_tool(du_args, 4, dlog, g->o.timeout_sec, &rc) ||
                access(dsym_path, F_OK) != 0) {
                char snip[384];
                if (dlog) rg_read_snippet(dlog, snip, sizeof(snip));
                else snip[0] = 0;
                rg_set_error(g, "dsym generation failed (dsym_emit: %s; dsymutil rc=%d: %s)",
                             dsym_status_string(ds), rc, snip);
                return false;
            }
            have_dsym = true;
            printf("DSYM path=%s method=dsymutil (dsym_emit: %s)\n",
                   dsym_path, dsym_status_string(ds));
            fflush(stdout);
        }
    } else if (dsym_path && access(dsym_path, F_OK) == 0) {
        have_dsym = true;
    }

    /* Optional --archive <dir.xcarchive>. */
    if (g->o.archive_path) {
        const char *arch = g->o.archive_path;
        if (access(arch, F_OK) == 0 && rd_suffix(rb_leaf(arch), ".xcarchive")) rb_remove(arch);
        const char *arch_apps = rg_fmt(g, "%s/Products/Applications", arch);
        const char *arch_app = rg_fmt(g, "%s/%s", arch_apps, app_leaf);
        if (!arch_apps || !arch_app || !rg_mkdir_p(arch_apps) ||
            !rg_copy_tree(app_dir, arch_app, NULL, 0)) {
            rg_set_error(g, "cannot stage app into archive %s", arch);
            return false;
        }
        bool arch_dsym = false;
        if (have_dsym) {
            const char *arch_dsyms = rg_fmt(g, "%s/dSYMs", arch);
            const char *arch_dsym_dst = rg_fmt(g, "%s/%s.dSYM", arch_dsyms, app_leaf);
            if (!arch_dsyms || !arch_dsym_dst || !rg_mkdir_p(arch_dsyms) ||
                !rg_copy_tree(dsym_path, arch_dsym_dst, NULL, 0)) {
                rg_set_error(g, "cannot copy dSYM into archive %s", arch);
                return false;
            }
            arch_dsym = true;
        }
        uint8_t *pb = NULL;
        size_t psz = 0;
        char bid[256] = "", sver[128] = "1.0", bver[128] = "1";
        if (va_read_file_malloc(plist_dst, &pb, &psz)) {
            va_plist_get_string(pb, psz, "CFBundleIdentifier", bid, sizeof(bid));
            va_plist_get_string(pb, psz, "CFBundleShortVersionString", sver, sizeof(sver));
            va_plist_get_string(pb, psz, "CFBundleVersion", bver, sizeof(bver));
            free(pb);
        }
        if (!bid[0]) snprintf(bid, sizeof(bid), "%s", lt->identifier ? lt->identifier : lt->name);
        char e_leaf[512], e_bid[512], e_sver[256], e_bver[256], e_name[256], e_id[512];
        rg_package_xml_escape(app_leaf, e_leaf, sizeof(e_leaf));
        rg_package_xml_escape(bid, e_bid, sizeof(e_bid));
        rg_package_xml_escape(sver, e_sver, sizeof(e_sver));
        rg_package_xml_escape(bver, e_bver, sizeof(e_bver));
        rg_package_xml_escape(lt->name, e_name, sizeof(e_name));
        rg_package_xml_escape(use_cms ? (use_cms_p12 ? p12_path : "cms")
                                      : (non_adhoc ? g->o.sign_identity : "-"),
                              e_id, sizeof(e_id));
        time_t now_t = time(NULL);
        struct tm utc;
        gmtime_r(&now_t, &utc);
        char iso[32];
        strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &utc);
        const char *arch_plist = rg_fmt(
            g,
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
            "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\">\n<dict>\n"
            "\t<key>ApplicationProperties</key>\n\t<dict>\n"
            "\t\t<key>ApplicationPath</key>\n\t\t<string>Applications/%s</string>\n"
            "\t\t<key>CFBundleIdentifier</key>\n\t\t<string>%s</string>\n"
            "\t\t<key>CFBundleShortVersionString</key>\n\t\t<string>%s</string>\n"
            "\t\t<key>CFBundleVersion</key>\n\t\t<string>%s</string>\n"
            "\t\t<key>SigningIdentity</key>\n\t\t<string>%s</string>\n"
            "\t</dict>\n"
            "\t<key>ArchiveVersion</key>\n\t<integer>2</integer>\n"
            "\t<key>CreationDate</key>\n\t<date>%s</date>\n"
            "\t<key>Name</key>\n\t<string>%s</string>\n"
            "\t<key>SchemeName</key>\n\t<string>%s</string>\n"
            "</dict>\n</plist>\n",
            e_leaf, e_bid, e_sver, e_bver, e_id, iso, e_name, e_name);
        const char *arch_plist_path = rg_fmt(g, "%s/Info.plist", arch);
        if (!arch_plist || !arch_plist_path ||
            !rg_write_file(arch_plist_path, arch_plist, strlen(arch_plist))) {
            rg_set_error(g, "cannot write archive Info.plist %s", arch);
            return false;
        }
        printf("ARCHIVE path=%s app=%s dsym=%s\n", arch, app_leaf, arch_dsym ? "yes" : "no");
        fflush(stdout);
    }

    /* Optional --ipa <out.ipa> via pure-C23 ab_ipa(). */
    if (g->o.ipa_path) {
        RgAbList files = {0};
        if (!rg_collect_bundle_files(app_dir, "", &files, NULL, 0) ||
            !files.count) {
            rg_ab_free_list(&files);
            rg_set_error(g, "cannot enumerate app files for IPA packaging: %s", app_dir);
            return false;
        }
        AbBundle bundle = {.name = (char *)app_leaf, .files = files.items, .count = files.count};
        uint8_t *ipa_bytes = NULL;
        size_t ipa_sz = 0;
        size_t ipa_files = files.count;
        AbStatus abs = ab_ipa(&bundle, AB_DEFLATE, &ipa_bytes, &ipa_sz);
        if (abs != AB_OK) {
            rg_ab_free_list(&files);
            rg_set_error(g, "ab_ipa failed: %s", ab_status_string(abs));
            return false;
        }
        bool ok = rg_parent_dir_mkdir(g->o.ipa_path) &&
                  rg_write_file(g->o.ipa_path, (const char *)ipa_bytes, ipa_sz);
        free(ipa_bytes);
        rg_ab_free_list(&files);
        if (!ok) {
            rg_set_error(g, "cannot write IPA %s", g->o.ipa_path);
            return false;
        }
        printf("IPA path=%s bytes=%zu files=%zu method=ab_ipa\n",
               g->o.ipa_path, ipa_sz, ipa_files);
        fflush(stdout);
    }

    g->package_ms = rb_now() - t0;
    return true;
}

/* Pure-C23 pre-flight validator: --validate-app <path.app> [--deep] */
static const char *va_platform_name(uint32_t plat) {
    switch (plat) {
        case 1: return "PLATFORM_MACOS";
        case 2: return "PLATFORM_IOS";
        case 3: return "PLATFORM_TVOS";
        case 4: return "PLATFORM_WATCHOS";
        case 5: return "PLATFORM_BRIDGEOS";
        case 6: return "PLATFORM_MACCATALYST";
        case 7: return "PLATFORM_IOSSIMULATOR";
        case 8: return "PLATFORM_TVOSSIMULATOR";
        case 9: return "PLATFORM_WATCHOSSIMULATOR";
        case 10: return "PLATFORM_DRIVERKIT";
        case 11: return "PLATFORM_VISIONOS";
        case 12: return "PLATFORM_VISIONOSSIMULATOR";
        default: return "PLATFORM_UNKNOWN";
    }
}

static bool va_is_sim_ref(const char *s) {
    return va_ci_contains(s, "iPhoneSimulator") ||
           va_ci_contains(s, "CoreSimulator") ||
           va_ci_contains(s, "iphonesimulator");
}

static int va_validate_app(const char *app_path, bool deep) {
    unsigned errors = 0, warnings = 0;
#define VA_PASS(check, fmt, ...) printf("PASS %s: " fmt "\n", (check) __VA_OPT__(,) __VA_ARGS__)
#define VA_FAIL(check, fmt, ...) do { ++errors; printf("FAIL %s: " fmt "\n", (check) __VA_OPT__(,) __VA_ARGS__); } while (0)
#define VA_WARN(check, fmt, ...) do { ++warnings; printf("WARN %s: " fmt "\n", (check) __VA_OPT__(,) __VA_ARGS__); } while (0)

    if (!app_path || !*app_path) {
        VA_FAIL("bundle", "missing app bundle path");
        goto done;
    }
    struct stat st;
    if (stat(app_path, &st) || !S_ISDIR(st.st_mode)) {
        VA_FAIL("bundle", "not a directory: %s", app_path);
        goto done;
    }
    const char *leaf = rb_leaf(app_path);
    if (!rd_suffix(leaf, ".app")) {
        VA_WARN("bundle", "bundle directory does not end in .app: %s", leaf);
    } else {
        VA_PASS("bundle", "%s", app_path);
    }

    char plist_path[PATH_MAX];
    snprintf(plist_path, sizeof(plist_path), "%s/Info.plist", app_path);
    uint8_t *pl_buf = NULL;
    size_t pl_sz = 0;
    if (!va_read_file_malloc(plist_path, &pl_buf, &pl_sz)) {
        VA_FAIL("info_plist", "missing or unreadable Info.plist at %s", plist_path);
        goto done;
    }
    bool is_bplist = pl_sz >= 8 && !memcmp(pl_buf, "bplist00", 8);
    VA_PASS("info_plist", "present (%s, %zu bytes)", is_bplist ? "bplist00" : "xml", pl_sz);

    char cf_exe[256] = "", cf_id[256] = "", cf_short[128] = "", cf_ver[128] = "";
    bool ok_exe = va_plist_get_string(pl_buf, pl_sz, "CFBundleExecutable", cf_exe, sizeof(cf_exe)) && cf_exe[0];
    bool ok_id = va_plist_get_string(pl_buf, pl_sz, "CFBundleIdentifier", cf_id, sizeof(cf_id)) && cf_id[0];
    bool ok_short = va_plist_get_string(pl_buf, pl_sz, "CFBundleShortVersionString", cf_short, sizeof(cf_short)) && cf_short[0];
    bool ok_ver = va_plist_get_string(pl_buf, pl_sz, "CFBundleVersion", cf_ver, sizeof(cf_ver)) && cf_ver[0];
    if (!ok_exe) VA_FAIL("info_plist.CFBundleExecutable", "missing or empty required key");
    else VA_PASS("info_plist.CFBundleExecutable", "%s", cf_exe);
    if (!ok_id) VA_FAIL("info_plist.CFBundleIdentifier", "missing or empty required key");
    else VA_PASS("info_plist.CFBundleIdentifier", "%s", cf_id);
    if (!ok_short) VA_FAIL("info_plist.CFBundleShortVersionString", "missing or empty required key");
    else VA_PASS("info_plist.CFBundleShortVersionString", "%s", cf_short);
    if (!ok_ver) VA_FAIL("info_plist.CFBundleVersion", "missing or empty required key");
    else VA_PASS("info_plist.CFBundleVersion", "%s", cf_ver);

    if (!ok_exe) { free(pl_buf); goto done; }

    char exe_path[PATH_MAX];
    snprintf(exe_path, sizeof(exe_path), "%s/%s", app_path, cf_exe);
    uint8_t *img = NULL;
    size_t img_sz = 0;
    if (!va_read_file_malloc(exe_path, &img, &img_sz)) {
        VA_FAIL("executable", "CFBundleExecutable '%s' not found at %s", cf_exe, exe_path);
        free(pl_buf);
        goto done;
    }
    if (img_sz < sizeof(struct mach_header_64)) {
        VA_FAIL("macho", "executable truncated (%zu bytes)", img_sz);
        free(img);
        free(pl_buf);
        goto done;
    }
    uint32_t magic = va_le32(img);
    uint32_t cputype = va_le32(img + 4);
    uint32_t filetype = va_le32(img + 12);
    uint32_t ncmds = va_le32(img + 16);
    uint32_t sizeofcmds = va_le32(img + 20);
    if (magic != MH_MAGIC_64) {
        VA_FAIL("macho", "expected thin 64-bit Mach-O magic 0xfeedfacf, got 0x%08x", magic);
        free(img);
        free(pl_buf);
        goto done;
    }
    if (filetype != MH_EXECUTE) {
        VA_FAIL("macho", "expected MH_EXECUTE (2), got filetype=%u", filetype);
    }
    if (sizeofcmds > img_sz - sizeof(struct mach_header_64)) {
        VA_FAIL("macho", "sizeofcmds (%u) exceeds image size (%zu)", sizeofcmds, img_sz);
        free(img);
        free(pl_buf);
        goto done;
    }
    VA_PASS("macho", "MH_MAGIC_64 cputype=0x%x filetype=%u ncmds=%u size=%zu",
            cputype, filetype, ncmds, img_sz);

    bool have_bv = false, have_uuid = false, uuid_nonzero = false, have_cs = false;
    uint32_t platform = 0, minos = 0, sdk = 0, cs_off = 0, cs_sz = 0;
    uint8_t uuid_bytes[16] = {0};
    unsigned sim_hits = 0;

    size_t pos = sizeof(struct mach_header_64);
    size_t end = pos + sizeofcmds;
    for (uint32_t i = 0; i < ncmds; ++i) {
        if (end - pos < 8) {
            VA_FAIL("macho", "load command %u truncated", i);
            break;
        }
        uint32_t cmd = va_le32(img + pos);
        uint32_t cmdsize = va_le32(img + pos + 4);
        if (cmdsize < 8 || cmdsize > end - pos) {
            VA_FAIL("macho", "load command %u has invalid cmdsize %u", i, cmdsize);
            break;
        }
        if (cmd == LC_BUILD_VERSION && cmdsize >= 24) {
            have_bv = true;
            platform = va_le32(img + pos + 8);
            minos = va_le32(img + pos + 12);
            sdk = va_le32(img + pos + 16);
        } else if (cmd == LC_UUID && cmdsize == 24) {
            have_uuid = true;
            memcpy(uuid_bytes, img + pos + 8, 16);
            for (int k = 0; k < 16; ++k) if (uuid_bytes[k]) uuid_nonzero = true;
        } else if (cmd == LC_CODE_SIGNATURE && cmdsize == 16) {
            have_cs = true;
            cs_off = va_le32(img + pos + 8);
            cs_sz = va_le32(img + pos + 12);
        } else if (cmd == LC_RPATH && cmdsize >= 12) {
            uint32_t stroff = va_le32(img + pos + 8);
            if (stroff < cmdsize) {
                char sbuf[1024];
                size_t avail = cmdsize - stroff;
                if (avail >= sizeof(sbuf)) avail = sizeof(sbuf) - 1;
                memcpy(sbuf, img + pos + stroff, avail);
                sbuf[avail] = 0;
                if (va_is_sim_ref(sbuf)) {
                    ++sim_hits;
                    printf("  SIM_REF LC_RPATH: %s\n", sbuf);
                }
            }
        } else if ((cmd == LC_LOAD_DYLIB || cmd == LC_LOAD_WEAK_DYLIB ||
                    cmd == LC_REEXPORT_DYLIB || cmd == LC_LAZY_LOAD_DYLIB ||
                    cmd == LC_LOAD_UPWARD_DYLIB) && cmdsize >= 24) {
            uint32_t stroff = va_le32(img + pos + 8);
            if (stroff < cmdsize) {
                char sbuf[1024];
                size_t avail = cmdsize - stroff;
                if (avail >= sizeof(sbuf)) avail = sizeof(sbuf) - 1;
                memcpy(sbuf, img + pos + stroff, avail);
                sbuf[avail] = 0;
                if (va_is_sim_ref(sbuf)) {
                    ++sim_hits;
                    printf("  SIM_REF DYLIB: %s\n", sbuf);
                }
            }
        }
        pos += cmdsize;
    }

    if (!have_bv) {
        VA_FAIL("build_version", "missing LC_BUILD_VERSION load command");
    } else if (!platform || !minos) {
        VA_FAIL("build_version", "invalid LC_BUILD_VERSION platform=%u minos=0x%x", platform, minos);
    } else {
        VA_PASS("build_version", "%s (%u) minOS=%u.%u.%u sdk=%u.%u.%u",
                va_platform_name(platform), platform,
                minos >> 16, (minos >> 8) & 0xff, minos & 0xff,
                sdk >> 16, (sdk >> 8) & 0xff, sdk & 0xff);
    }

    if (!have_uuid) {
        VA_FAIL("uuid", "missing LC_UUID load command (required for dSYM/crash symbolication)");
    } else if (!uuid_nonzero) {
        VA_FAIL("uuid", "LC_UUID is all zeros");
    } else {
        VA_PASS("uuid",
                "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                uuid_bytes[0], uuid_bytes[1], uuid_bytes[2], uuid_bytes[3],
                uuid_bytes[4], uuid_bytes[5], uuid_bytes[6], uuid_bytes[7],
                uuid_bytes[8], uuid_bytes[9], uuid_bytes[10], uuid_bytes[11],
                uuid_bytes[12], uuid_bytes[13], uuid_bytes[14], uuid_bytes[15]);
    }

    if (platform == PLATFORM_IOS) {
        char mp_path[PATH_MAX];
        snprintf(mp_path, sizeof(mp_path), "%s/embedded.mobileprovision", app_path);
        struct stat mp_st;
        if (stat(mp_path, &mp_st) || !S_ISREG(mp_st.st_mode) || mp_st.st_size <= 0) {
            VA_FAIL("provisioning", "missing or empty embedded.mobileprovision (required for PLATFORM_IOS)");
        } else {
            VA_PASS("provisioning", "embedded.mobileprovision present (%lld bytes)", (long long)mp_st.st_size);
        }

        /* Check embedded Frameworks/ for simulator-named bundles as well. */
        char fw_dir[PATH_MAX];
        snprintf(fw_dir, sizeof(fw_dir), "%s/Frameworks", app_path);
        DIR *fdp = opendir(fw_dir);
        if (fdp) {
            struct dirent *ent;
            while ((ent = readdir(fdp)) != NULL) {
                if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
                if (va_is_sim_ref(ent->d_name)) {
                    ++sim_hits;
                    printf("  SIM_REF Frameworks/%s\n", ent->d_name);
                }
            }
            closedir(fdp);
        }

        if (sim_hits) {
            VA_FAIL("simulator_refs", "found %u simulator-only rpath/framework references in PLATFORM_IOS binary", sim_hits);
        } else {
            VA_PASS("simulator_refs", "no simulator-only rpaths or frameworks found");
        }
    } else {
        VA_PASS("provisioning", "not required for platform %u", platform);
        VA_PASS("simulator_refs", "skipped for non-device platform %u", platform);
    }

    if (!have_cs) {
        VA_FAIL("code_signature", "missing LC_CODE_SIGNATURE load command");
    } else if (!cs_sz || (uint64_t)cs_off + (uint64_t)cs_sz > (uint64_t)img_sz) {
        VA_FAIL("code_signature", "invalid LC_CODE_SIGNATURE range off=%u size=%u (file=%zu)",
                cs_off, cs_sz, img_sz);
    } else if (cs_sz < 12 || va_be32(img + cs_off) != 0xfade0cc0u) {
        VA_FAIL("code_signature", "LC_CODE_SIGNATURE blob missing SuperBlob magic 0xfade0cc0");
    } else {
        uint32_t blob_len = va_be32(img + cs_off + 4);
        if (blob_len > cs_sz) {
            VA_FAIL("code_signature", "SuperBlob length (%u) exceeds LC_CODE_SIGNATURE size (%u)",
                    blob_len, cs_sz);
        } else {
            VA_PASS("code_signature", "LC_CODE_SIGNATURE present (off=%u size=%u)", cs_off, cs_sz);
            /* When pure-C23 verification succeeds, also check CFBundleIdentifier matches CodeDirectory id. */
            CsInfo csi = {0};
            CsStatus vcs = cs_verify_macho((CsBytes){img, img_sz}, (CsBytes){pl_buf, pl_sz}, &csi);
            if (vcs == CS_OK && ok_id && csi.identifier && strcmp(csi.identifier, cf_id) != 0) {
                VA_FAIL("bundle_id_match", "Info.plist CFBundleIdentifier '%s' != signature identifier '%s'",
                        cf_id, csi.identifier);
            } else if (vcs == CS_OK && ok_id && csi.identifier) {
                VA_PASS("bundle_id_match", "Info.plist matches signature identifier '%s'", cf_id);
            }
            if (vcs == CS_OK && csi.cms.size > 0) {
                VA_PASS("cms_signature", "CMS/PKCS#7 wrapper present (%zu bytes)", csi.cms.size);
            }
        }
    }

    if (deep) {
        const char *tmpdir = getenv("TMPDIR");
        if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
        char logp[PATH_MAX];
        snprintf(logp, sizeof(logp), "%s/rapidc-validate-%ld.err", tmpdir, (long)getpid());
        if (access("/usr/bin/codesign", X_OK) == 0) {
            const char *cs_args[] = {"/usr/bin/codesign", "--verify", "--strict", app_path};
            int rc = 0;
            if (rg_wait_tool(cs_args, 4, logp, 30, &rc)) {
                VA_PASS("codesign_verify", "codesign --verify --strict passed");
            } else {
                char snip[256];
                rg_read_snippet(logp, snip, sizeof(snip));
                VA_FAIL("codesign_verify", "codesign --verify --strict failed (rc=%d): %s", rc, snip);
            }
        } else {
            VA_WARN("codesign_verify", "/usr/bin/codesign not available");
        }
        const char *di_args[] = {"xcrun", "dyld_info", "-validate_only", exe_path};
        int rc = 0;
        if (rg_wait_tool(di_args, 4, logp, 30, &rc)) {
            VA_PASS("dyld_info", "xcrun dyld_info -validate_only passed");
        } else {
            char snip[256];
            rg_read_snippet(logp, snip, sizeof(snip));
            if (va_ci_contains(snip, "No such file") || va_ci_contains(snip, "unable to find")) {
                VA_WARN("dyld_info", "xcrun dyld_info unavailable: %s", snip);
            } else {
                VA_FAIL("dyld_info", "xcrun dyld_info -validate_only failed (rc=%d): %s", rc, snip);
            }
        }
        unlink(logp);
    }

    free(img);
    free(pl_buf);
done:
    printf("VALIDATE_APP %s errors=%u warnings=%u app=%s\n",
           errors ? "fail" : "ok", errors, warnings, app_path ? app_path : "");
    fflush(stdout);
#undef VA_PASS
#undef VA_FAIL
#undef VA_WARN
    return errors ? 1 : 0;
}

static int rg_run_graph(const RgOptions *opts) {
    RgGraph g = {.o = *opts};
    pthread_mutex_init(&g.io_mu, NULL);
    pthread_mutex_init(&g.state_mu, NULL);
    pthread_cond_init(&g.state_cv, NULL);
    pthread_mutex_init(&g.alloc_mu, NULL);
    double t0 = rb_now();
    int rc = 1;

    if (!g.o.max_procs) {
        unsigned cpus = rg_host_cpus();
        g.o.max_procs = cpus / 2;
        if (g.o.max_procs < 2) g.o.max_procs = 2;
    }
    if (!g.o.budget) g.o.budget = rg_host_cpus();
    if (!g.o.c_jobs) g.o.c_jobs = rg_host_cpus();
    if (!g.o.timeout_sec) g.o.timeout_sec = 600;

    if (!rg_parse_manifest(&g, g.o.graph_path)) goto fail;
    if (g.o.provisioning_profile) {
        struct stat mp_st;
        if (stat(g.o.provisioning_profile, &mp_st) || !S_ISREG(mp_st.st_mode) || mp_st.st_size <= 0) {
            rg_set_error(&g, "provisioning profile not found or empty: %s", g.o.provisioning_profile);
            goto fail;
        }
    }
    char self_buf[PATH_MAX];
    if (!g.o.compiler && rapid_self_path(self_buf, sizeof(self_buf)))
        g.o.compiler = rg_fmt(&g, "%s", self_buf);
    if (!g.o.output_dir ||
        ((g.sw_count > 0 || g.c_count > 0) && (!g.o.sdk || !g.o.sdk_version || !g.o.minimum_os)) ||
        (!g.o.compiler && g.sw_count > 0)) {
        rg_set_error(&g, "graph build requires output, sdk, sdk-version, minimum-os, and compiler (for Swift targets)");
        goto fail;
    }
    if (!rg_collect_sources(&g) || !rg_resolve_graph(&g)) goto fail;
    if (g.o.enable_link) {
        if (!g.link_count) {
            rg_set_error(&g, "--link requires at least one link target in graph");
            goto fail;
        }
        g.resolved_linker = rg_resolve_linker(&g);
        if (!g.resolved_linker) goto fail;
    }
    g.cache_dir = g.o.cache_dir ? g.o.cache_dir : rg_fmt(&g, "%s/.cache", g.o.output_dir);

    /* Whole-product APFS fast-hit check before spawning any compiler/linker threads. */
    if (!g.o.dry_run && !g.o.cold && rg_need_packaging(&g)) {
        RgLinkTarget *plt = rg_primary_link(&g);
        const char *fapp = plt ? rg_resolve_app_dir(&g, plt, NULL) : NULL;
        if (fapp && rg_compute_fast_key(&g)) {
            const char *fast_p = rg_fmt(&g, "%s/.rapidc-graph-fast", g.o.output_dir);
            char text[4096], key_hex[65];
            rb_digest_hex(g.fast_key.bytes, 32, key_hex);
            uint8_t dest_d[32];
            if (fast_p && rb_read_small(fast_p, text, sizeof(text)) && fs_gen_output(fapp, dest_d)) {
                char dest_hex[65];
                rb_digest_hex(dest_d, 32, dest_hex);
                char *lines[4] = {0}, *save = NULL;
                size_t nl = 0;
                for (char *row = strtok_r(text, "\n", &save); row && nl < 4; row = strtok_r(NULL, "\n", &save))
                    lines[nl++] = row;
                bool extra_ok = true;
                if (g.o.ipa_path && !rg_file_nonempty(g.o.ipa_path)) extra_ok = false;
                if (g.o.emit_dsym) {
                    const char *dp = rg_fmt(&g, "%s.dSYM", fapp);
                    struct stat dst;
                    if (!dp || stat(dp, &dst) != 0 || !S_ISDIR(dst.st_mode)) extra_ok = false;
                }
                if (extra_ok && nl == 3 && !strcmp(lines[0], "rapidc-graph-fast 1") &&
                    !strcmp(lines[1], key_hex) && !strcmp(lines[2], dest_hex)) {
                    g.total_ms = rb_now() - t0;
                    printf("GRAPH_FAST_HIT app=%s total_ms=%.1f\n", fapp, g.total_ms);
                    printf("GRAPH_DONE targets=%zu/%zu files=0/%zu rmi=%zu/%zu c_libs=0/%zu c_files=0/0 "
                           "res=0/%zu links=%zu/%zu total_ms=%.1f c_ms=0.0 swift_ms=0.0 swift_sum_ms=0.0 "
                           "res_ms=0.0 link_ms=0.0 pkg_ms=0.0 product_hit=1 skeleton_hit=0\n",
                           g.sw_count, g.sw_count, g.sw_count, g.sw_count, g.sw_count,
                           g.c_count, g.res_count, g.link_count, g.link_count, g.total_ms);
                    fflush(stdout);
                    rc = 0;
                    goto done;
                }
            }
        }
    }

    size_t c_active = 0, c_files = 0, sw_files = 0, sw_dep = 0, sw_own = 0;
    for (size_t i = 0; i < g.c_count; ++i) {
        if (!g.c_targets[i].skip_compile) { c_active++; c_files += g.c_targets[i].files.count; }
    }
    for (size_t i = 0; i < g.sw_count; ++i) {
        sw_files += g.sw_targets[i].src_count;
        if (!strcmp(g.sw_targets[i].role, "dep")) sw_dep++;
        else sw_own++;
    }
    printf("GRAPH_PLAN name=%s swift=%zu (dep=%zu own=%zu files=%zu) c=%zu (files=%zu) fw=%zu res=%zu link=%zu max_procs=%u budget=%u c_jobs=%u%s\n",
           g.name ? g.name : "unnamed", g.sw_count, sw_dep, sw_own, sw_files,
           c_active, c_files, g.fw_count, g.res_count, g.o.enable_link ? g.link_count : 0,
           g.o.max_procs, g.o.budget, g.o.c_jobs, g.o.release ? " config=Release" : "");
    if (g.o.dry_run) {
        for (size_t i = 0; i < g.sw_count; ++i) {
            const RgSwTarget *t = &g.sw_targets[i];
            printf("  %-3s %-26s lang=%s files=%4zu res=%d depth=%2zu sw_deps=%2zu c_deps=%2zu fw_deps=%zu%s\n",
                   t->role, t->name, t->lang, t->src_count, t->has_resources ? 1 : 0,
                   t->down_depth, t->all_sw_count, t->all_c_count, t->all_fw_count,
                   g.o.release ? " opt=-O" : "");
        }
        for (size_t i = 0; i < g.res_count; ++i) {
            const RgResource *rr = &g.resources[i];
            printf("  res %-14s src=%s dest=%s%s%s\n",
                   rg_res_kind_name(rr->kind, rr->use_tool), rr->src,
                   rr->dest ? rr->dest : ".",
                   rr->extra ? " table=" : "", rr->extra ? rr->extra : "");
        }
        for (size_t i = 0; i < g.link_count; ++i) {
            const RgLinkTarget *lt = &g.links[i];
            const char *ent = lt->entitlements ? lt->entitlements : g.o.entitlements;
            printf("  lnk %-26s plat=%s out=%s sw_deps=%zu c_deps=%zu fw_deps=%zu inputs=%zu sign=%d%s%s%s\n",
                   lt->name, rg_link_platform(&g, lt), lt->resolved_output,
                   lt->all_sw_count, lt->all_c_count, lt->all_fw_count,
                   lt->inputs.count, lt->sign ? 1 : 0,
                   g.o.release ? " flags=-dead_strip" : "",
                   ent ? " entitlements=" : "", ent ? ent : "");
        }
        rc = 0;
        goto done;
    }

    if (!rg_mkdir_p(g.o.output_dir)) {
        rg_set_error(&g, "cannot create output dir %s", g.o.output_dir);
        goto fail;
    }
    pthread_t c_thread, res_thread, link_thread;
    bool c_started = false, res_started = false, link_started = false;
    if (c_active > 0) {
        if (pthread_create(&c_thread, NULL, rg_run_c_track, &g) != 0) {
            rg_set_error(&g, "cannot start C compilation thread");
            goto fail;
        }
        c_started = true;
    } else {
        pthread_mutex_lock(&g.state_mu);
        g.c_track_done = true;
        pthread_mutex_unlock(&g.state_mu);
    }
    if (g.res_count > 0) {
        if (pthread_create(&res_thread, NULL, rg_run_resource_track, &g) != 0) {
            rg_set_error(&g, "cannot start resource compilation thread");
            if (c_started) { atomic_store(&g.stop, 1); pthread_join(c_thread, NULL); }
            goto fail;
        }
        res_started = true;
    } else {
        pthread_mutex_lock(&g.state_mu);
        g.res_track_done = true;
        pthread_mutex_unlock(&g.state_mu);
    }
    if (g.sw_count == 0) {
        pthread_mutex_lock(&g.state_mu);
        g.swift_track_done = true;
        pthread_mutex_unlock(&g.state_mu);
    }
    if (g.o.enable_link && g.link_count > 0) {
        if (pthread_create(&link_thread, NULL, rg_run_link_track, &g) != 0) {
            rg_set_error(&g, "cannot start linker thread");
            if (c_started || res_started) atomic_store(&g.stop, 1);
            if (c_started) pthread_join(c_thread, NULL);
            if (res_started) pthread_join(res_thread, NULL);
            goto fail;
        }
        link_started = true;
    }
    if (g.sw_count > 0) rg_run_swift_dag(&g);
    if (c_started) pthread_join(c_thread, NULL);
    if (res_started) pthread_join(res_thread, NULL);
    if (link_started) pthread_join(link_thread, NULL);

    size_t link_expected = g.o.enable_link ? g.link_count : 0;
    bool build_ok = g.sw_targets_ok == g.sw_count && g.sw_files_ok == g.sw_files_total &&
                    g.sw_rmis_ok == g.sw_count && g.c_libs_ok == c_active &&
                    g.c_files_ok == g.c_files_total && g.res_ok == g.res_count &&
                    !g.res_failed && g.links_ok == link_expected;
    if (build_ok && rg_need_packaging(&g)) {
        if (!rg_package_release(&g)) build_ok = false;
        else if (g.have_fast_key) {
            RgLinkTarget *plt = rg_primary_link(&g);
            const char *fapp = plt ? rg_resolve_app_dir(&g, plt, NULL) : NULL;
            uint8_t dest_d[32];
            if (fapp && fs_gen_output(fapp, dest_d)) {
                char key_hex[65], dest_hex[65];
                rb_digest_hex(g.fast_key.bytes, 32, key_hex);
                rb_digest_hex(dest_d, 32, dest_hex);
                const char *fast_p = rg_fmt(&g, "%s/.rapidc-graph-fast", g.o.output_dir);
                const char *body = rg_fmt(&g, "rapidc-graph-fast 1\n%s\n%s\n", key_hex, dest_hex);
                if (fast_p && body) rb_write_atomic_text(fast_p, body);
            }
        }
    }

    bool any_dylib_hit = false;
    for (size_t i = 0; i < g.link_count; ++i)
        if (g.links[i].rapid_deps_hit) { any_dylib_hit = true; break; }
    g.total_ms = rb_now() - t0;
    printf("GRAPH_DONE targets=%zu/%zu files=%zu/%zu rmi=%zu/%zu c_libs=%zu/%zu c_files=%zu/%zu "
           "res=%zu/%zu links=%zu/%zu total_ms=%.1f c_ms=%.1f swift_ms=%.1f swift_sum_ms=%.1f "
           "res_ms=%.1f link_ms=%.1f pkg_ms=%.1f product_hit=0 skeleton_hit=%d dylib_hit=%d "
           "sw_cached=%zu c_cached=%zu\n",
           g.sw_targets_ok, g.sw_count, g.sw_files_ok, g.sw_files_total,
           g.sw_rmis_ok, g.sw_count, g.c_libs_ok, c_active, g.c_files_ok, g.c_files_total,
           g.res_ok, g.res_count, g.links_ok, link_expected,
           g.total_ms, g.c_ms, g.swift_ms, g.swift_sum_ms, g.res_ms, g.link_ms, g.package_ms,
           g.skeleton_hit ? 1 : 0, any_dylib_hit ? 1 : 0, g.sw_targets_cached, g.c_targets_cached);
    fflush(stdout);
    if (build_ok) {
        rc = 0;
        goto done;
    }
fail:
    if (g.error[0]) fprintf(stderr, "rapidc-build: %s\n", g.error);
done:
    pthread_mutex_destroy(&g.alloc_mu);
    pthread_cond_destroy(&g.state_cv);
    pthread_mutex_destroy(&g.state_mu);
    pthread_mutex_destroy(&g.io_mu);
    while (g.allocs) {
        RbAlloc *p = g.allocs;
        g.allocs = p->next;
        free(p);
    }
    return rc;
}

static int rb_usage(FILE *stream) {
    fputs("usage: rapid build MANIFEST --output DIR --sdk DIR --sdk-version VERSION\n"
          "       [--target NAME] [--identifier ID] [--configuration Debug|Release]\n"
          "       [--compiler PATH] [--linker PATH] [--cache DIR] [-j 1..4]\n"
          "       [--triple TRIPLE] [--minimum-os VERSION] [--symmap PATH]\n"
          "       [--sdk-image PATH] [--host-sdk-image PATH] [--plugin-path DIR]\n"
          "       [--info-plist PATH] [--entitlements PATH] [-Xswiftc ARG] [-Xlinker ARG]\n"
          "       [--swiftc | --native-only] [--dynamic-deps] [--cold] [--verbose]\n"
          "   or: rapid build --graph GRAPH.tsv --output DIR [OPTIONS]\n"
          "       [--sdk DIR] [--sdk-version VERSION] [--minimum-os VERSION]\n"
          "       [--configuration Debug|Release]\n"
          "       [--compiler PATH] [--linker PATH] [--link]\n"
          "       [--sdk-table PATH] [--sdk-image PATH]\n"
          "       [--cc PATH] [--cxx PATH] [--ar PATH] [--one only|auto|off]\n"
          "       [--one-open MODE] [--max-procs N] [--budget N] [--c-jobs N]\n"
          "       [--timeout SEC] [--dry-run] [--keep-going] [--dynamic-deps] [--cold] [--verbose]\n"
          "       [--provisioning-profile PATH] [--dsym] [--archive DIR.xcarchive]\n"
          "       [--ipa OUT.ipa] [--sign-identity ID|PATH.p12] [--app-bundle DIR.app]\n"
          "       [--sign-p12 PATH] [--sign-p12-password PASS]\n"
          "       [--sign-cert PATH --sign-key PATH] [--sign-chain PATH]\n"
          "       [--info-plist PATH] [--entitlements PATH] [--xcstringstool]\n"
          "   or: rapid build --validate-app PATH.app [--deep]\n"
          "MANIFEST can be a package directory, Package.swift, .xcodeproj or project.pbxproj.\n"
          "The default driver emits native modules, and falls back to swiftc for a build with\n"
          "a file it cannot compile. --native-only makes that an error. --swiftc selects the\n"
          "Swift compiler interface and requires an explicit arm64 iOS simulator triple.\n",
          stream);
    return stream == stdout ? 0 : 2;
}

int rb_cli(int argc, const char *const argv[]) {
    if (argc < 2 || !argv) return rb_usage(stderr);
    RbOptions opts = {0};
    RgOptions gopts = {0};
    const char **cc = calloc((size_t)argc, sizeof(*cc));
    const char **ld = calloc((size_t)argc, sizeof(*ld));
    const char **pp = calloc((size_t)argc, sizeof(*pp));
    int rc = 1;
    if (!cc || !ld || !pp) { fputs("out of memory\n", stderr); goto done; }
    const char *validate_app_path = NULL;
    bool deep = false;
    opts.compiler_args = cc;
    opts.linker_args = ld;
    opts.plugin_paths = pp;
    gopts.self_path = argv[0];
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!arg) goto usage;
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) { rc = rb_usage(stdout); goto done; }
        if (!strcmp(arg, "--verbose") || !strcmp(arg, "-v")) { opts.verbose = gopts.verbose = true; continue; }
        if (!strcmp(arg, "--swiftc")) { opts.swiftc = true; continue; }
        if (!strcmp(arg, "--native-only")) { opts.native_only = true; continue; }
        if (!strcmp(arg, "--dynamic-deps")) { opts.dynamic_deps = gopts.dynamic_deps = true; continue; }
        if (!strcmp(arg, "--cold")) { opts.no_fast_hit = gopts.cold = true; continue; }
        if (!strcmp(arg, "--dry-run")) { gopts.dry_run = true; continue; }
        if (!strcmp(arg, "--keep-going")) { gopts.keep_going = true; continue; }
        if (!strcmp(arg, "--link")) { gopts.enable_link = true; continue; }
        if (!strcmp(arg, "--dsym")) { gopts.emit_dsym = true; continue; }
        if (!strcmp(arg, "--xcstringstool")) { gopts.use_xcstringstool = true; continue; }
        if (!strcmp(arg, "--deep")) { deep = true; continue; }
        if (*arg != '-') {
            if (opts.manifest) goto usage;
            opts.manifest = arg;
            continue;
        }
        if (!strncmp(arg, "-j", 2)) {
            const char *n = arg + 2;
            if (!*n && i + 1 < argc) n = argv[++i];
            if (!n || *n < '1' || *n > '4' || n[1]) goto usage;
            opts.jobs = (unsigned)(*n - '0');
            continue;
        }
        if (++i >= argc || !argv[i] || !*argv[i]) goto usage;
        const char *value = argv[i];
        if (!strcmp(arg, "--graph")) gopts.graph_path = value;
        else if (!strcmp(arg, "--validate-app")) validate_app_path = value;
        else if (!strcmp(arg, "--output") || !strcmp(arg, "-o")) opts.output_dir = gopts.output_dir = value;
        else if (!strcmp(arg, "--target")) opts.target = value;
        else if (!strcmp(arg, "--identifier")) opts.identifier = value;
        else if (!strcmp(arg, "--configuration")) {
            opts.configuration = value;
            gopts.release = !strcasecmp(value, "Release");
        }
        else if (!strcmp(arg, "--sdk")) opts.sdk = gopts.sdk = value;
        else if (!strcmp(arg, "--sdk-version")) opts.sdk_version = gopts.sdk_version = value;
        else if (!strcmp(arg, "--minimum-os")) opts.minimum_os = gopts.minimum_os = value;
        else if (!strcmp(arg, "--triple")) opts.triple = gopts.target_triple = value;
        else if (!strcmp(arg, "--compiler")) opts.compiler = gopts.compiler = value;
        else if (!strcmp(arg, "--linker")) opts.linker = gopts.linker = value;
        else if (!strcmp(arg, "--cache")) opts.cache_dir = gopts.cache_dir = value;
        else if (!strcmp(arg, "--symmap")) opts.symbol_map = value;
        else if (!strcmp(arg, "--info-plist")) opts.info_plist = gopts.info_plist = value;
        else if (!strcmp(arg, "--entitlements")) opts.entitlements = gopts.entitlements = value;
        else if (!strcmp(arg, "--provisioning-profile")) gopts.provisioning_profile = value;
        else if (!strcmp(arg, "--archive")) gopts.archive_path = value;
        else if (!strcmp(arg, "--ipa")) gopts.ipa_path = value;
        else if (!strcmp(arg, "--sign-identity")) gopts.sign_identity = value;
        else if (!strcmp(arg, "--sign-p12")) gopts.sign_p12 = value;
        else if (!strcmp(arg, "--sign-p12-password")) gopts.sign_p12_password = value;
        else if (!strcmp(arg, "--sign-cert")) gopts.sign_cert = value;
        else if (!strcmp(arg, "--sign-key")) gopts.sign_key = value;
        else if (!strcmp(arg, "--sign-chain")) {
            if (gopts.sign_chains.count == gopts.sign_chains.cap) {
                size_t ncap = gopts.sign_chains.cap ? gopts.sign_chains.cap * 2 : 4;
                const char **ni = realloc(gopts.sign_chains.items, ncap * sizeof(*ni));
                if (!ni) { fputs("out of memory\n", stderr); goto done; }
                gopts.sign_chains.items = ni;
                gopts.sign_chains.cap = ncap;
            }
            gopts.sign_chains.items[gopts.sign_chains.count++] = value;
        }
        else if (!strcmp(arg, "--app-bundle")) gopts.app_bundle_path = value;
        else if (!strcmp(arg, "--sdk-table")) gopts.sdk_table = value;
        else if (!strcmp(arg, "--sdk-image")) opts.sdk_image = gopts.sdk_image = value;
        else if (!strcmp(arg, "--host-sdk-image")) opts.host_sdk_image = value;
        else if (!strcmp(arg, "--plugin-path")) {
            pp[opts.plugin_path_count++] = value;
            if (gopts.plugin_paths.count == gopts.plugin_paths.cap) {
                size_t ncap = gopts.plugin_paths.cap ? gopts.plugin_paths.cap * 2 : 4;
                const char **ni = realloc(gopts.plugin_paths.items, ncap * sizeof(*ni));
                if (!ni) { fputs("out of memory\n", stderr); goto done; }
                gopts.plugin_paths.items = ni;
                gopts.plugin_paths.cap = ncap;
            }
            gopts.plugin_paths.items[gopts.plugin_paths.count++] = value;
        }
        else if (!strcmp(arg, "--cc")) gopts.cc = value;
        else if (!strcmp(arg, "--cxx")) gopts.cxx = value;
        else if (!strcmp(arg, "--ar")) gopts.ar = value;
        else if (!strcmp(arg, "--one")) gopts.one_mode = value;
        else if (!strcmp(arg, "--one-open")) gopts.one_open = value;
        else if (!strcmp(arg, "--max-procs")) {
            int v = atoi(value);
            if (v < 1 || v > 32) goto usage;
            gopts.max_procs = (unsigned)v;
        } else if (!strcmp(arg, "--budget")) {
            int v = atoi(value);
            if (v < 1 || v > 128) goto usage;
            gopts.budget = (unsigned)v;
        } else if (!strcmp(arg, "--c-jobs")) {
            int v = atoi(value);
            if (v < 1 || v > 64) goto usage;
            gopts.c_jobs = (unsigned)v;
        } else if (!strcmp(arg, "--timeout")) {
            int v = atoi(value);
            if (v < 1 || v > 86400) goto usage;
            gopts.timeout_sec = (unsigned)v;
        } else if (!strcmp(arg, "-Xswiftc")) cc[opts.compiler_arg_count++] = value;
        else if (!strcmp(arg, "-Xlinker")) ld[opts.linker_arg_count++] = value;
        else goto usage;
    }
    if (validate_app_path) {
        if (gopts.graph_path || opts.manifest) goto usage;
        rc = va_validate_app(validate_app_path, deep);
        goto done;
    }
    if (gopts.graph_path) {
        if (!gopts.output_dir) goto usage;
        rc = rg_run_graph(&gopts);
        goto done;
    }
    if (gopts.enable_link || gopts.provisioning_profile || gopts.emit_dsym ||
        gopts.archive_path || gopts.ipa_path || gopts.sign_identity ||
        gopts.sign_p12 || gopts.sign_p12_password || gopts.sign_cert ||
        gopts.sign_key || gopts.sign_chains.count ||
        gopts.app_bundle_path || gopts.use_xcstringstool) goto usage;
    if (!opts.manifest || !opts.output_dir || !opts.sdk || !opts.sdk_version) goto usage;
    if (opts.swiftc && opts.native_only) goto usage;
    RbResult result;
    RbStatus status = rb_build(&opts, &result);
    if (*result.fallback) fprintf(stderr, "rapidc-build: note: using swiftc, %s\n", result.fallback);
    if (status != RB_OK) {
        fprintf(stderr, "rapidc-build: %s: %s\n", rb_status_string(result.status), result.message);
        goto done;
    }
    printf("app=%s\ndsym=%s\nipa=%s\n", result.app, result.dsym, result.ipa);
    printf("targets=%zu compiled=%zu restored=%zu macros_compiled=%zu macros_restored=%zu "
           "resources=%zu plan_ms=%.3f compile_ms=%.3f "
           "link_ms=%.3f debug_ms=%.3f package_ms=%.3f total_ms=%.3f "
           "product_hit=%d skeleton_hit=%d dylib_hit=%d\n",
           result.targets, result.compiled, result.restored,
           result.macros_compiled, result.macros_restored, result.resources, result.plan_ms,
           result.compile_ms, result.link_ms, result.debug_ms, result.package_ms, result.total_ms,
           result.product_hit ? 1 : 0, result.skeleton_hit ? 1 : 0, result.dylib_hit ? 1 : 0);
    rc = 0;
    goto done;
usage:
    rc = rb_usage(stderr);
done:
    free(gopts.plugin_paths.items);
    free(gopts.sign_chains.items);
    free(pp);
    free(cc);
    free(ld);
    return rc;
}

#ifdef RAPIDC_BUILD_MAIN
int main(int argc, char **argv) {
    return rb_cli(argc, (const char *const *)argv);
}
#endif
