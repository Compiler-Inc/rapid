/*
 * swift_fuzz.c — pure-C23 grammar-based differential Swift fuzzer and auto-shrinker.
 *
 * Build:
 *   clang -std=c23 -O2 -Wall -Wextra -Werror -pthread tools/swift_fuzz.c -o swift_fuzz
 *
 * Usage:
 *   swift_fuzz --seed N --count M --out DIR --rapidc PATH --sdk-image PATH
 *              [--mode 5|6] [--opt] [--timeout SEC] [--jobs N]
 *              [--mem-mb MB] [--child-mem-mb MB] [--max-shrink N]
 *              [--only-cat 0..5] [--keep-tmp] [--quiet]
 *
 * Compares stock swiftc against rapidc_v6 --one=only --one-open=all across:
 *   0: ftlc         — multi-file private/fileprivate conflicting-layout structs, classes, enums
 *   1: generics     — generics, associated types, protocol inheritance diamonds, witness dispatch
 *   2: enums_flow   — optionals, multi-payload enums, switches with where/fallthrough, defer LIFO
 *   3: throws       — throwing inits/funcs + _swift_willThrow / _swift_willThrowTypedImpl hook
 *   4: closures_cow — closures, captures, inout, CoW isKnownUniquelyReferenced, int/overflow ops
 *   5: invalid      — intentionally invalid programs (checks rapidc rejects what swiftc rejects)
 *
 * Any divergence (wrong_code, false_accept, false_reject, link_fail, crash, timeout)
 * is auto-delta-shrunk and saved under --out.
 */

#define _DARWIN_C_SOURCE 1

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* ------------------------------------------------------------------------- */
/* Self-limiting allocator                                                   */
/* ------------------------------------------------------------------------- */

static atomic_size_t g_mem_used = 0;
static size_t g_mem_cap = 256u << 20;

typedef struct {
    size_t size;
    size_t magic;
} MemHdr;

static constexpr size_t MEM_MAGIC = 0x46555a5a4d454d31ull;

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "swift_fuzz: fatal: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(2);
}

static void *f_malloc(size_t n) {
    size_t total = sizeof(MemHdr) + n;
    size_t prev = atomic_fetch_add(&g_mem_used, total);
    if (prev + total > g_mem_cap) {
        atomic_fetch_sub(&g_mem_used, total);
        die("fuzzer memory cap exceeded (%zu MB)", g_mem_cap >> 20);
    }
    MemHdr *h = malloc(total);
    if (!h) die("out of memory requesting %zu bytes", total);
    h->size = n;
    h->magic = MEM_MAGIC;
    return h + 1;
}

static void f_free(void *ptr) {
    if (!ptr) return;
    MemHdr *h = ((MemHdr *)ptr) - 1;
    if (h->magic != MEM_MAGIC) die("allocator corruption");
    h->magic = 0;
    atomic_fetch_sub(&g_mem_used, sizeof(MemHdr) + h->size);
    free(h);
}

static void *f_realloc(void *ptr, size_t n) {
    if (!ptr) return f_malloc(n);
    MemHdr *h = ((MemHdr *)ptr) - 1;
    if (h->magic != MEM_MAGIC) die("allocator corruption on realloc");
    size_t old_n = h->size;
    if (n > old_n) {
        size_t delta = n - old_n;
        size_t prev = atomic_fetch_add(&g_mem_used, delta);
        if (prev + delta > g_mem_cap) {
            atomic_fetch_sub(&g_mem_used, delta);
            die("fuzzer memory cap exceeded (%zu MB)", g_mem_cap >> 20);
        }
    } else {
        atomic_fetch_sub(&g_mem_used, old_n - n);
    }
    MemHdr *nh = realloc(h, sizeof(MemHdr) + n);
    if (!nh) die("out of memory on realloc %zu bytes", n);
    nh->size = n;
    nh->magic = MEM_MAGIC;
    return nh + 1;
}

static char *f_strdup(const char *s) {
    size_t n = strlen(s);
    char *p = f_malloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

/* ------------------------------------------------------------------------- */
/* Dynamic byte buffer                                                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_reserve(Buf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < need) ncap *= 2;
    b->data = f_realloc(b->data, ncap);
    b->cap = ncap;
}

static void buf_putn(Buf *b, const char *s, size_t n) {
    if (!n) return;
    buf_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void buf_puts(Buf *b, const char *s) {
    buf_putn(b, s, strlen(s));
}

static void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        die("vsnprintf failed");
    }
    buf_reserve(b, (size_t)need);
    vsnprintf(b->data + b->len, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)need;
}

static char *buf_take(Buf *b) {
    if (!b->data) return f_strdup("");
    char *out = b->data;
    b->data = nullptr;
    b->len = 0;
    b->cap = 0;
    return out;
}

static void buf_free(Buf *b) {
    f_free(b->data);
    b->data = nullptr;
    b->len = 0;
    b->cap = 0;
}

/* ------------------------------------------------------------------------- */
/* Deterministic PRNG (splitmix64 + xoshiro256**)                            */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint64_t s[4];
} Rng;

static uint64_t splitmix64(uint64_t *x) {
    uint64_t z = (*x += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static inline uint64_t rotl64(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

static void rng_seed(Rng *r, uint64_t seed, uint64_t stream) {
    uint64_t x = seed ^ (stream * 0xd1b54a32d192ed03ull);
    r->s[0] = splitmix64(&x);
    r->s[1] = splitmix64(&x);
    r->s[2] = splitmix64(&x);
    r->s[3] = splitmix64(&x);
}

static uint64_t rng_u64(Rng *r) {
    uint64_t res = rotl64(r->s[1] * 5, 7) * 9;
    uint64_t t = r->s[1] << 17;
    r->s[2] ^= r->s[0];
    r->s[3] ^= r->s[1];
    r->s[1] ^= r->s[2];
    r->s[0] ^= r->s[3];
    r->s[2] ^= t;
    r->s[3] = rotl64(r->s[3], 45);
    return res;
}

static int rng_range(Rng *r, int lo, int hi) {
    if (hi <= lo) return lo;
    uint64_t span = (uint64_t)(hi - lo + 1);
    return lo + (int)(rng_u64(r) % span);
}

static bool rng_chance(Rng *r, int num, int den) {
    return (int)(rng_u64(r) % (uint64_t)den) < num;
}

static const char *rng_pick(Rng *r, const char *const *arr, size_t n) {
    return arr[rng_u64(r) % n];
}

/* ------------------------------------------------------------------------- */
/* Options and global state                                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint64_t seed;
    int count;
    const char *out_dir;
    const char *rapidc;
    const char *sdk_image;
    const char *swiftc;
    const char *sdk_path;
    const char *mode;
    bool opt_mode;
    int timeout_sec;
    int run_timeout_sec;
    int jobs;
    size_t child_mem_mb;
    int max_shrink;
    int max_repros;
    int only_cat;
    bool keep_tmp;
    bool quiet;
    const char *work_root;
    const char *link_argv[64];
    int link_argc;
    int link_objs_idx;
    int link_out_idx;
    bool use_direct_ld;
} Options;

static Options g_opt = {
    .seed = 20261230ull,
    .count = 320,
    .mode = "6",
    .timeout_sec = 20,
    .run_timeout_sec = 5,
    .jobs = 4,
    .child_mem_mb = 2048,
    .max_shrink = 64,
    .max_repros = 40,
    .only_cat = -1,
};

static atomic_bool g_stopping = false;
static pthread_mutex_t g_pid_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_active_pids[64];
static int g_active_count = 0;

static void track_pid_add(pid_t pid) {
    pthread_mutex_lock(&g_pid_lock);
    if (g_active_count < 64) g_active_pids[g_active_count++] = pid;
    pthread_mutex_unlock(&g_pid_lock);
}

static void track_pid_remove(pid_t pid) {
    pthread_mutex_lock(&g_pid_lock);
    for (int i = 0; i < g_active_count; i++) {
        if (g_active_pids[i] == pid) {
            g_active_pids[i] = g_active_pids[--g_active_count];
            break;
        }
    }
    pthread_mutex_unlock(&g_pid_lock);
}

static void kill_all_active(void) {
    pthread_mutex_lock(&g_pid_lock);
    for (int i = 0; i < g_active_count; i++) {
        if (g_active_pids[i] > 0) kill(-g_active_pids[i], SIGKILL);
    }
    pthread_mutex_unlock(&g_pid_lock);
}

static void on_stop_signal(int sig) {
    (void)sig;
    g_stopping = true;
    kill_all_active();
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* ------------------------------------------------------------------------- */
/* Filesystem helpers                                                        */
/* ------------------------------------------------------------------------- */

static void mkdir_p(const char *path) {
    char tmp[1024];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) die("path too long: %s", path);
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                die("mkdir %s: %s", tmp, strerror(errno));
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        die("mkdir %s: %s", tmp, strerror(errno));
}

static void write_text_file(const char *path, const char *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open %s: %s", path, strerror(errno));
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            die("write %s: %s", path, strerror(errno));
        }
        off += (size_t)n;
    }
    close(fd);
}

static char *read_text_file(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0 || st.st_size > (32ll << 20)) {
        close(fd);
        return nullptr;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = f_malloc(sz + 1);
    size_t off = 0;
    while (off < sz) {
        ssize_t n = read(fd, buf + off, sz - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        off += (size_t)n;
    }
    close(fd);
    buf[off] = '\0';
    if (out_len) *out_len = off;
    return buf;
}

static void rm_rf(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != nullptr) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char sub[1024];
                int n = snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
                if (n > 0 && (size_t)n < sizeof(sub)) rm_rf(sub);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static bool file_exists_nonempty(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

/* ------------------------------------------------------------------------- */
/* Safe subprocess runner with process-group kill and memory cap             */
/* ------------------------------------------------------------------------- */

enum {
    RUN_TIMEOUT = -999,
    RUN_MEM_LIMIT = -998,
    RUN_OUT_LIMIT = -997,
    RUN_SPAWN_ERR = -996,
    RUN_STOPPED = -995,
};

typedef struct {
    int status; /* >=0 exit code, <0 signal (-sig) or RUN_* */
    char *out;
    size_t out_len;
    char *err;
    size_t err_len;
} RunRes;

static void run_res_free(RunRes *r) {
    f_free(r->out);
    f_free(r->err);
    r->out = nullptr;
    r->err = nullptr;
    r->out_len = 0;
    r->err_len = 0;
}

static size_t tree_phys_footprint_bytes(pid_t pid, int depth) {
    struct rusage_info_v4 u;
    if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&u) != 0) return 0;
    size_t bytes = (size_t)u.ri_phys_footprint;
    if (depth < 6) {
        pid_t kids[64];
        int n = proc_listchildpids(pid, kids, (int)sizeof(kids));
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) bytes += tree_phys_footprint_bytes(kids[i], depth + 1);
    }
    return bytes;
}

static RunRes run_cmd(const char *const *argv, const char *cwd, int timeout_sec) {
    static constexpr size_t MAX_STREAM = 4u << 20;
    RunRes res = {.status = RUN_STOPPED};
    if (g_stopping) {
        res.out = f_strdup("");
        res.err = f_strdup("");
        return res;
    }

    int out_p[2], err_p[2];
    if (pipe(out_p) != 0 || pipe(err_p) != 0) die("pipe: %s", strerror(errno));

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t empty_mask;
    sigemptyset(&empty_mask);
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, out_p[1], 1);
    posix_spawn_file_actions_adddup2(&fa, err_p[1], 2);
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (cwd) posix_spawn_file_actions_addchdir(&fa, cwd);
#else
    if (cwd) posix_spawn_file_actions_addchdir_np(&fa, cwd);
#endif
    posix_spawnattr_setflags(&attr,
        POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setsigmask(&attr, &empty_mask);

    pid_t pid = -1;
    int rc = posix_spawnp(&pid, argv[0], &fa, &attr, (char *const *)(uintptr_t)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    close(out_p[1]);
    close(err_p[1]);

    Buf got[2] = {{0}, {0}};
    if (rc != 0) {
        res.status = RUN_SPAWN_ERR;
        buf_printf(&got[1], "spawn %s failed: %s", argv[0], strerror(rc));
        close(out_p[0]);
        close(err_p[0]);
        res.out_len = got[0].len;
        res.out = buf_take(&got[0]);
        res.err_len = got[1].len;
        res.err = buf_take(&got[1]);
        return res;
    }

    track_pid_add(pid);
    double deadline = now_sec() + (double)timeout_sec;
    int kill_reason = 0;

    struct pollfd pfds[2] = {
        {.fd = out_p[0], .events = POLLIN},
        {.fd = err_p[0], .events = POLLIN},
    };
    while ((pfds[0].fd >= 0 || pfds[1].fd >= 0) && !kill_reason) {
        poll(pfds, 2, 40);
        for (int i = 0; i < 2; i++) {
            if (pfds[i].fd < 0 || !pfds[i].revents) continue;
            char chunk[16384];
            ssize_t n = read(pfds[i].fd, chunk, sizeof(chunk));
            if (n > 0) {
                if (got[i].len + (size_t)n <= MAX_STREAM) {
                    buf_putn(&got[i], chunk, (size_t)n);
                } else {
                    kill_reason = RUN_OUT_LIMIT;
                }
            } else if (n == 0 || (n < 0 && errno != EINTR)) {
                pfds[i].fd = -1;
            }
        }
        if (g_stopping) kill_reason = RUN_STOPPED;
        else if (now_sec() >= deadline) kill_reason = RUN_TIMEOUT;
        else if ((tree_phys_footprint_bytes(pid, 0) >> 20) > g_opt.child_mem_mb) kill_reason = RUN_MEM_LIMIT;
    }

    int st = 0;
    while (!kill_reason) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid || (w < 0 && errno != EINTR)) break;
        if (g_stopping) kill_reason = RUN_STOPPED;
        else if (now_sec() >= deadline) kill_reason = RUN_TIMEOUT;
        else usleep(1000);
    }

    if (kill_reason) {
        kill(-pid, SIGKILL);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        res.status = kill_reason;
    } else if (WIFEXITED(st)) {
        res.status = WEXITSTATUS(st);
    } else if (WIFSIGNALED(st)) {
        res.status = -WTERMSIG(st);
    } else {
        res.status = RUN_SPAWN_ERR;
    }

    track_pid_remove(pid);
    close(out_p[0]);
    close(err_p[0]);
    res.out_len = got[0].len;
    res.out = buf_take(&got[0]);
    res.err_len = got[1].len;
    res.err = buf_take(&got[1]);
    return res;
}

/* ------------------------------------------------------------------------- */
/* Toolchain discovery (sdk, swiftc, fast ld template)                       */
/* ------------------------------------------------------------------------- */

static char *first_line_dup(const char *s) {
    size_t n = strcspn(s, "\r\n");
    char *out = f_malloc(n + 1);
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static void parse_ld_template(const char *out) {
    /* Extract the final quoted link command line emitted by `swiftc -###`. */
    const char *line = out;
    const char *best = nullptr;
    while (*line) {
        const char *end = line + strcspn(line, "\n");
        if (strstr(line, "/ld ") || strstr(line, "/ld\"")) {
            if (strstr(line, "dummy.o") && strstr(line, "dummy")) best = line;
        }
        line = *end ? end + 1 : end;
    }
    if (!best) return;

    int argc = 0, objs = -1, outi = -1;
    const char *p = best;
    while (*p && *p != '\n' && argc < 62) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n') break;
        Buf tok = {0};
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') {
            if (*p == '"') {
                p++;
                while (*p && *p != '"' && *p != '\n') {
                    if (*p == '\\' && p[1]) p++;
                    buf_putn(&tok, p++, 1);
                }
                if (*p == '"') p++;
            } else {
                buf_putn(&tok, p++, 1);
            }
        }
        char *arg = buf_take(&tok);
        if (strstr(arg, "dummy.o")) {
            objs = argc;
            g_opt.link_argv[argc++] = "__OBJS__";
            f_free(arg);
        } else {
            if (argc > 0 && !strcmp(g_opt.link_argv[argc - 1], "-o")) outi = argc;
            g_opt.link_argv[argc++] = arg;
        }
    }
    if (objs >= 0 && outi >= 0 && argc > 0) {
        g_opt.link_argc = argc;
        g_opt.link_objs_idx = objs;
        g_opt.link_out_idx = outi;
        g_opt.use_direct_ld = true;
    }
}

static void init_toolchain(void) {
    RunRes sdk = run_cmd((const char *[]){"xcrun", "--sdk", "macosx", "--show-sdk-path", nullptr}, nullptr, 30);
    if (sdk.status != 0 || sdk.out_len == 0) die("cannot find macOS SDK path: %s", sdk.err);
    g_opt.sdk_path = first_line_dup(sdk.out);
    run_res_free(&sdk);

    RunRes sc = run_cmd((const char *[]){"xcrun", "-f", "swiftc", nullptr}, nullptr, 30);
    if (sc.status != 0 || sc.out_len == 0) die("cannot find swiftc: %s", sc.err);
    g_opt.swiftc = first_line_dup(sc.out);
    run_res_free(&sc);

    char dummy_o[1024], dummy_bin[1024];
    snprintf(dummy_o, sizeof(dummy_o), "%s/dummy.o", g_opt.work_root);
    snprintf(dummy_bin, sizeof(dummy_bin), "%s/dummy", g_opt.work_root);
    write_text_file(dummy_o, "", 0);
    RunRes ldh = run_cmd((const char *[]){
        g_opt.swiftc, "-###", dummy_o, "-o", dummy_bin,
        "-target", "arm64-apple-macosx15.0", "-sdk", g_opt.sdk_path, nullptr
    }, nullptr, 30);
    if (ldh.status == 0) parse_ld_template(ldh.out);
    run_res_free(&ldh);
}

/* ------------------------------------------------------------------------- */
/* Program representation                                                    */
/* ------------------------------------------------------------------------- */

enum { MAX_PROG_FILES = 4 };

typedef enum {
    CAT_FTLC = 0,
    CAT_GENERICS = 1,
    CAT_ENUMS_FLOW = 2,
    CAT_THROWS = 3,
    CAT_CLOSURES_COW = 4,
    CAT_INVALID = 5,
    CAT_COUNT = 6,
} Category;

static const char *const CAT_NAMES[CAT_COUNT] = {
    "ftlc", "generics", "enums_flow", "throws", "closures_cow", "invalid"
};

typedef struct {
    char name[48];
    char *code;
    size_t len;
} SwiftFile;

typedef struct {
    SwiftFile files[MAX_PROG_FILES];
    int nfiles;
    int main_idx; /* -1 if no main.swift */
    bool expect_invalid;
    Category cat;
    char subkind[48];
    uint64_t seed;
    int idx;
} Program;

static void prog_add_file(Program *p, const char *name, char *code) {
    if (p->nfiles >= MAX_PROG_FILES) die("too many program files");
    SwiftFile *f = &p->files[p->nfiles];
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->code = code;
    f->len = strlen(code);
    if (!strcmp(name, "main.swift")) p->main_idx = p->nfiles;
    p->nfiles++;
}

static Program prog_clone(const Program *src) {
    Program dst = *src;
    for (int i = 0; i < src->nfiles; i++) {
        dst.files[i].code = f_strdup(src->files[i].code);
        dst.files[i].len = src->files[i].len;
    }
    return dst;
}

static void prog_free(Program *p) {
    for (int i = 0; i < p->nfiles; i++) {
        f_free(p->files[i].code);
        p->files[i].code = nullptr;
        p->files[i].len = 0;
    }
    p->nfiles = 0;
}

static int prog_line_count(const Program *p) {
    int lines = 0;
    for (int i = 0; i < p->nfiles; i++) {
        const char *s = p->files[i].code;
        for (size_t k = 0; k < p->files[i].len; k++) {
            if (s[k] == '\n') lines++;
        }
        if (p->files[i].len > 0 && s[p->files[i].len - 1] != '\n') lines++;
    }
    return lines;
}

/* ------------------------------------------------------------------------- */
/* Category 0: Multi-file private/fileprivate conflicting-layout (FTLC)      */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    const char *type;
    const char *sample_a;
    const char *sample_b;
    const char *fmt_expr;
} FieldSpec;

static const FieldSpec FTLC_FIELDS[] = {
    {"i0", "Int",      "17",     "-42",    "\\(%s)"},
    {"i1", "Int",      "991",    "1205",   "\\(%s)"},
    {"i32", "Int32",   "123",    "-77",    "\\(%s)"},
    {"u8", "UInt8",    "201",    "13",     "\\(%s)"},
    {"b0", "Bool",     "true",   "false",  "\\(%s)"},
    {"b1", "Bool",     "false",  "true",   "\\(%s)"},
    {"d0", "Double",   "2.5",    "7.25",   "\\(%s)"},
    {"s0", "String",   "\"ax\"", "\"bzz\"","\\(%s)"},
    {"s1", "String",   "\"hi\"", "\"world\"","\\(%s)"},
    {"oi", "Int?",     "55",     "nil",    "\\(%s ?? -9)"},
    {"ob", "Bool?",    "nil",    "true",   "\\(%s.map(String.init) ?? \"n\")"},
};
static constexpr size_t N_FTLC_FIELDS = sizeof(FTLC_FIELDS) / sizeof(FTLC_FIELDS[0]);

static void emit_ftlc_file_clean(Buf *b, Rng *r, const char *tag, const char *vis,
                                 bool use_class, bool use_enum, bool use_generic,
                                 bool use_nested, const char *fn_name, int seed_val, bool is_b) {
    int nf = rng_range(r, 2, 5);
    int chosen[5];
    for (int i = 0; i < nf; i++) {
        int c;
        for (;;) {
            c = rng_range(r, 0, (int)N_FTLC_FIELDS - 1);
            bool dup = false;
            for (int j = 0; j < i; j++) if (chosen[j] == c) dup = true;
            if (!dup) break;
        }
        chosen[i] = c;
    }

    bool inner_k_int = rng_chance(r, 1, 2);
    bool inner_v_bool = rng_chance(r, 1, 2);

    buf_printf(b, "%s struct Data {\n", vis);
    if (use_nested) {
        buf_puts(b, "    struct Inner {\n");
        buf_printf(b, "        var k: %s\n", inner_k_int ? "Int" : "String");
        buf_printf(b, "        var v: %s\n", inner_v_bool ? "Bool" : "Double");
        buf_puts(b, "    }\n");
    }
    for (int i = 0; i < nf; i++) {
        buf_printf(b, "    var %s: %s\n", FTLC_FIELDS[chosen[i]].name, FTLC_FIELDS[chosen[i]].type);
    }
    if (use_nested) buf_puts(b, "    var inner: Inner\n");
    buf_printf(b, "    func describe() -> String {\n        var out = \"%s:\"\n", tag);
    for (int i = 0; i < nf; i++) {
        const FieldSpec *fs = &FTLC_FIELDS[chosen[i]];
        buf_puts(b, "        out += \"");
        buf_printf(b, fs->fmt_expr, fs->name);
        buf_puts(b, ",\"\n");
    }
    if (use_nested) buf_puts(b, "        out += \"\\(inner.k):\\(inner.v)\"\n");
    buf_puts(b, "        return out\n    }\n}\n\n");

    int cf = 0;
    int cchosen[4];
    if (use_class) {
        cf = rng_range(r, 2, 4);
        for (int i = 0; i < cf; i++) {
            int c;
            for (;;) {
                c = rng_range(r, 0, (int)N_FTLC_FIELDS - 1);
                bool dup = false;
                for (int j = 0; j < i; j++) if (cchosen[j] == c) dup = true;
                if (!dup) break;
            }
            cchosen[i] = c;
        }
        buf_printf(b, "%s final class Box {\n", vis);
        for (int i = 0; i < cf; i++) {
            buf_printf(b, "    var %s: %s\n", FTLC_FIELDS[cchosen[i]].name, FTLC_FIELDS[cchosen[i]].type);
        }
        buf_puts(b, "    init(");
        for (int i = 0; i < cf; i++) {
            if (i) buf_puts(b, ", ");
            buf_printf(b, "%s: %s", FTLC_FIELDS[cchosen[i]].name, FTLC_FIELDS[cchosen[i]].type);
        }
        buf_puts(b, ") {\n");
        for (int i = 0; i < cf; i++) {
            buf_printf(b, "        self.%s = %s\n", FTLC_FIELDS[cchosen[i]].name, FTLC_FIELDS[cchosen[i]].name);
        }
        buf_puts(b, "    }\n    func read() -> String {\n        return \"B:");
        for (int i = 0; i < cf; i++) {
            buf_printf(b, FTLC_FIELDS[cchosen[i]].fmt_expr, FTLC_FIELDS[cchosen[i]].name);
            buf_puts(b, "|");
        }
        buf_puts(b, "\"\n    }\n}\n\n");
    }

    int enum_kind = use_enum ? (is_b ? (rng_range(r, 1, 2)) : 0) : -1;
    if (use_enum) {
        buf_printf(b, "%s enum Msg {\n", vis);
        if (enum_kind == 0) {
            buf_puts(b, "    case pair(Int, Int)\n    case flag(Bool)\n    case empty\n");
            buf_puts(b, "    func show() -> String {\n        switch self {\n");
            buf_puts(b, "        case .pair(let a, let b): return \"p\\(a)_\\(b)\"\n");
            buf_puts(b, "        case .flag(let f): return \"f\\(f)\"\n");
            buf_puts(b, "        case .empty: return \"e\"\n        }\n    }\n}\n\n");
        } else if (enum_kind == 1) {
            buf_puts(b, "    case text(String, Bool)\n    case num(Double)\n");
            buf_puts(b, "    func show() -> String {\n        switch self {\n");
            buf_puts(b, "        case .text(let s, let f): return \"t\\(s)_\\(f)\"\n");
            buf_puts(b, "        case .num(let d): return \"n\\(d)\"\n        }\n    }\n}\n\n");
        } else {
            buf_puts(b, "    case a(UInt8)\n    case b(Int, String)\n    case c(Int?)\n    case d\n");
            buf_puts(b, "    func show() -> String {\n        switch self {\n");
            buf_puts(b, "        case .a(let x): return \"a\\(x)\"\n");
            buf_puts(b, "        case .b(let n, let s): return \"b\\(n)_\\(s)\"\n");
            buf_puts(b, "        case .c(let o): return \"c\\(o ?? -1)\"\n");
            buf_puts(b, "        case .d: return \"d\"\n        }\n    }\n}\n\n");
        }
    }

    bool wrap_head_layout = rng_chance(r, 1, 2);
    if (use_generic) {
        buf_printf(b, "%s struct Wrap<T> {\n", vis);
        if (wrap_head_layout) {
            buf_puts(b, "    var head: Int\n    var item: T\n    var flag: Bool\n");
            buf_puts(b, "    func show(_ f: (T) -> String) -> String { \"\\(head):\\(flag):\\(f(item))\" }\n}\n\n");
        } else {
            buf_puts(b, "    var item: T\n    var tag: String\n");
            buf_puts(b, "    func show(_ f: (T) -> String) -> String { \"\\(tag):\\(f(item))\" }\n}\n\n");
        }
    }

    buf_printf(b, "func %s(_ salt: Int) -> String {\n", fn_name);
    buf_puts(b, "    var d = Data(");
    for (int i = 0; i < nf; i++) {
        if (i) buf_puts(b, ", ");
        const FieldSpec *fs = &FTLC_FIELDS[chosen[i]];
        buf_printf(b, "%s: %s", fs->name, is_b ? fs->sample_b : fs->sample_a);
    }
    if (use_nested) {
        buf_printf(b, ", inner: Data.Inner(k: %s, v: %s)",
                   inner_k_int ? (is_b ? "8" : "3") : (is_b ? "\"q\"" : "\"p\""),
                   inner_v_bool ? (is_b ? "false" : "true") : (is_b ? "3.25" : "1.5"));
    }
    buf_puts(b, ")\n");
    for (int i = 0; i < nf; i++) {
        const FieldSpec *fs = &FTLC_FIELDS[chosen[i]];
        if (!strcmp(fs->type, "Int")) {
            buf_printf(b, "    d.%s = d.%s &+ salt &+ %d\n", fs->name, fs->name, seed_val);
        }
    }
    buf_puts(b, "    var parts: [String] = [d.describe()]\n");
    if (use_class) {
        buf_puts(b, "    let bx = Box(");
        for (int i = 0; i < cf; i++) {
            if (i) buf_puts(b, ", ");
            const FieldSpec *fs = &FTLC_FIELDS[cchosen[i]];
            buf_printf(b, "%s: %s", fs->name, is_b ? fs->sample_b : fs->sample_a);
        }
        buf_puts(b, ")\n    parts.append(bx.read())\n");
    }
    if (use_enum) {
        if (enum_kind == 0) {
            buf_printf(b, "    parts.append(Msg.pair(%d, salt).show())\n", seed_val);
            buf_printf(b, "    parts.append(Msg.flag(%s).show())\n", is_b ? "true" : "false");
        } else if (enum_kind == 1) {
            buf_printf(b, "    parts.append(Msg.text(\"%s\", %s).show())\n", tag, is_b ? "false" : "true");
            buf_printf(b, "    parts.append(Msg.num(%s).show())\n", is_b ? "3.5" : "1.25");
        } else {
            buf_printf(b, "    parts.append(Msg.a(%d).show())\n", seed_val & 0x7f);
            buf_printf(b, "    parts.append(Msg.b(salt, \"%s\").show())\n", tag);
            buf_printf(b, "    parts.append(Msg.c(%s).show())\n", is_b ? "nil" : "9");
        }
    }
    if (use_generic) {
        if (wrap_head_layout) {
            buf_printf(b, "    let w = Wrap(head: %d, item: d, flag: %s)\n", seed_val, is_b ? "false" : "true");
        } else {
            buf_printf(b, "    let w = Wrap(item: d, tag: \"%s\")\n", tag);
        }
        buf_puts(b, "    parts.append(w.show { $0.describe() })\n");
    }
    buf_puts(b, "    return parts.joined(separator: \";\")\n}\n");
}

static void gen_ftlc(Program *p, Rng *r) {
    static const char *const vis_modes[] = {"private", "fileprivate"};
    const char *vis_a = rng_pick(r, vis_modes, 2);
    const char *vis_b = rng_pick(r, vis_modes, 2);
    bool use_class = rng_chance(r, 3, 4);
    bool use_enum = rng_chance(r, 3, 4);
    bool use_generic = rng_chance(r, 2, 3);
    bool use_nested = rng_chance(r, 1, 2);
    bool three_files = rng_chance(r, 1, 4);
    snprintf(p->subkind, sizeof(p->subkind), "%s_%s_%s", vis_a, vis_b, three_files ? "3f" : "2f");

    Buf a = {0}, b = {0}, m = {0};
    emit_ftlc_file_clean(&a, r, "A", vis_a, use_class, use_enum, use_generic, use_nested, "fuzzFileA", rng_range(r, 1, 25), false);
    emit_ftlc_file_clean(&b, r, "B", vis_b, use_class, use_enum, use_generic, use_nested, "fuzzFileB", rng_range(r, 26, 60), true);
    prog_add_file(p, "FileA.swift", buf_take(&a));
    prog_add_file(p, "FileB.swift", buf_take(&b));

    buf_printf(&m, "print(fuzzFileA(%d))\n", rng_range(r, 1, 9));
    buf_printf(&m, "print(fuzzFileB(%d))\n", rng_range(r, 10, 19));
    if (three_files) {
        Buf c = {0};
        emit_ftlc_file_clean(&c, r, "C", rng_pick(r, vis_modes, 2), use_class, use_enum, use_generic, use_nested, "fuzzFileC", rng_range(r, 61, 99), false);
        prog_add_file(p, "FileC.swift", buf_take(&c));
        buf_printf(&m, "print(fuzzFileC(%d))\n", rng_range(r, 20, 29));
    }
    buf_printf(&m, "print(fuzzFileA(%d))\n", rng_range(r, 30, 39));
    prog_add_file(p, "main.swift", buf_take(&m));
}

/* ------------------------------------------------------------------------- */
/* Category 1: Generics, associated types, protocol diamonds, witness calls  */
/* ------------------------------------------------------------------------- */

static void gen_generics(Program *p, Rng *r) {
    bool use_assoc = rng_chance(r, 4, 5);
    bool use_opaque = rng_chance(r, 2, 3);
    bool use_existential = rng_chance(r, 3, 4);
    bool use_cond_conf = rng_chance(r, 2, 3);
    bool use_mutating = rng_chance(r, 1, 2);
    snprintf(p->subkind, sizeof(p->subkind), "diam_%s_%s",
             use_assoc ? "assoc" : "plain", use_opaque ? "op" : "ex");

    Buf s = {0}, m = {0};
    buf_puts(&s, "protocol BaseP {\n");
    if (use_assoc) buf_puts(&s, "    associatedtype Item\n    func item() -> Item\n");
    buf_puts(&s, "    func score() -> Int\n");
    buf_puts(&s, "    func tag() -> String\n");
    if (use_mutating) buf_puts(&s, "    mutating func bump(_ n: Int)\n");
    buf_puts(&s, "}\n\n");

    buf_puts(&s, "extension BaseP {\n");
    buf_puts(&s, "    func tag() -> String { \"base:\\(score())\" }\n");
    buf_puts(&s, "}\n\n");

    buf_puts(&s, "protocol LeftP: BaseP {\n    func leftVal() -> Int\n}\n");
    buf_puts(&s, "extension LeftP {\n    func leftVal() -> Int { score() &+ 10 }\n}\n\n");

    buf_puts(&s, "protocol RightP: BaseP {\n    func rightVal() -> Int\n}\n");
    buf_puts(&s, "extension RightP {\n    func rightVal() -> Int { score() &* 2 }\n}\n\n");

    buf_puts(&s, "protocol JoinP: LeftP, RightP {\n    func combined() -> String\n}\n");
    buf_puts(&s, "extension JoinP {\n");
    buf_puts(&s, "    func combined() -> String { \"\\(tag())/L\\(leftVal())/R\\(rightVal())\" }\n");
    buf_puts(&s, "}\n\n");

    int init_s = rng_range(r, 1, 40);
    buf_puts(&s, "struct SCon: JoinP {\n");
    if (use_assoc) buf_puts(&s, "    typealias Item = Int\n");
    buf_puts(&s, "    var n: Int\n    var label: String\n");
    buf_puts(&s, "    func score() -> Int { n }\n");
    buf_puts(&s, "    func tag() -> String { \"S(\\(label))=\\(n)\" }\n");
    if (use_assoc) buf_puts(&s, "    func item() -> Int { n &+ 7 }\n");
    if (use_mutating) buf_puts(&s, "    mutating func bump(_ d: Int) { n = n &+ d }\n");
    buf_puts(&s, "    func leftVal() -> Int { n &+ 100 }\n}\n\n");

    int init_c = rng_range(r, 5, 50);
    buf_puts(&s, "final class CCon: JoinP {\n");
    if (use_assoc) buf_puts(&s, "    typealias Item = String\n");
    buf_puts(&s, "    var n: Int\n    init(_ n: Int) { self.n = n }\n");
    buf_puts(&s, "    func score() -> Int { n }\n");
    if (use_assoc) buf_puts(&s, "    func item() -> String { \"ci\\(n)\" }\n");
    if (use_mutating) buf_puts(&s, "    func bump(_ d: Int) { n = n &+ d &* 2 }\n");
    buf_puts(&s, "    func rightVal() -> Int { n &* 3 &+ 1 }\n}\n\n");

    if (use_cond_conf) {
        buf_puts(&s, "struct Holder<T> {\n    var val: T\n    var extra: Int\n}\n");
        if (use_assoc) {
            buf_puts(&s, "extension Holder: BaseP where T: BaseP {\n");
            buf_puts(&s, "    typealias Item = T.Item\n");
            buf_puts(&s, "    func item() -> T.Item { val.item() }\n");
            buf_puts(&s, "    func score() -> Int { val.score() &+ extra }\n");
            buf_puts(&s, "    func tag() -> String { \"H[\\(val.tag())]+\\(extra)\" }\n");
            if (use_mutating) buf_puts(&s, "    mutating func bump(_ n: Int) { val.bump(n); extra = extra &+ 1 }\n");
            buf_puts(&s, "}\n\n");
            buf_puts(&s, "extension Holder: LeftP where T: LeftP {\n    func leftVal() -> Int { val.leftVal() &+ extra }\n}\n");
            buf_puts(&s, "extension Holder: RightP where T: RightP {\n    func rightVal() -> Int { val.rightVal() &+ extra }\n}\n");
            buf_puts(&s, "extension Holder: JoinP where T: JoinP {}\n\n");
        } else {
            buf_puts(&s, "extension Holder: BaseP where T: BaseP {\n");
            buf_puts(&s, "    func score() -> Int { val.score() &+ extra }\n");
            buf_puts(&s, "    func tag() -> String { \"H[\\(val.tag())]+\\(extra)\" }\n");
            if (use_mutating) buf_puts(&s, "    mutating func bump(_ n: Int) { val.bump(n); extra = extra &+ 1 }\n");
            buf_puts(&s, "}\n\n");
        }
    }

    buf_puts(&s, "@inline(never) func evalJoin<T: JoinP>(_ x: T, _ k: Int) -> String {\n");
    buf_puts(&s, "    var copy = x\n");
    if (use_mutating) buf_puts(&s, "    copy.bump(k)\n");
    else buf_puts(&s, "    let _ = k\n");
    buf_puts(&s, "    return copy.combined()\n}\n\n");

    if (use_assoc) {
        buf_puts(&s, "@inline(never) func readItem<T: BaseP>(_ x: T) -> String { \"\\(x.item())\" }\n");
        buf_puts(&s, "@inline(never) func pairJoin<A: JoinP, B: JoinP>(_ a: A, _ b: B) -> Int where A.Item == Int {\n");
        buf_puts(&s, "    a.item() &+ b.score()\n}\n\n");
    }

    if (use_opaque) {
        buf_puts(&s, "@inline(never) func makeOne(_ n: Int) -> some JoinP {\n");
        buf_puts(&s, "    SCon(n: n, label: \"op\")\n}\n\n");
    }

    if (use_existential) {
        buf_puts(&s, "@inline(never) func sumAny(_ xs: [any BaseP]) -> Int {\n");
        buf_puts(&s, "    var t = 0\n    for x in xs { t = t &+ x.score() }\n    return t\n}\n");
        buf_puts(&s, "@inline(never) func compCall(_ x: any LeftP & RightP) -> Int {\n");
        buf_puts(&s, "    x.leftVal() &+ x.rightVal()\n}\n\n");
    }

    buf_puts(&s, "func fuzzMain() {\n");
    buf_printf(&m, "fuzzMain()\n");
    buf_printf(&s, "    let sc = SCon(n: %d, label: \"a\")\n", init_s);
    buf_printf(&s, "    let cc = CCon(%d)\n", init_c);
    buf_printf(&s, "    print(evalJoin(sc, %d))\n", rng_range(r, 1, 10));
    buf_printf(&s, "    print(evalJoin(cc, %d))\n", rng_range(r, 1, 10));
    buf_puts(&s, "    print(cc.score())\n");
    if (use_assoc) {
        buf_puts(&s, "    print(readItem(sc), readItem(cc))\n");
        buf_puts(&s, "    print(pairJoin(sc, cc))\n");
    }
    if (use_cond_conf) {
        buf_printf(&s, "    let h = Holder(val: sc, extra: %d)\n", rng_range(r, 1, 9));
        buf_puts(&s, "    print(h.tag(), h.score())\n");
        if (use_assoc) {
            buf_printf(&s, "    print(evalJoin(h, %d))\n", rng_range(r, 1, 5));
            if (rng_chance(r, 1, 2)) {
                buf_printf(&s, "    let h2 = Holder(val: h, extra: %d)\n", rng_range(r, 2, 7));
                buf_printf(&s, "    print(evalJoin(h2, %d))\n", rng_range(r, 1, 4));
            }
        }
    }
    if (use_opaque) {
        buf_printf(&s, "    let op = makeOne(%d)\n", rng_range(r, 10, 50));
        buf_puts(&s, "    print(op.combined())\n");
    }
    if (use_existential) {
        buf_puts(&s, "    let list: [any BaseP] = [sc, cc]\n");
        buf_puts(&s, "    print(sumAny(list), compCall(sc), compCall(cc))\n");
        buf_puts(&s, "    for it in list {\n");
        buf_puts(&s, "        if let sv = it as? SCon { print(\"asS\", sv.n) }\n");
        buf_puts(&s, "        else if let cv = it as? CCon { print(\"asC\", cv.n) }\n");
        buf_puts(&s, "    }\n");
    }
    buf_puts(&s, "}\n");

    prog_add_file(p, "Generics.swift", buf_take(&s));
    prog_add_file(p, "main.swift", buf_take(&m));
}

/* ------------------------------------------------------------------------- */
/* Category 2: Optionals, multi-payload enums, switches, defer LIFO          */
/* ------------------------------------------------------------------------- */

static void gen_enums_flow(Program *p, Rng *r) {
    bool use_indirect = rng_chance(r, 2, 3);
    bool use_fallthrough = rng_chance(r, 3, 4);
    bool use_class_payload = rng_chance(r, 2, 3);
    snprintf(p->subkind, sizeof(p->subkind), "%s_%s",
             use_indirect ? "ind" : "flat", use_fallthrough ? "ft" : "sw");

    Buf s = {0}, m = {0};
    if (use_class_payload) {
        buf_puts(&s, "final class RefTag {\n    let id: Int\n    let name: String\n");
        buf_puts(&s, "    init(_ id: Int, _ name: String) { self.id = id; self.name = name }\n}\n\n");
    }
    buf_puts(&s, "enum Payload {\n");
    buf_puts(&s, "    case none\n");
    buf_puts(&s, "    case small(UInt8)\n");
    buf_puts(&s, "    case pair(Int, String)\n");
    buf_puts(&s, "    case flag(Bool)\n");
    if (use_class_payload) buf_puts(&s, "    case ref(RefTag)\n");
    buf_puts(&s, "}\n\n");

    buf_puts(&s, "struct OptWrap {\n    var p: Payload?\n    var b: Bool?\n    var n: Int??\n}\n\n");

    if (use_indirect) {
        buf_puts(&s, "indirect enum Expr {\n");
        buf_puts(&s, "    case lit(Int)\n    case add(Expr, Expr)\n    case mul(Expr, Expr)\n    case neg(Expr)\n");
        buf_puts(&s, "    func eval() -> Int {\n        switch self {\n");
        buf_puts(&s, "        case .lit(let v): return v\n");
        buf_puts(&s, "        case .add(let a, let b): return a.eval() &+ b.eval()\n");
        buf_puts(&s, "        case .mul(let a, let b): return a.eval() &* b.eval()\n");
        buf_puts(&s, "        case .neg(let a): return 0 &- a.eval()\n");
        buf_puts(&s, "        }\n    }\n}\n\n");
    }

    buf_puts(&s, "@inline(never) func classify(_ p: Payload?, _ k: Int) -> String {\n");
    buf_puts(&s, "    var log: [String] = []\n");
    buf_puts(&s, "    defer { log.append(\"d1\") }\n");
    buf_puts(&s, "    guard let p else {\n        defer { log.append(\"nil_d\") }\n        log.append(\"nil\")\n        return log.joined(separator: \",\")\n    }\n");
    buf_puts(&s, "    defer { log.append(\"d2\") }\n");
    buf_puts(&s, "    switch (p, k) {\n");
    buf_puts(&s, "    case (.small(let u), let x) where Int(u) > x:\n");
    buf_puts(&s, "        log.append(\"sm_gt:\\(u)\")\n");
    if (use_fallthrough) buf_puts(&s, "        fallthrough\n");
    buf_puts(&s, "    case (.small, _):\n");
    buf_puts(&s, "        log.append(\"sm_any\")\n");
    buf_puts(&s, "    case (.pair(let n, let s), let x) where n >= 0 && x > 0:\n");
    buf_puts(&s, "        log.append(\"pr_pos:\\(n):\\(s)\")\n");
    buf_puts(&s, "    case (.pair(let n, _), _):\n");
    buf_puts(&s, "        log.append(\"pr_neg:\\(n)\")\n");
    buf_puts(&s, "    case (.flag(true), _):\n");
    buf_puts(&s, "        log.append(\"ft\")\n");
    if (use_fallthrough) buf_puts(&s, "        fallthrough\n");
    buf_puts(&s, "    case (.flag, _):\n");
    buf_puts(&s, "        log.append(\"f_any\")\n");
    if (use_class_payload) {
        buf_puts(&s, "    case (.ref(let r), _):\n");
        buf_puts(&s, "        log.append(\"r:\\(r.id):\\(r.name)\")\n");
    }
    buf_puts(&s, "    case (.none, _):\n");
    buf_puts(&s, "        log.append(\"none\")\n");
    buf_puts(&s, "    }\n");
    buf_puts(&s, "    log.append(\"end\")\n");
    buf_puts(&s, "    return log.joined(separator: \",\")\n}\n\n");

    buf_puts(&s, "@inline(never) func deferLoop(_ n: Int) -> String {\n");
    buf_puts(&s, "    var trace: [String] = []\n");
    buf_puts(&s, "    defer { trace.append(\"out1\") }\n");
    buf_puts(&s, "    defer { trace.append(\"out2\") }\n");
    buf_puts(&s, "    for i in 0..<n {\n");
    buf_puts(&s, "        defer { trace.append(\"l\\(i)a\") }\n");
    buf_puts(&s, "        if i == 2 {\n            defer { trace.append(\"skip\") }\n            continue\n        }\n");
    buf_puts(&s, "        if i == 4 {\n            defer { trace.append(\"brk\") }\n            break\n        }\n");
    buf_puts(&s, "        defer { trace.append(\"l\\(i)b\") }\n");
    buf_puts(&s, "        trace.append(\"b\\(i)\")\n");
    buf_puts(&s, "    }\n");
    buf_puts(&s, "    return trace.joined(separator: \",\")\n}\n\n");

    buf_puts(&s, "func fuzzMain() {\n");
    buf_printf(&m, "fuzzMain()\n");
    buf_printf(&s, "    let k = %d\n", rng_range(r, 0, 10));
    buf_printf(&s, "    let items: [Payload?] = [nil, .none, .small(%d), .small(%d), .pair(%d, \"hi\"), .pair(-3, \"lo\"), .flag(true), .flag(false)%s]\n",
               rng_range(r, 1, 20), rng_range(r, 20, 200), rng_range(r, -5, 15),
               use_class_payload ? ", .ref(RefTag(9, \"ok\"))" : "");
    buf_puts(&s, "    for it in items { print(classify(it, k)) }\n");
    buf_puts(&s, "    let w1 = OptWrap(p: .small(7), b: true, n: .some(.some(42)))\n");
    buf_puts(&s, "    let w2 = OptWrap(p: nil, b: nil, n: .some(nil))\n");
    buf_puts(&s, "    let w3 = OptWrap(p: .none, b: false, n: nil)\n");
    buf_puts(&s, "    for w in [w1, w2, w3] {\n");
    buf_puts(&s, "        let inner = (w.n ?? nil) ?? -1\n");
    buf_puts(&s, "        print(classify(w.p, 3), w.b.map { $0 ? 1 : 0 } ?? -1, inner)\n    }\n");
    buf_printf(&s, "    print(deferLoop(%d))\n", rng_range(r, 3, 6));
    if (use_indirect) {
        buf_printf(&s, "    let e: Expr = .add(.mul(.lit(%d), .lit(%d)), .neg(.lit(%d)))\n",
                   rng_range(r, 2, 12), rng_range(r, 2, 12), rng_range(r, 1, 20));
        buf_puts(&s, "    print(e.eval())\n");
    }
    buf_puts(&s, "}\n");

    prog_add_file(p, "EnumsFlow.swift", buf_take(&s));
    prog_add_file(p, "main.swift", buf_take(&m));
}

/* ------------------------------------------------------------------------- */
/* Category 3: Throwing inits/funcs + _swift_willThrow listener hook         */
/* ------------------------------------------------------------------------- */

static void gen_throws(Program *p, Rng *r) {
    bool is_swift6 = !strcmp(g_opt.mode, "6");
    bool use_large_err = rng_chance(r, 1, 2);
    snprintf(p->subkind, sizeof(p->subkind), "wt_%s_%s",
             is_swift6 ? "s6" : "s5", use_large_err ? "lg" : "sm");

    Buf s = {0}, m = {0};
    if (use_large_err) {
        buf_puts(&s, "struct PlainErr: Error { var a: Int; var b: Int; var c: Int; var d: Int }\n");
    } else {
        buf_puts(&s, "struct PlainErr: Error { var code: Int }\n");
    }
    buf_puts(&s, "enum KindErr: Error { case one, two(Int) }\n");
    buf_puts(&s, "final class ObjErr: Error { let n: Int; init(_ n: Int) { self.n = n } }\n\n");

    const char *mk_plain = use_large_err ? "PlainErr(a: 1, b: 2, c: 3, d: 4)" : "PlainErr(code: 1)";
    buf_printf(&s, "@inline(never) func doPlain() throws { throw %s }\n", mk_plain);
    buf_puts(&s, "@inline(never) func doPass() throws { try doPlain() }\n");
    buf_puts(&s, "@inline(never) func doTwice() throws { do { try doPlain() } catch { throw error } }\n");
    buf_puts(&s, "@inline(never) func doUnmatched() throws { do { try doPlain() } catch is KindErr { print(\"no\") } }\n");
    buf_puts(&s, "@inline(never) func doGeneric<E: Error>(_ e: E) throws { throw e }\n");
    buf_puts(&s, "@inline(never) func doInside(_ e: any Error) -> String { do { throw e } catch { return \"caught\" } }\n");
    buf_puts(&s, "@inline(never) func doRethrows(_ f: () throws -> Void) rethrows { try f() }\n");
    buf_puts(&s, "@inline(never) func makeThrower(_ n: Int) -> () throws -> Void { { throw KindErr.two(n) } }\n");
    buf_puts(&s, "struct ThrowInit {\n    let v: Int\n");
    buf_printf(&s, "    @inline(never) init(_ n: Int) throws {\n        if n > 0 { throw %s }\n        self.v = n\n    }\n}\n", mk_plain);
    buf_puts(&s, "final class ThrowClass {\n    let v: Int\n");
    buf_printf(&s, "    @inline(never) init(_ n: Int) throws {\n        if n > 0 { throw ObjErr(n) }\n        self.v = n\n    }\n}\n");
    buf_puts(&s, "@inline(never) func withDeferThrow(_ flag: Bool) throws -> String {\n");
    buf_puts(&s, "    var log = \"\"\n    defer { log += \"d1\" }\n    if flag { defer { log += \"d2\" }; throw KindErr.one }\n");
    buf_puts(&s, "    return log + \"ok\"\n}\n");
    if (is_swift6) {
        buf_puts(&s, "@available(macOS 15.0, *)\n@inline(never) func doTyped() throws(KindErr) { throw .two(3) }\n");
        buf_puts(&s, "@available(macOS 15.0, *)\n@inline(never) func doTypedObj() throws(ObjErr) { throw ObjErr(4) }\n");
        buf_puts(&s, "@available(macOS 15.0, *)\n@inline(never) func doTypedGen<E: Error>(_ e: E) throws(E) { throw e }\n");
        buf_puts(&s, "@available(macOS 15.0, *)\n@inline(never) func doWidened() throws { try doTyped() }\n");
    }

    /* Driver installs _swift_willThrow and _swift_willThrowTypedImpl hooks */
    buf_puts(&m, "import Foundation\n\n");
    if (is_swift6) buf_puts(&m, "nonisolated(unsafe) var heard = 0\n");
    else buf_puts(&m, "var heard = 0\n");
    buf_puts(&m, "typealias Listener = @convention(c) (UnsafeRawPointer?) -> Void\n");
    buf_puts(&m, "let everywhere = UnsafeMutableRawPointer(bitPattern: -2)\n");
    buf_puts(&m, "for name in [\"_swift_willThrow\", \"_swift_willThrowTypedImpl\"] {\n");
    buf_puts(&m, "    guard let slot = dlsym(everywhere, name) else { continue }\n");
    buf_puts(&m, "    slot.assumingMemoryBound(to: Listener?.self).pointee = { _ in heard += 1 }\n}\n\n");
    buf_puts(&m, "func told(_ label: String, _ body: () -> Void) {\n");
    buf_puts(&m, "    heard = 0\n    body()\n    print(label, heard)\n}\n\n");
    buf_puts(&m, "told(\"plain\") { try? doPlain() }\n");
    buf_puts(&m, "told(\"pass\") { try? doPass() }\n");
    buf_puts(&m, "told(\"twice\") { try? doTwice() }\n");
    buf_puts(&m, "told(\"unmatched\") { try? doUnmatched() }\n");
    buf_printf(&m, "told(\"generic\") { try? doGeneric(%s) }\n", mk_plain);
    buf_puts(&m, "told(\"inside\") { print(doInside(KindErr.one)) }\n");
    buf_puts(&m, "told(\"rethrows_t\") { try? doRethrows(makeThrower(1)) }\n");
    buf_puts(&m, "told(\"rethrows_ok\") { doRethrows { } }\n");
    buf_printf(&m, "told(\"init_t\") { _ = try? ThrowInit(%d) }\n", rng_range(r, 1, 9));
    buf_puts(&m, "told(\"init_ok\") { _ = try? ThrowInit(0) }\n");
    buf_printf(&m, "told(\"cinit_t\") { _ = try? ThrowClass(%d) }\n", rng_range(r, 1, 9));
    buf_puts(&m, "told(\"cinit_ok\") { _ = try? ThrowClass(0) }\n");
    buf_puts(&m, "told(\"defer_t\") { _ = try? withDeferThrow(true) }\n");
    buf_puts(&m, "told(\"defer_ok\") { print((try? withDeferThrow(false)) ?? \"err\") }\n");
    if (is_swift6) {
        buf_puts(&m, "if #available(macOS 15.0, *) {\n");
        buf_puts(&m, "    told(\"typed\") { try? doTyped() }\n");
        buf_puts(&m, "    told(\"typed_obj\") { try? doTypedObj() }\n");
        buf_printf(&m, "    told(\"typed_gen\") { try? doTypedGen(%s) }\n", mk_plain);
        buf_puts(&m, "    told(\"widened\") { try? doWidened() }\n");
        buf_puts(&m, "}\n");
    }

    prog_add_file(p, "Throwing.swift", buf_take(&s));
    prog_add_file(p, "main.swift", buf_take(&m));
}

/* ------------------------------------------------------------------------- */
/* Category 4: Closures, captures, inout, CoW, integer/overflow arithmetic   */
/* ------------------------------------------------------------------------- */

static void gen_closures_cow(Program *p, Rng *r) {
    bool use_cow = rng_chance(r, 4, 5);
    bool use_arith = rng_chance(r, 4, 5);
    snprintf(p->subkind, sizeof(p->subkind), "%s_%s",
             use_cow ? "cow" : "cl", use_arith ? "arith" : "io");

    Buf s = {0}, m = {0};
    buf_puts(&s, "final class CowBuf {\n    var data: [Int]\n");
    buf_puts(&s, "    init(_ data: [Int]) { self.data = data }\n}\n\n");
    buf_puts(&s, "struct CowVec {\n    var buf: CowBuf\n    var copies: Int = 0\n");
    buf_puts(&s, "    init(_ xs: [Int]) { self.buf = CowBuf(xs) }\n");
    buf_puts(&s, "    mutating func set(_ idx: Int, _ val: Int) {\n");
    buf_puts(&s, "        if !isKnownUniquelyReferenced(&buf) {\n");
    buf_puts(&s, "            buf = CowBuf(buf.data)\n            copies += 1\n        }\n");
    buf_puts(&s, "        buf.data[idx] = val\n    }\n");
    buf_puts(&s, "    func summary() -> String { \"c=\\(copies):\\(buf.data)\" }\n}\n\n");

    buf_puts(&s, "@inline(never) func makeCounter(_ start: Int, _ step: Int) -> (() -> Int, (Int) -> Void) {\n");
    buf_puts(&s, "    var acc = start\n");
    buf_puts(&s, "    let inc: () -> Int = { acc = acc &+ step; return acc }\n");
    buf_puts(&s, "    let add: (Int) -> Void = { delta in acc = acc &+ delta }\n");
    buf_puts(&s, "    return (inc, add)\n}\n\n");

    buf_puts(&s, "@inline(never) func bumpInout(_ x: inout Int, _ y: inout Int) {\n");
    buf_puts(&s, "    let tmp = x &+ y\n    x = y &- 1\n    y = tmp &* 2\n}\n\n");

    buf_puts(&s, "struct Observed {\n");
    buf_puts(&s, "    var log: [String] = []\n");
    buf_puts(&s, "    var val: Int = 0 {\n");
    buf_puts(&s, "        willSet { log.append(\"w\\(newValue)\") }\n");
    buf_puts(&s, "        didSet { log.append(\"d\\(oldValue)->\\(val)\") }\n    }\n");
    buf_puts(&s, "    var doubled: Int {\n        get { val &* 2 }\n        set { val = newValue / 2 }\n    }\n}\n\n");

    buf_puts(&s, "@inline(never) func arithMix(_ a: Int, _ b: Int) -> String {\n");
    buf_puts(&s, "    let i8a = Int8(truncatingIfNeeded: a)\n    let i8b = Int8(truncatingIfNeeded: b)\n");
    buf_puts(&s, "    let u8a = UInt8(truncatingIfNeeded: a)\n    let u8b = UInt8(truncatingIfNeeded: b)\n");
    buf_puts(&s, "    let w1 = Int.max &+ (a & 7)\n");
    buf_puts(&s, "    let w2 = Int.min &- (b & 7)\n");
    buf_puts(&s, "    let w3 = a &* b\n");
    buf_puts(&s, "    let sh = (a & 0xff) << (b & 5)\n");
    buf_puts(&s, "    let dv = (b == 0 ? 1 : a / b)\n");
    buf_puts(&s, "    let rm = (b == 0 ? 0 : a % b)\n");
    buf_puts(&s, "    let bits = (a ^ b) | (~(a & b) & 0x5555)\n");
    buf_puts(&s, "    return \"\\(i8a &+ i8b),\\(u8a &- u8b),\\(w1),\\(w2),\\(w3),\\(sh),\\(dv),\\(rm),\\(bits)\"\n}\n\n");

    buf_puts(&s, "func fuzzMain() {\n");
    buf_printf(&m, "fuzzMain()\n");
    buf_printf(&s, "    let (inc, add) = makeCounter(%d, %d)\n", rng_range(r, -20, 20), rng_range(r, 1, 7));
    buf_printf(&s, "    print(inc(), inc())\n    add(%d)\n    print(inc())\n", rng_range(r, -10, 30));

    buf_printf(&s, "    var p = %d\n    var q = %d\n    bumpInout(&p, &q)\n    print(p, q)\n",
               rng_range(r, -50, 50), rng_range(r, -50, 50));

    buf_puts(&s, "    var ob = Observed()\n");
    buf_printf(&s, "    ob.val = %d\n    bumpInout(&ob.doubled, &p)\n    print(ob.val, p, ob.log)\n",
               rng_range(r, 2, 20));

    if (use_cow) {
        buf_puts(&s, "    var v1 = CowVec([1, 2, 3, 4])\n");
        buf_printf(&s, "    v1.set(0, %d)\n", rng_range(r, 10, 99));
        buf_puts(&s, "    var v2 = v1\n");
        buf_printf(&s, "    v2.set(1, %d)\n", rng_range(r, 100, 199));
        buf_printf(&s, "    v1.set(2, %d)\n", rng_range(r, 200, 299));
        buf_puts(&s, "    print(v1.summary(), v2.summary())\n");

        buf_puts(&s, "    var a1 = [1, 2, 3]\n    let a2 = a1\n    a1.append(4)\n");
        buf_puts(&s, "    print(a1, a2)\n");
    }
    if (use_arith) {
        buf_printf(&s, "    print(arithMix(%d, %d))\n", rng_range(r, -1000, 1000), rng_range(r, -100, 100));
        buf_printf(&s, "    print(arithMix(%d, %d))\n", rng_range(r, -50, 50), rng_range(r, 1, 13));
    }
    buf_puts(&s, "    let nums = [1, 2, 3, 4, 5, 6]\n");
    buf_printf(&s, "    let f = nums.filter { $0 > %d }.map { $0 &* 3 }.reduce(0, &+)\n    print(f)\n",
               rng_range(r, 1, 4));
    buf_puts(&s, "}\n");

    prog_add_file(p, "ClosuresCow.swift", buf_take(&s));
    prog_add_file(p, "main.swift", buf_take(&m));
}

/* ------------------------------------------------------------------------- */
/* Category 5: Intentionally invalid Swift programs                          */
/* ------------------------------------------------------------------------- */

static void gen_invalid(Program *p, Rng *r) {
    p->expect_invalid = true;
    int kind = rng_range(r, 0, 12);
    Buf a = {0}, b = {0};
    switch (kind) {
    case 0:
        snprintf(p->subkind, sizeof(p->subkind), "type_mismatch");
        buf_printf(&a, "struct OkHelper { var v: Int = %d }\n", rng_range(r, 1, 99));
        if (rng_chance(r, 1, 2)) {
            buf_puts(&a, "func badType(_ flag: Bool) -> Int {\n");
            buf_puts(&a, "    let x: Int = \"not_an_int\"\n");
            buf_puts(&a, "    return flag ? x : 1\n}\n");
        } else {
            buf_puts(&a, "func takeInt(_ v: Int) -> Int { v + 1 }\n");
            buf_puts(&a, "func badCall() -> Int { takeInt(\"wrong\") }\n");
        }
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 1: {
        bool is_fp = rng_chance(r, 1, 2);
        snprintf(p->subkind, sizeof(p->subkind), "%s_leak", is_fp ? "fileprivate" : "private");
        if (is_fp) {
            buf_puts(&a, "struct Holder {\n    fileprivate var secret: Int = 42\n");
            buf_puts(&a, "    fileprivate func reveal() -> Int { secret }\n}\n");
            buf_puts(&b, "func leak(_ h: Holder) -> Int { h.secret + h.reveal() }\n");
            prog_add_file(p, "FileA.swift", buf_take(&a));
            prog_add_file(p, "FileB.swift", buf_take(&b));
        } else {
            buf_puts(&a, "struct Vault {\n    private var pin: Int = 1234\n");
            buf_puts(&a, "    private init(pin: Int) { self.pin = pin }\n}\n");
            buf_puts(&a, "func steal(_ v: Vault) -> Int { v.pin }\n");
            prog_add_file(p, "Bad.swift", buf_take(&a));
        }
        break;
    }
    case 2:
        snprintf(p->subkind, sizeof(p->subkind), "bad_opaque");
        if (rng_chance(r, 1, 2)) {
            buf_puts(&a, "func badOpaque(_ flag: Bool) -> some Equatable {\n");
            buf_puts(&a, "    if flag { return 1 }\n    return \"two\"\n}\n");
        } else {
            buf_puts(&a, "func makeOp() -> some Equatable { 7 }\n");
            buf_puts(&a, "func assignBad() -> Int {\n    let x: Int = makeOp()\n    return x\n}\n");
        }
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 3:
        snprintf(p->subkind, sizeof(p->subkind), "bad_available");
        buf_puts(&a, "@available(macOS 99.0, *)\nfunc futureOnly() -> Int { 77 }\n");
        if (rng_chance(r, 1, 2)) {
            buf_puts(&a, "func callFuture() -> Int { futureOnly() }\n");
        } else {
            buf_puts(&a, "func callFutureGuarded() -> Int {\n");
            buf_puts(&a, "    if #available(macOS 12.0, *) { return futureOnly() }\n");
            buf_puts(&a, "    return 0\n}\n");
        }
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 4:
        snprintf(p->subkind, sizeof(p->subkind), "missing_conformance");
        buf_puts(&a, "protocol Need {\n    func run(_ x: Int) -> String\n}\n");
        buf_puts(&a, "struct Incomplete: Need {\n    var k: Int = 1\n}\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 5:
        snprintf(p->subkind, sizeof(p->subkind), "immutable_assign");
        buf_puts(&a, "struct Counter {\n    var n: Int = 0\n    mutating func inc() { n += 1 }\n}\n");
        buf_puts(&a, "func mutateLet() {\n    let c = Counter()\n    c.inc()\n}\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 6:
        snprintf(p->subkind, sizeof(p->subkind), "bad_switch_or_try");
        if (rng_chance(r, 1, 2)) {
            buf_puts(&a, "enum Tri { case a, b, c }\n");
            buf_puts(&a, "func missCase(_ t: Tri) -> Int {\n    switch t {\n    case .a: return 1\n    case .b: return 2\n    }\n}\n");
        } else {
            buf_puts(&a, "enum E: Error { case fail }\n");
            buf_puts(&a, "func boom() throws { throw E.fail }\n");
            buf_puts(&a, "func forgotTry() { boom() }\n");
        }
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 7:
        snprintf(p->subkind, sizeof(p->subkind), "bad_override");
        buf_puts(&a, "class Base { func work(_ n: Int) -> Int { n } }\n");
        buf_puts(&a, "class Sub: Base { func work(_ n: Int) -> Int { n + 1 } }\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 8:
        snprintf(p->subkind, sizeof(p->subkind), "private_sig_leak");
        buf_puts(&a, "private struct Hidden { var x: Int }\n");
        buf_puts(&a, "func expose() -> Hidden { Hidden(x: 1) }\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 9:
        snprintf(p->subkind, sizeof(p->subkind), "bad_optional_use");
        buf_puts(&a, "func takeVal(_ x: Int) -> Int { x + 2 }\n");
        buf_puts(&a, "func passOpt(_ o: Int?) -> Int { takeVal(o) }\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 10:
        snprintf(p->subkind, sizeof(p->subkind), "dup_property");
        buf_puts(&a, "struct Dup {\n    var x: Int = 1\n    var x: String = \"a\"\n}\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    case 11:
        snprintf(p->subkind, sizeof(p->subkind), "bad_return");
        if (rng_chance(r, 1, 2)) {
            buf_puts(&a, "func retVoid() { return 42 }\n");
        } else {
            buf_puts(&a, "func missRet(_ flag: Bool) -> Int {\n    if flag { return 1 }\n}\n");
        }
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    default:
        snprintf(p->subkind, sizeof(p->subkind), "bad_inout_let");
        buf_puts(&a, "func swapOne(_ x: inout Int) { x += 1 }\n");
        buf_puts(&a, "func badInout() {\n    let v = 5\n    swapOne(&v)\n}\n");
        prog_add_file(p, "Bad.swift", buf_take(&a));
        break;
    }
}

static Program generate_program(int idx) {
    Program p = {.main_idx = -1, .idx = idx};
    Rng r;
    uint64_t pseed = g_opt.seed ^ ((uint64_t)(idx + 1) * 0x9e3779b97f4a7c15ull);
    rng_seed(&r, pseed, (uint64_t)idx);
    p.seed = pseed;

    Category cat;
    if (g_opt.only_cat >= 0 && g_opt.only_cat < CAT_COUNT) {
        cat = (Category)g_opt.only_cat;
    } else {
        /* Balanced distribution across all 6 categories (invalid ~18%, valid ~82%) */
        static const Category deck[11] = {
            CAT_FTLC, CAT_FTLC,
            CAT_GENERICS, CAT_GENERICS,
            CAT_ENUMS_FLOW, CAT_ENUMS_FLOW,
            CAT_THROWS, CAT_THROWS,
            CAT_CLOSURES_COW,
            CAT_INVALID, CAT_INVALID,
        };
        cat = deck[idx % 11];
    }
    p.cat = cat;
    switch (cat) {
    case CAT_FTLC:         gen_ftlc(&p, &r); break;
    case CAT_GENERICS:     gen_generics(&p, &r); break;
    case CAT_ENUMS_FLOW:   gen_enums_flow(&p, &r); break;
    case CAT_THROWS:       gen_throws(&p, &r); break;
    case CAT_CLOSURES_COW: gen_closures_cow(&p, &r); break;
    case CAT_INVALID:      gen_invalid(&p, &r); break;
    default: die("bad category");
    }
    return p;
}

/* ------------------------------------------------------------------------- */
/* Differential oracle                                                       */
/* ------------------------------------------------------------------------- */

typedef enum {
    VERDICT_VALID_PASS = 0,
    VERDICT_INVALID_REJECTED,
    VERDICT_HONEST_REFUSED,
    VERDICT_WRONG_CODE,
    VERDICT_FALSE_ACCEPT,
    VERDICT_FALSE_REJECT,
    VERDICT_LINK_FAIL,
    VERDICT_CRASH,
    VERDICT_TIMEOUT,
    VERDICT_GEN_SKIP,
    VERDICT_COUNT,
} Verdict;

static const char *const VERDICT_NAMES[VERDICT_COUNT] = {
    "valid_pass", "invalid_rejected", "honest_refused", "wrong_code",
    "false_accept", "false_reject", "link_fail", "crash", "timeout", "gen_skip"
};

static bool is_bug_verdict(Verdict v) {
    return v == VERDICT_WRONG_CODE || v == VERDICT_FALSE_ACCEPT ||
           v == VERDICT_FALSE_REJECT || v == VERDICT_LINK_FAIL ||
           v == VERDICT_CRASH || v == VERDICT_TIMEOUT;
}

typedef struct {
    Verdict verdict;
    int stock_status;
    int rapidc_status;
    int stock_run_exit;
    int our_run_exit;
    char detail[512];
    char *stock_out;
    char *our_out;
    char *rapidc_err;
} EvalRes;

static void eval_res_free(EvalRes *e) {
    f_free(e->stock_out);
    f_free(e->our_out);
    f_free(e->rapidc_err);
    e->stock_out = nullptr;
    e->our_out = nullptr;
    e->rapidc_err = nullptr;
}

static bool link_objects(const char *const *objs, int n_objs, const char *out_bin,
                         int timeout_sec, char *err_buf, size_t err_cap) {
    const char *argv[96];
    int argc = 0;
    if (g_opt.use_direct_ld) {
        for (int i = 0; i < g_opt.link_argc && argc < 92; i++) {
            if (i == g_opt.link_objs_idx) {
                for (int j = 0; j < n_objs && argc < 92; j++) argv[argc++] = objs[j];
            } else if (i == g_opt.link_out_idx) {
                argv[argc++] = out_bin;
            } else {
                argv[argc++] = g_opt.link_argv[i];
            }
        }
    } else {
        argv[argc++] = g_opt.swiftc;
        argv[argc++] = "-target";
        argv[argc++] = "arm64-apple-macosx15.0";
        argv[argc++] = "-sdk";
        argv[argc++] = g_opt.sdk_path;
        for (int j = 0; j < n_objs && argc < 90; j++) argv[argc++] = objs[j];
        argv[argc++] = "-o";
        argv[argc++] = out_bin;
    }
    argv[argc] = nullptr;
    RunRes r = run_cmd(argv, nullptr, timeout_sec);
    bool ok = (r.status == 0 && file_exists_nonempty(out_bin));
    if (!ok && err_buf && err_cap) {
        snprintf(err_buf, err_cap, "link status %d: %.240s", r.status, r.err ? r.err : "");
    }
    run_res_free(&r);
    return ok;
}

static bool parse_one_report_has_source_error(const char *path) {
    char *txt = read_text_file(path, nullptr);
    if (!txt) return false;
    bool found = false;
    char *save = nullptr;
    for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
        /* format: file\tstage\twhy\tcap\tline\tcol\tplace\ttext */
        char *f0 = strchr(line, '\t');
        if (!f0) continue;
        char *f1 = strchr(f0 + 1, '\t');
        if (!f1) continue;
        char *f2 = strchr(f1 + 1, '\t');
        if (!f2) continue;
        size_t len = (size_t)(f2 - (f1 + 1));
        if (len == 6 && !strncmp(f1 + 1, "source", 6)) {
            found = true;
            break;
        }
    }
    f_free(txt);
    return found;
}

static void clean_detail(char *dst, size_t cap, const char *src) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 1 < cap; i++) {
        char c = src[i];
        dst[j++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
    dst[j] = '\0';
}

static EvalRes eval_program(const Program *p, const char *work_dir, bool use_opt) {
    EvalRes er = {.verdict = VERDICT_GEN_SKIP, .stock_status = -1, .rapidc_status = -1};
    rm_rf(work_dir);
    mkdir_p(work_dir);

    char src_paths[MAX_PROG_FILES][1024];
    char stock_objs[MAX_PROG_FILES][1024];
    char our_objs[MAX_PROG_FILES][1024];

    for (int i = 0; i < p->nfiles; i++) {
        snprintf(src_paths[i], sizeof(src_paths[i]), "%s/%s", work_dir, p->files[i].name);
        snprintf(stock_objs[i], sizeof(stock_objs[i]), "%s/stock_%d.o", work_dir, i);
        snprintf(our_objs[i], sizeof(our_objs[i]), "%s/our_%d.o", work_dir, i);
        write_text_file(src_paths[i], p->files[i].code, p->files[i].len);
    }

    /* 1. Build output-file-map.json for stock swiftc */
    char map_path[1024];
    snprintf(map_path, sizeof(map_path), "%s/map.json", work_dir);
    Buf map = {0};
    buf_puts(&map, "{\n");
    for (int i = 0; i < p->nfiles; i++) {
        if (i) buf_puts(&map, ",\n");
        buf_printf(&map, "  \"%s\": { \"object\": \"%s\" }", src_paths[i], stock_objs[i]);
    }
    buf_puts(&map, "\n}\n");
    write_text_file(map_path, map.data, map.len);
    buf_free(&map);

    const char *s_argv[48];
    int s_argc = 0;
    s_argv[s_argc++] = g_opt.swiftc;
    s_argv[s_argc++] = "-module-name";
    s_argv[s_argc++] = "FuzzMod";
    s_argv[s_argc++] = "-swift-version";
    s_argv[s_argc++] = g_opt.mode;
    s_argv[s_argc++] = use_opt ? "-O" : "-Onone";
    s_argv[s_argc++] = "-target";
    s_argv[s_argc++] = "arm64-apple-macosx15.0";
    s_argv[s_argc++] = "-sdk";
    s_argv[s_argc++] = g_opt.sdk_path;
    if (p->main_idx < 0) s_argv[s_argc++] = "-parse-as-library";
    s_argv[s_argc++] = "-emit-object";
    s_argv[s_argc++] = "-output-file-map";
    s_argv[s_argc++] = map_path;
    for (int i = 0; i < p->nfiles; i++) s_argv[s_argc++] = src_paths[i];
    s_argv[s_argc] = nullptr;

    RunRes sr = run_cmd(s_argv, work_dir, g_opt.timeout_sec);
    er.stock_status = sr.status;
    bool stock_ok = (sr.status == 0);
    for (int i = 0; i < p->nfiles && stock_ok; i++) {
        if (!file_exists_nonempty(stock_objs[i])) stock_ok = false;
    }

    if (sr.status == RUN_TIMEOUT || sr.status == RUN_MEM_LIMIT) {
        snprintf(er.detail, sizeof(er.detail), "stock swiftc limit (%d)", sr.status);
        run_res_free(&sr);
        er.verdict = VERDICT_GEN_SKIP;
        return er;
    }
    if (p->expect_invalid && stock_ok) {
        snprintf(er.detail, sizeof(er.detail), "intended-invalid program accepted by swiftc");
        run_res_free(&sr);
        er.verdict = VERDICT_GEN_SKIP;
        return er;
    }
    if (!p->expect_invalid && !stock_ok) {
        clean_detail(er.detail, sizeof(er.detail), sr.err);
        run_res_free(&sr);
        er.verdict = VERDICT_GEN_SKIP;
        return er;
    }
    run_res_free(&sr);

    /* 2. If valid, link and run stock executable */
    char stock_bin[1024];
    snprintf(stock_bin, sizeof(stock_bin), "%s/stock_bin", work_dir);
    if (stock_ok && p->main_idx >= 0) {
        const char *objs[MAX_PROG_FILES];
        for (int i = 0; i < p->nfiles; i++) objs[i] = stock_objs[i];
        char lerr[300] = {0};
        if (!link_objects(objs, p->nfiles, stock_bin, g_opt.timeout_sec, lerr, sizeof(lerr))) {
            clean_detail(er.detail, sizeof(er.detail), lerr);
            er.verdict = VERDICT_GEN_SKIP;
            return er;
        }
        RunRes srun = run_cmd((const char *[]){stock_bin, nullptr}, work_dir, g_opt.run_timeout_sec);
        if (srun.status < 0) {
            snprintf(er.detail, sizeof(er.detail), "stock binary failed (%d)", srun.status);
            run_res_free(&srun);
            er.verdict = VERDICT_GEN_SKIP;
            return er;
        }
        er.stock_run_exit = srun.status;
        er.stock_out = f_strdup(srun.out);
        run_res_free(&srun);
    }

    /* 3. Build batch.tsv for rapidc_v6 (all non-main files) */
    char batch_path[1024], report_path[1024];
    snprintf(batch_path, sizeof(batch_path), "%s/batch.tsv", work_dir);
    snprintf(report_path, sizeof(report_path), "%s/one.tsv", work_dir);
    Buf batch = {0};
    int subj_idx[MAX_PROG_FILES];
    int n_subj = 0;
    for (int i = 0; i < p->nfiles; i++) {
        if (i == p->main_idx) continue;
        subj_idx[n_subj++] = i;
        buf_printf(&batch, "%s\t%s\n", src_paths[i], our_objs[i]);
    }
    write_text_file(batch_path, batch.data, batch.len);
    buf_free(&batch);

    const char *r_argv[32];
    int r_argc = 0;
    r_argv[r_argc++] = g_opt.rapidc;
    r_argv[r_argc++] = "--batch";
    r_argv[r_argc++] = batch_path;
    r_argv[r_argc++] = "--target";
    r_argv[r_argc++] = "macos";
    r_argv[r_argc++] = "--minos";
    r_argv[r_argc++] = "15.0";
    r_argv[r_argc++] = "--sdk";
    r_argv[r_argc++] = "27.0";
    r_argv[r_argc++] = "--module-name";
    r_argv[r_argc++] = "FuzzMod";
    r_argv[r_argc++] = "-swift-version";
    r_argv[r_argc++] = g_opt.mode;
    if (use_opt) r_argv[r_argc++] = "-O";
    r_argv[r_argc++] = "--sdk-image";
    r_argv[r_argc++] = g_opt.sdk_image;
    r_argv[r_argc++] = "-sdk";
    r_argv[r_argc++] = g_opt.sdk_path;
    r_argv[r_argc++] = "-parse-as-library";
    r_argv[r_argc++] = "--one=only";
    r_argv[r_argc++] = "--one-open=all";
    char rep_opt[1100];
    snprintf(rep_opt, sizeof(rep_opt), "--one-report=%s", report_path);
    r_argv[r_argc++] = rep_opt;
    r_argv[r_argc] = nullptr;

    RunRes rr = run_cmd(r_argv, work_dir, g_opt.timeout_sec);
    er.rapidc_status = rr.status;
    er.rapidc_err = f_strdup(rr.err ? rr.err : "");

    if (rr.status == RUN_TIMEOUT || rr.status == RUN_MEM_LIMIT) {
        snprintf(er.detail, sizeof(er.detail), "rapidc %s", rr.status == RUN_TIMEOUT ? "timeout" : "mem_limit");
        run_res_free(&rr);
        er.verdict = VERDICT_TIMEOUT;
        return er;
    }
    if (rr.status == RUN_STOPPED) {
        run_res_free(&rr);
        er.verdict = VERDICT_GEN_SKIP;
        return er;
    }
    if (rr.status < 0) {
        snprintf(er.detail, sizeof(er.detail), "rapidc killed by signal %d: %.180s", -rr.status, rr.err);
        run_res_free(&rr);
        er.verdict = VERDICT_CRASH;
        return er;
    }
    if (rr.status != 0) {
        snprintf(er.detail, sizeof(er.detail), "rapidc unexpected exit %d: %.200s", rr.status, rr.err);
        run_res_free(&rr);
        er.verdict = VERDICT_CRASH;
        return er;
    }

    /* Parse batch stdout protocol: OK\t<path> or FALLBACK\t<path>\t<why> */
    bool file_ok[MAX_PROG_FILES] = {false};
    bool file_fb[MAX_PROG_FILES] = {false};
    char fb_why[256] = {0};
    int seen = 0;
    bool proto_err = false;
    char *copy = f_strdup(rr.out);
    char *save = nullptr;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
        char *tab1 = strchr(line, '\t');
        if (!tab1) continue;
        *tab1++ = '\0';
        bool is_ok = !strcmp(line, "OK");
        bool is_fb = !strcmp(line, "FALLBACK");
        if (!is_ok && !is_fb) continue;
        char *tab2 = strchr(tab1, '\t');
        if (tab2) *tab2++ = '\0';
        if (seen >= n_subj || strcmp(tab1, src_paths[subj_idx[seen]]) != 0) {
            proto_err = true;
            break;
        }
        if (is_fb) {
            if (!tab2 || !*tab2) { proto_err = true; break; }
            file_fb[seen] = true;
            if (!fb_why[0]) clean_detail(fb_why, sizeof(fb_why), tab2);
        } else {
            if (tab2 != nullptr) { proto_err = true; break; }
            file_ok[seen] = true;
        }
        seen++;
    }
    f_free(copy);
    run_res_free(&rr);

    if (proto_err || seen != n_subj) {
        snprintf(er.detail, sizeof(er.detail), "rapidc bad batch protocol (seen %d/%d)", seen, n_subj);
        er.verdict = VERDICT_CRASH;
        return er;
    }

    bool any_fb = false;
    for (int k = 0; k < n_subj; k++) {
        if (file_fb[k]) any_fb = true;
        if (file_ok[k] && !file_exists_nonempty(our_objs[subj_idx[k]])) {
            snprintf(er.detail, sizeof(er.detail), "rapidc emitted OK without valid object");
            er.verdict = VERDICT_CRASH;
            return er;
        }
    }

    bool has_src_err = parse_one_report_has_source_error(report_path);

    /* Case A: Invalid program (swiftc rejected it) */
    if (!stock_ok) {
        if (!any_fb) {
            snprintf(er.detail, sizeof(er.detail), "rapidc accepted invalid program (%s)", p->subkind);
            er.verdict = VERDICT_FALSE_ACCEPT;
        } else if (has_src_err) {
            snprintf(er.detail, sizeof(er.detail), "rejected: %s", fb_why);
            er.verdict = VERDICT_INVALID_REJECTED;
        } else {
            snprintf(er.detail, sizeof(er.detail), "refused: %s", fb_why);
            er.verdict = VERDICT_HONEST_REFUSED;
        }
        return er;
    }

    /* Case B: Valid program (swiftc compiled & ran it) */
    if (any_fb) {
        if (has_src_err) {
            snprintf(er.detail, sizeof(er.detail), "false_reject: %s", fb_why);
            er.verdict = VERDICT_FALSE_REJECT;
        } else {
            snprintf(er.detail, sizeof(er.detail), "refused: %s", fb_why);
            er.verdict = VERDICT_HONEST_REFUSED;
        }
        return er;
    }

    /* Link our objects with stock main.o */
    char our_bin[1024];
    snprintf(our_bin, sizeof(our_bin), "%s/our_bin", work_dir);
    const char *objs[MAX_PROG_FILES];
    for (int i = 0; i < p->nfiles; i++) {
        objs[i] = (i == p->main_idx) ? stock_objs[i] : our_objs[i];
    }
    char lerr[300] = {0};
    if (!link_objects(objs, p->nfiles, our_bin, g_opt.timeout_sec, lerr, sizeof(lerr))) {
        clean_detail(er.detail, sizeof(er.detail), lerr);
        er.verdict = VERDICT_LINK_FAIL;
        return er;
    }

    RunRes orun = run_cmd((const char *[]){our_bin, nullptr}, work_dir, g_opt.run_timeout_sec);
    if (orun.status == RUN_TIMEOUT || orun.status == RUN_MEM_LIMIT) {
        snprintf(er.detail, sizeof(er.detail), "our binary %s", orun.status == RUN_TIMEOUT ? "timeout" : "mem_limit");
        run_res_free(&orun);
        er.verdict = VERDICT_TIMEOUT;
        return er;
    }
    er.our_run_exit = orun.status;
    er.our_out = f_strdup(orun.out ? orun.out : "");
    run_res_free(&orun);

    if (er.our_run_exit < 0) {
        snprintf(er.detail, sizeof(er.detail), "our binary crashed sig=%d", -er.our_run_exit);
        er.verdict = VERDICT_WRONG_CODE;
        return er;
    }
    if (er.our_run_exit != er.stock_run_exit) {
        snprintf(er.detail, sizeof(er.detail), "exit mismatch stock=%d ours=%d", er.stock_run_exit, er.our_run_exit);
        er.verdict = VERDICT_WRONG_CODE;
        return er;
    }
    if (strcmp(er.stock_out ? er.stock_out : "", er.our_out ? er.our_out : "") != 0) {
        snprintf(er.detail, sizeof(er.detail), "stdout mismatch");
        er.verdict = VERDICT_WRONG_CODE;
        return er;
    }
    er.verdict = VERDICT_VALID_PASS;
    return er;
}

/* ------------------------------------------------------------------------- */
/* Auto-delta-shrinker (ddmin over lines with balanced-chunk first pass)     */
/* ------------------------------------------------------------------------- */

static char *remove_line_range(const char *code, size_t len, int start, int end) {
    Buf b = {0};
    int line = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && code[nl] != '\n') nl++;
        size_t next = (nl < len) ? nl + 1 : nl;
        if (line < start || line >= end) buf_putn(&b, code + pos, next - pos);
        pos = next;
        line++;
    }
    return buf_take(&b);
}

static int count_str_lines(const char *code, size_t len) {
    int n = 0;
    for (size_t i = 0; i < len; i++) if (code[i] == '\n') n++;
    if (len > 0 && code[len - 1] != '\n') n++;
    return n;
}

static Program shrink_program(const Program *orig, Verdict target, const char *work_dir,
                              bool use_opt, int *out_probes) {
    Program cur = prog_clone(orig);
    int probes = 0;
    int budget = g_opt.max_shrink;

    for (int fi = 0; fi < cur.nfiles && probes < budget && !g_stopping; fi++) {
        int n = count_str_lines(cur.files[fi].code, cur.files[fi].len);
        if (n <= 2) continue;

        /* ddmin: try removing chunks of size gran = n/2, n/4, ..., 1 */
        int gran = n / 2;
        if (gran < 1) gran = 1;
        while (gran >= 1 && probes < budget && !g_stopping) {
            bool progress = false;
            int idx = 0;
            while (idx < n && probes < budget && !g_stopping) {
                int end = idx + gran;
                if (end > n) end = n;
                if (end - idx == n) { idx = end; continue; }

                char *old_code = cur.files[fi].code;
                size_t old_len = cur.files[fi].len;
                char *cand_code = remove_line_range(old_code, old_len, idx, end);
                cur.files[fi].code = cand_code;
                cur.files[fi].len = strlen(cand_code);

                EvalRes ev = eval_program(&cur, work_dir, use_opt);
                probes++;
                bool keep = (ev.verdict == target);
                eval_res_free(&ev);

                if (keep) {
                    f_free(old_code);
                    n = count_str_lines(cur.files[fi].code, cur.files[fi].len);
                    progress = true;
                    /* keep idx same because lines shifted down */
                } else {
                    f_free(cand_code);
                    cur.files[fi].code = old_code;
                    cur.files[fi].len = old_len;
                    idx = end;
                }
            }
            if (gran == 1 && !progress) break;
            if (!progress) gran /= 2;
        }
    }

    if (out_probes) *out_probes = probes;
    return cur;
}

/* ------------------------------------------------------------------------- */
/* Artifact saving                                                           */
/* ------------------------------------------------------------------------- */

static void save_repro(const Program *orig, const Program *minp, const EvalRes *ev,
                       int shrink_probes, bool use_opt, int repro_id) {
    char dir[1024], odir[1024], mdir[1024], meta[1024];
    snprintf(dir, sizeof(dir), "%s/repro_%04d_%s_%s",
             g_opt.out_dir, repro_id, CAT_NAMES[orig->cat], VERDICT_NAMES[ev->verdict]);
    snprintf(odir, sizeof(odir), "%s/orig", dir);
    snprintf(mdir, sizeof(mdir), "%s/min", dir);
    mkdir_p(odir);
    mkdir_p(mdir);

    for (int i = 0; i < orig->nfiles; i++) {
        char pth[1100];
        snprintf(pth, sizeof(pth), "%s/%s", odir, orig->files[i].name);
        write_text_file(pth, orig->files[i].code, orig->files[i].len);
    }
    for (int i = 0; i < minp->nfiles; i++) {
        char pth[1100];
        snprintf(pth, sizeof(pth), "%s/%s", mdir, minp->files[i].name);
        write_text_file(pth, minp->files[i].code, minp->files[i].len);
    }

    snprintf(meta, sizeof(meta), "%s/meta.txt", dir);
    Buf b = {0};
    buf_printf(&b, "idx=%d\nseed=%llu\ncategory=%s\nsubkind=%s\nmode=%s\nopt=%d\n",
               orig->idx, (unsigned long long)orig->seed, CAT_NAMES[orig->cat],
               orig->subkind, g_opt.mode, use_opt ? 1 : 0);
    buf_printf(&b, "verdict=%s\ndetail=%s\n", VERDICT_NAMES[ev->verdict], ev->detail);
    buf_printf(&b, "stock_compile=%d\nrapidc_compile=%d\n", ev->stock_status, ev->rapidc_status);
    buf_printf(&b, "stock_exit=%d\nour_exit=%d\n", ev->stock_run_exit, ev->our_run_exit);
    buf_printf(&b, "orig_lines=%d\nmin_lines=%d\nshrink_probes=%d\n",
               prog_line_count(orig), prog_line_count(minp), shrink_probes);
    if (ev->stock_out) buf_printf(&b, "\n--- stock stdout ---\n%s\n", ev->stock_out);
    if (ev->our_out) buf_printf(&b, "\n--- our stdout ---\n%s\n", ev->our_out);
    if (ev->rapidc_err && ev->rapidc_err[0]) buf_printf(&b, "\n--- rapidc stderr ---\n%s\n", ev->rapidc_err);
    write_text_file(meta, b.data, b.len);
    buf_free(&b);
}

/* ------------------------------------------------------------------------- */
/* Parallel worker pool                                                      */
/* ------------------------------------------------------------------------- */

static pthread_mutex_t g_stats_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_next_idx = 0;
static int g_verdict_counts[VERDICT_COUNT];
static int g_cat_counts[CAT_COUNT][VERDICT_COUNT];
static int g_saved_repros = 0;
static int g_completed = 0;
static FILE *g_tsv = nullptr;

typedef struct {
    int tid;
} WorkerArg;

static void *worker_main(void *arg) {
    int tid = ((WorkerArg *)arg)->tid;
    char wdir[1024];
    snprintf(wdir, sizeof(wdir), "%s/w%d", g_opt.work_root, tid);

    for (;;) {
        if (g_stopping) break;
        int idx = atomic_fetch_add(&g_next_idx, 1);
        if (idx >= g_opt.count) break;

        Program prog = generate_program(idx);
        bool use_opt = g_opt.opt_mode;
        EvalRes ev = eval_program(&prog, wdir, use_opt);

        /* If --opt was passed and -Onone isn't tested separately, note: we test -O directly. */
        int shrunk_lines = prog_line_count(&prog);
        int probes = 0;
        int repro_id = -1;

        if (is_bug_verdict(ev.verdict)) {
            bool do_save = false;
            pthread_mutex_lock(&g_stats_lock);
            if (g_saved_repros < g_opt.max_repros) {
                repro_id = ++g_saved_repros;
                do_save = true;
            }
            pthread_mutex_unlock(&g_stats_lock);

            if (do_save) {
                Program minp = shrink_program(&prog, ev.verdict, wdir, use_opt, &probes);
                shrunk_lines = prog_line_count(&minp);
                save_repro(&prog, &minp, &ev, probes, use_opt, repro_id);
                prog_free(&minp);
            }
        }

        pthread_mutex_lock(&g_stats_lock);
        g_verdict_counts[ev.verdict]++;
        g_cat_counts[prog.cat][ev.verdict]++;
        g_completed++;
        if (g_tsv) {
            fprintf(g_tsv, "%d\t%llu\t%s\t%s\t%s\t%d\t%d\t%d\t%d\t%s\n",
                    idx, (unsigned long long)prog.seed, CAT_NAMES[prog.cat], prog.subkind,
                    VERDICT_NAMES[ev.verdict], ev.stock_run_exit, ev.our_run_exit,
                    prog_line_count(&prog), shrunk_lines, ev.detail);
            fflush(g_tsv);
        }
        if (is_bug_verdict(ev.verdict) && !g_opt.quiet) {
            printf("[BUG] #%d %s/%s -> %s (%d->%d lines, probes=%d) %s\n",
                   idx, CAT_NAMES[prog.cat], prog.subkind, VERDICT_NAMES[ev.verdict],
                   prog_line_count(&prog), shrunk_lines, probes, ev.detail);
            fflush(stdout);
        } else if (!g_opt.quiet && (g_completed % 25 == 0 || g_completed == g_opt.count)) {
            printf("[%d/%d] pass=%d rej=%d ref=%d wrong=%d fa=%d fr=%d link=%d crash=%d to=%d skip=%d\n",
                   g_completed, g_opt.count,
                   g_verdict_counts[VERDICT_VALID_PASS],
                   g_verdict_counts[VERDICT_INVALID_REJECTED],
                   g_verdict_counts[VERDICT_HONEST_REFUSED],
                   g_verdict_counts[VERDICT_WRONG_CODE],
                   g_verdict_counts[VERDICT_FALSE_ACCEPT],
                   g_verdict_counts[VERDICT_FALSE_REJECT],
                   g_verdict_counts[VERDICT_LINK_FAIL],
                   g_verdict_counts[VERDICT_CRASH],
                   g_verdict_counts[VERDICT_TIMEOUT],
                   g_verdict_counts[VERDICT_GEN_SKIP]);
            fflush(stdout);
        }
        pthread_mutex_unlock(&g_stats_lock);

        eval_res_free(&ev);
        prog_free(&prog);
    }
    rm_rf(wdir);
    return nullptr;
}

/* ------------------------------------------------------------------------- */
/* CLI and main                                                              */
/* ------------------------------------------------------------------------- */

static void usage(void) {
    fprintf(stderr,
        "Usage: swift_fuzz --rapidc PATH --sdk-image PATH --out DIR [options]\n"
        "  --seed N          PRNG seed (default 20261230)\n"
        "  --count M         Number of programs (default 320)\n"
        "  --mode 5|6        Swift language mode (default 6)\n"
        "  --opt             Compile with -O instead of -Onone\n"
        "  --timeout SEC     Per-compile timeout (default 20)\n"
        "  --run-timeout SEC Per-run timeout (default 5)\n"
        "  --jobs N          Worker threads (default 4)\n"
        "  --mem-mb MB       Fuzzer heap cap in MB (default 256)\n"
        "  --child-mem-mb MB Child footprint cap in MB (default 2048)\n"
        "  --max-shrink N    Max shrink probes per repro (default 64)\n"
        "  --max-repros N    Max saved repro dirs (default 40)\n"
        "  --only-cat 0..5   Restrict to one category\n"
        "  --keep-tmp        Keep scratch directory\n"
        "  --quiet           Suppress progress lines\n");
    exit(2);
}

static void parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--opt")) g_opt.opt_mode = true;
        else if (!strcmp(a, "--keep-tmp")) g_opt.keep_tmp = true;
        else if (!strcmp(a, "--quiet")) g_opt.quiet = true;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) usage();
        else if (i + 1 >= argc) die("missing value for %s", a);
        else if (!strcmp(a, "--seed")) g_opt.seed = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(a, "--count")) g_opt.count = atoi(argv[++i]);
        else if (!strcmp(a, "--out")) g_opt.out_dir = argv[++i];
        else if (!strcmp(a, "--rapidc")) g_opt.rapidc = argv[++i];
        else if (!strcmp(a, "--sdk-image")) g_opt.sdk_image = argv[++i];
        else if (!strcmp(a, "--mode")) g_opt.mode = argv[++i];
        else if (!strcmp(a, "--timeout")) g_opt.timeout_sec = atoi(argv[++i]);
        else if (!strcmp(a, "--run-timeout")) g_opt.run_timeout_sec = atoi(argv[++i]);
        else if (!strcmp(a, "--jobs")) g_opt.jobs = atoi(argv[++i]);
        else if (!strcmp(a, "--mem-mb")) g_mem_cap = (size_t)strtoull(argv[++i], nullptr, 10) << 20;
        else if (!strcmp(a, "--child-mem-mb")) g_opt.child_mem_mb = (size_t)strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(a, "--max-shrink")) g_opt.max_shrink = atoi(argv[++i]);
        else if (!strcmp(a, "--max-repros")) g_opt.max_repros = atoi(argv[++i]);
        else if (!strcmp(a, "--only-cat")) g_opt.only_cat = atoi(argv[++i]);
        else die("unknown argument: %s", a);
    }
    if (!g_opt.rapidc || !g_opt.sdk_image || !g_opt.out_dir) usage();
    if (strcmp(g_opt.mode, "5") != 0 && strcmp(g_opt.mode, "6") != 0) die("--mode must be 5 or 6");
    if (g_opt.count < 1) die("--count must be >= 1");
    if (g_opt.jobs < 1) g_opt.jobs = 1;
    if (g_opt.jobs > 16) g_opt.jobs = 16;
    if (g_opt.timeout_sec < 1) g_opt.timeout_sec = 20;
}

int main(int argc, char **argv) {
    parse_args(argc, argv);

    struct sigaction sa = {0};
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    mkdir_p(g_opt.out_dir);
    char tmpl[] = "/tmp/swift_fuzz_work.XXXXXX";
    if (!mkdtemp(tmpl)) die("mkdtemp: %s", strerror(errno));
    g_opt.work_root = f_strdup(tmpl);

    init_toolchain();

    char tsv_path[1024];
    snprintf(tsv_path, sizeof(tsv_path), "%s/results.tsv", g_opt.out_dir);
    g_tsv = fopen(tsv_path, "w");
    if (!g_tsv) die("fopen %s: %s", tsv_path, strerror(errno));
    fprintf(g_tsv, "idx\tseed\tcategory\tsubkind\tverdict\tstock_exit\tour_exit\torig_lines\tmin_lines\tdetail\n");

    double t0 = now_sec();
    if (!g_opt.quiet) {
        printf("swift_fuzz: seed=%llu count=%d mode=%s opt=%d jobs=%d direct_ld=%d\n",
               (unsigned long long)g_opt.seed, g_opt.count, g_opt.mode,
               g_opt.opt_mode ? 1 : 0, g_opt.jobs, g_opt.use_direct_ld ? 1 : 0);
        fflush(stdout);
    }

    pthread_t threads[16];
    WorkerArg wargs[16];
    for (int i = 0; i < g_opt.jobs; i++) {
        wargs[i].tid = i;
        if (pthread_create(&threads[i], nullptr, worker_main, &wargs[i]) != 0)
            die("pthread_create failed");
    }
    for (int i = 0; i < g_opt.jobs; i++) pthread_join(threads[i], nullptr);

    double elapsed = now_sec() - t0;
    fclose(g_tsv);
    g_tsv = nullptr;

    Buf sum = {0};
    buf_printf(&sum, "SWIFT_FUZZ seed=%llu count=%d completed=%d mode=%s opt=%d elapsed=%.1fs\n",
               (unsigned long long)g_opt.seed, g_opt.count, g_completed,
               g_opt.mode, g_opt.opt_mode ? 1 : 0, elapsed);
    buf_printf(&sum, "COUNTS valid_pass=%d invalid_rejected=%d honest_refused=%d wrong_code=%d false_accept=%d false_reject=%d link_fail=%d crash=%d timeout=%d gen_skip=%d repros_saved=%d\n",
               g_verdict_counts[VERDICT_VALID_PASS],
               g_verdict_counts[VERDICT_INVALID_REJECTED],
               g_verdict_counts[VERDICT_HONEST_REFUSED],
               g_verdict_counts[VERDICT_WRONG_CODE],
               g_verdict_counts[VERDICT_FALSE_ACCEPT],
               g_verdict_counts[VERDICT_FALSE_REJECT],
               g_verdict_counts[VERDICT_LINK_FAIL],
               g_verdict_counts[VERDICT_CRASH],
               g_verdict_counts[VERDICT_TIMEOUT],
               g_verdict_counts[VERDICT_GEN_SKIP],
               g_saved_repros);
    buf_puts(&sum, "BY_CATEGORY:\n");
    for (int c = 0; c < CAT_COUNT; c++) {
        int tot = 0;
        for (int v = 0; v < VERDICT_COUNT; v++) tot += g_cat_counts[c][v];
        if (!tot) continue;
        buf_printf(&sum, "  %-13s total=%3d pass=%3d rej=%3d ref=%3d wrong=%2d fa=%2d fr=%2d link=%2d crash=%2d to=%2d skip=%2d\n",
                   CAT_NAMES[c], tot,
                   g_cat_counts[c][VERDICT_VALID_PASS],
                   g_cat_counts[c][VERDICT_INVALID_REJECTED],
                   g_cat_counts[c][VERDICT_HONEST_REFUSED],
                   g_cat_counts[c][VERDICT_WRONG_CODE],
                   g_cat_counts[c][VERDICT_FALSE_ACCEPT],
                   g_cat_counts[c][VERDICT_FALSE_REJECT],
                   g_cat_counts[c][VERDICT_LINK_FAIL],
                   g_cat_counts[c][VERDICT_CRASH],
                   g_cat_counts[c][VERDICT_TIMEOUT],
                   g_cat_counts[c][VERDICT_GEN_SKIP]);
    }
    char sum_path[1024];
    snprintf(sum_path, sizeof(sum_path), "%s/summary.txt", g_opt.out_dir);
    write_text_file(sum_path, sum.data, sum.len);
    fputs(sum.data, stdout);
    buf_free(&sum);

    if (!g_opt.keep_tmp) rm_rf(g_opt.work_root);
    return g_stopping ? 130 : 0;
}
