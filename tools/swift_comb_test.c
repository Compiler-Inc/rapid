/*
 * swift_comb_test.c — pure-C23 finite-state rule-table differential Swift verifier.
 *
 * Implements bidirectional expected-type finite-state rule tables across five
 * Swift language families:
 *   0: types     — scalars, optionals, arrays, tuples, functions, any/some, inout
 *   1: expr      — prefix/postfix/binary, ?., ??, ternary, tuples, ranges, lvalue/mutability
 *   2: closure   — nested closures, @escaping/non-escaping, [x]/[weak]/[unowned],
 *                  mutable capture, trailing closures, return-type inference, @autoclosure
 *   3: generic   — <T: P>, where T.A == U, associated types, P & Q, existential opening
 *   4: stmt      — if let, guard let, switch exhaustiveness/binding, while let, defer, do/catch
 *
 * Two verification modes:
 *   1. Negative ("trees with one mistake"): generates trees of 15-25 nodes where
 *      every child subtree is valid and only the root breaks one rule. Measures
 *      false-accept rate bucketed by tree size to verify size independence.
 *   2. Valid (20-30 nodes): Boltzmann/DP budget-split sampling over the rule table,
 *      up-weighting squeezed constructs (inout, @autoclosure, any/some, weak/unowned,
 *      nested closures, generics). Compares compile+execute parity against swiftc
 *      (with ASan+UBSan enabled on the swiftc reference binary by default).
 *
 * Every divergence is minimized with a line ddmin + mechanical token/bracket
 * minimizer and classified into Tier 1-4 severity:
 *   Tier 1: silent wrong runtime answer (stdout/exit mismatch or crash in output binary)
 *   Tier 2: valid code refused / compiler crash / timeout / link failure
 *   Tier 3: invalid code accepted that breaks soundness or valid callers
 *   Tier 4: harmless invalid code accepted (no runtime/ABI corruption)
 */

#define _DARWIN_C_SOURCE 1

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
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
static size_t g_mem_cap = 512u << 20;

typedef struct {
    size_t size;
    size_t magic;
} MemHdr;

static constexpr size_t MEM_MAGIC = 0x434f4d4254424c31ull;

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "swift_comb_test: fatal: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(2);
}

static void *c_malloc(size_t n) {
    size_t total = sizeof(MemHdr) + n;
    size_t prev = atomic_fetch_add(&g_mem_used, total);
    if (prev + total > g_mem_cap) {
        atomic_fetch_sub(&g_mem_used, total);
        die("memory cap exceeded (%zu MB)", g_mem_cap >> 20);
    }
    MemHdr *h = malloc(total);
    if (!h) die("out of memory requesting %zu bytes", total);
    h->size = n;
    h->magic = MEM_MAGIC;
    return h + 1;
}

static void c_free(void *ptr) {
    if (!ptr) return;
    MemHdr *h = ((MemHdr *)ptr) - 1;
    if (h->magic != MEM_MAGIC) die("allocator corruption");
    h->magic = 0;
    atomic_fetch_sub(&g_mem_used, sizeof(MemHdr) + h->size);
    free(h);
}

static void *c_realloc(void *ptr, size_t n) {
    if (!ptr) return c_malloc(n);
    MemHdr *h = ((MemHdr *)ptr) - 1;
    if (h->magic != MEM_MAGIC) die("allocator corruption on realloc");
    size_t old_n = h->size;
    if (n > old_n) {
        size_t delta = n - old_n;
        size_t prev = atomic_fetch_add(&g_mem_used, delta);
        if (prev + delta > g_mem_cap) {
            atomic_fetch_sub(&g_mem_used, delta);
            die("memory cap exceeded (%zu MB)", g_mem_cap >> 20);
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

static char *c_strdup(const char *s) {
    size_t n = strlen(s);
    char *p = c_malloc(n + 1);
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
    b->data = c_realloc(b->data, ncap);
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
    if (!b->data) return c_strdup("");
    char *out = b->data;
    b->data = nullptr;
    b->len = 0;
    b->cap = 0;
    return out;
}

static void buf_free(Buf *b) {
    c_free(b->data);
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
    return lo + (int)(rng_u64(r) % (uint64_t)(hi - lo + 1));
}

static bool rng_chance(Rng *r, int num, int den) {
    return (int)(rng_u64(r) % (uint64_t)den) < num;
}

/* ------------------------------------------------------------------------- */
/* CLI options and global state                                              */
/* ------------------------------------------------------------------------- */

typedef enum {
    PHASE_BOTH = 0,
    PHASE_NEG,
    PHASE_POS,
} PhaseMode;

typedef struct {
    uint64_t seed;
    int neg_count;
    int pos_count;
    int neg_min;
    int neg_max;
    int pos_min;
    int pos_max;
    PhaseMode phase;
    int only_family;
    int only_rule;
    const char *out_dir;
    const char *rapidc;
    const char *sdk_image;
    const char *swiftc;
    const char *sdk_path;
    const char *mode;
    bool opt_mode;
    bool use_san;
    int timeout_sec;
    int run_timeout_sec;
    int jobs;
    size_t child_mem_mb;
    int max_shrink;
    int max_repros;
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
    .neg_count = 750,
    .pos_count = 350,
    .neg_min = 15,
    .neg_max = 25,
    .pos_min = 20,
    .pos_max = 30,
    .phase = PHASE_BOTH,
    .only_family = -1,
    .only_rule = -1,
    .mode = "6",
    .use_san = true,
    .timeout_sec = 20,
    .run_timeout_sec = 5,
    .jobs = 8,
    .child_mem_mb = 2048,
    .max_shrink = 80,
    .max_repros = 60,
};

static atomic_bool g_stopping = false;
static pthread_mutex_t g_pid_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_active_pids[128];
static int g_active_count = 0;

static void track_pid_add(pid_t pid) {
    pthread_mutex_lock(&g_pid_lock);
    if (g_active_count < 128) g_active_pids[g_active_count++] = pid;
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
    char *buf = c_malloc(sz + 1);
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
/* Subprocess runner                                                         */
/* ------------------------------------------------------------------------- */

enum {
    RUN_TIMEOUT = -999,
    RUN_MEM_LIMIT = -998,
    RUN_OUT_LIMIT = -997,
    RUN_SPAWN_ERR = -996,
    RUN_STOPPED = -995,
};

typedef struct {
    int status;
    char *out;
    size_t out_len;
    char *err;
    size_t err_len;
} RunRes;

static void run_res_free(RunRes *r) {
    c_free(r->out);
    c_free(r->err);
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

static RunRes run_cmd_env(const char *const *argv, const char *cwd, int timeout_sec,
                          bool with_san_env) {
    static constexpr size_t MAX_STREAM = 4u << 20;
    RunRes res = {.status = RUN_STOPPED};
    if (g_stopping) {
        res.out = c_strdup("");
        res.err = c_strdup("");
        return res;
    }

    int out_p[2], err_p[2];
    if (pipe(out_p) != 0 || pipe(err_p) != 0) die("pipe: %s", strerror(errno));

    /* Build optional child env with ASAN/UBSAN options */
    char **child_env = environ;
    char **env_alloc = nullptr;
    if (with_san_env) {
        int nenv = 0;
        while (environ[nenv]) nenv++;
        env_alloc = c_malloc((size_t)(nenv + 3) * sizeof(char *));
        int j = 0;
        for (int i = 0; i < nenv; i++) {
            if (!strncmp(environ[i], "ASAN_OPTIONS=", 13) ||
                !strncmp(environ[i], "UBSAN_OPTIONS=", 14))
                continue;
            env_alloc[j++] = environ[i];
        }
        env_alloc[j++] = (char *)(uintptr_t)"ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:abort_on_error=0";
        env_alloc[j++] = (char *)(uintptr_t)"UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=0";
        env_alloc[j] = nullptr;
        child_env = env_alloc;
    }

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
    int rc = posix_spawnp(&pid, argv[0], &fa, &attr,
                          (char *const *)(uintptr_t)argv, child_env);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    c_free(env_alloc);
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
                if (got[i].len + (size_t)n <= MAX_STREAM)
                    buf_putn(&got[i], chunk, (size_t)n);
                else
                    kill_reason = RUN_OUT_LIMIT;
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

static RunRes run_cmd(const char *const *argv, const char *cwd, int timeout_sec) {
    return run_cmd_env(argv, cwd, timeout_sec, false);
}

/* ------------------------------------------------------------------------- */
/* Toolchain discovery                                                       */
/* ------------------------------------------------------------------------- */

static char *first_line_dup(const char *s) {
    size_t n = strcspn(s, "\r\n");
    char *out = c_malloc(n + 1);
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static void parse_ld_template(const char *out) {
    const char *line = out;
    const char *best = nullptr;
    while (*line) {
        const char *end = line + strcspn(line, "\n");
        if ((strstr(line, "/ld ") || strstr(line, "/ld\"")) &&
            strstr(line, "dummy.o") && strstr(line, "dummy")) {
            best = line;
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
            c_free(arg);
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
/* Finite-state bidirectional type & context rule tables                     */
/* ------------------------------------------------------------------------- */

typedef enum {
    FAM_TYPES = 0,
    FAM_EXPR,
    FAM_CLOSURE,
    FAM_GENERIC,
    FAM_STMT,
    FAM_COUNT,
} FamilyId;

static const char *const FAM_NAMES[FAM_COUNT] = {
    "types", "expr", "closure", "generic", "stmt"
};

typedef enum {
    TY_INT = 0,
    TY_BOOL,
    TY_DOUBLE,
    TY_STRING,
    TY_OPT_INT,
    TY_OPT_BOX,
    TY_ARR_INT,
    TY_TUP_IB,
    TY_BOX,
    TY_ANY_P,
    TY_TAG,
    TY_COUNT,
} TyId;

typedef enum {
    VC_RVALUE = 0,
    VC_LVALUE_VAR,
    VC_LVALUE_LET,
} ValueCtx;

typedef enum {
    EC_NON_ESC = 0,
    EC_ESC,
} EscapeCtx;

typedef struct {
    TyId expected;
    ValueCtx vctx;
    EscapeCtx esc;
    bool can_throw;
    bool in_loop;
    bool in_defer;
} CtxState;

/* Rule table identifiers for valid expression AST nodes */
typedef enum {
    /* Leaf nodes (arity 0, size 1) */
    R_INT_LIT = 0,
    R_INT_PARAM,
    R_BOOL_LIT,
    R_BOOL_PARAM,
    R_DOUBLE_LIT,
    R_STR_LIT,
    R_STR_PARAM,
    R_OPT_INT_NONE,
    R_OPT_INT_PARAM,
    R_OPT_BOX_NONE,
    R_BOX_PARAM,
    R_TAG_LIT,
    R_TAG_PARAM,
    /* Unary / wrapper nodes (arity 1) */
    R_INT_NEG,
    R_INT_INOUT_CALL,      /* squeezed: inout param call */
    R_INT_AUTOCLOSURE,     /* squeezed: @autoclosure call */
    R_INT_ANY_OPEN,        /* squeezed: existential opening via helper */
    R_INT_SOME_CALL,       /* squeezed: some CombP return consumption */
    R_INT_GENERIC_CALL,    /* squeezed: <T: CombP> where T.Item == Int */
    R_INT_COMBO_PQ,        /* squeezed: P & Q protocol composition call */
    R_INT_OPT_BOX_VAL,     /* optional chaining + nil-coalesce */
    R_INT_STR_COUNT,
    R_INT_DOUBLE_ROUND,
    R_INT_ARR_SUM,
    R_INT_TUP_FIRST,
    R_INT_RANGE_SUM,       /* range operator ..< / ... */
    R_INT_WEAK_CAP,        /* squeezed: [weak c] capture closure */
    R_INT_UNOWNED_CAP,     /* squeezed: [unowned c] capture closure */
    R_INT_NESTED_CLOSURE,  /* squeezed: nested closure + trailing closure */
    R_INT_MUT_CAP,         /* squeezed: mutable capture in non-escaping closure */
    R_INT_IF_LET,
    R_INT_GUARD_LET,
    R_INT_WHILE_LET,
    R_INT_SWITCH_TAG,
    R_INT_DEFER_BOX,
    R_INT_DO_CATCH,
    R_BOOL_NOT,
    R_BOOL_TUP_SECOND,
    R_OPT_INT_SOME,
    R_OPT_BOX_SOME,
    R_BOX_MAKE,
    R_ANY_P_MAKE,
    R_ARR_SINGLE,
    /* Binary nodes (arity 2) */
    R_INT_ADD,
    R_INT_SUB,
    R_INT_MUL,
    R_INT_COALESCE,        /* nil-coalescing ?? */
    R_INT_TRAILING_APPLY,  /* squeezed: trailing closure return inference */
    R_INT_PAIR_GENERIC,    /* squeezed: generic with 2 constrained params */
    R_BOOL_LT,
    R_BOOL_EQ,
    R_BOOL_AND,
    R_BOOL_OR,
    R_DOUBLE_ADD,
    R_STR_CONCAT,
    R_ARR_PAIR,
    R_TUP_MAKE,
    /* Ternary node (arity 3) */
    R_INT_TERNARY,
    /* Adversarial squeezed valid rules */
    R_INT_DOUBLE_OPT,      /* Int?? if case .some(.some(x)) */
    R_INT_DEFER_LIFO,      /* multiple defer LIFO order with mutation */
    R_INT_TYPED_THROWS,    /* throws(CombErr) typed catch */
    R_INT_RETHROWS,        /* rethrows helper called with throwing & non-throwing */
    R_INT_TRY_OPT,         /* try? chained with ?? */
    R_INT_AUTO_SIDE_EFF,   /* @autoclosure short-circuit side-effect check */
    R_INT_AUTO_THROW,      /* @autoclosure () throws -> Int */
    R_INT_ESC_STORE,       /* @escaping closure stored in class property + weak/unowned */
    R_INT_NESTED_CAP_MUT,  /* 2-level nested closure mutating outer var */
    R_INT_CAP_EXPR_EVAL,   /* capture list [v = expr] eager evaluation timing */
    R_INT_INOUT_SUBSCRIPT, /* inout mutation through struct subscript */
    R_INT_OPT_CHAIN_MUT,   /* optional chaining mutation opt?.val &+= */
    R_INT_SWITCH_WHERE,    /* switch with where guard + fallthrough */
    R_INT_SWITCH_TUPLE,    /* switch on (CombTag, Bool) tuple pattern */
    R_INT_PROTO_EXT_DISP,  /* protocol extension default vs witness dispatch */
    R_INT_GEN_WHERE_SAME,  /* <T: CombAssoc, U: CombAssoc> where T.Item == U.Item */
    R_INT_MULTI_CLOSURE,   /* multi-trailing closure call */
    R_INT_COW_INOUT,       /* array CoW mutation via inout */
    /* Round 3 hard-mode squeezed rules */
    R_INT_WEAK_DEINIT,     /* [weak b] read after b is deallocated -> nil */
    R_INT_CLASS_OVERRIDE,  /* virtual dispatch via base ref + super.work */
    R_INT_INDIRECT_ENUM,   /* indirect recursive enum sum */
    R_INT_MULTI_PAYLOAD,   /* multi-payload enum w/ class + String + Int */
    R_INT_DICT_DEFAULT,    /* dict[k, default: 0] &+= inout subscript */
    R_INT_OPT_MAP_FLAT,    /* Optional.map + flatMap + ?? chaining */
    R_INT_KEYPATH_MUT,     /* box[keyPath: \.val] &+= mutation */
    R_INT_DIDSET_INOUT,    /* inout mutation triggering didSet observer */
    R_INT_LAZY_VAR,        /* class lazy var reading self.val */
    R_INT_EXIST_CAST,      /* any CombP cast as? CombBoth / is CombOnlyP */
    R_INT_COND_CONF,       /* CombWrap<T>: CombP where T: CombP */
    R_INT_SELF_PROTO,      /* protocol method returning Self */
    R_INT_DEFER_THROW,     /* LIFO defers running across thrown error */
    R_INT_CONV_INIT,       /* convenience init delegating to super.init */
    R_RULE_COUNT,
} ValidRuleId;

typedef struct {
    ValidRuleId id;
    const char *name;
    FamilyId family;
    TyId result_ty;
    int arity;
    TyId child_ty[3];
    ValueCtx child_vc[3];
    EscapeCtx child_ec[3];
    int weight; /* higher weight = squeezed construct up-weighted */
} ValidRule;

static const ValidRule VALID_RULES[R_RULE_COUNT] = {
    /* Leaves */
    {R_INT_LIT,            "int_lit",          FAM_TYPES,   TY_INT,     0, {0}, {0}, {0}, 2},
    {R_INT_PARAM,          "int_param",        FAM_TYPES,   TY_INT,     0, {0}, {0}, {0}, 3},
    {R_BOOL_LIT,           "bool_lit",         FAM_TYPES,   TY_BOOL,    0, {0}, {0}, {0}, 2},
    {R_BOOL_PARAM,         "bool_param",       FAM_TYPES,   TY_BOOL,    0, {0}, {0}, {0}, 2},
    {R_DOUBLE_LIT,         "double_lit",       FAM_TYPES,   TY_DOUBLE,  0, {0}, {0}, {0}, 2},
    {R_STR_LIT,            "str_lit",          FAM_TYPES,   TY_STRING,  0, {0}, {0}, {0}, 2},
    {R_STR_PARAM,          "str_param",        FAM_TYPES,   TY_STRING,  0, {0}, {0}, {0}, 2},
    {R_OPT_INT_NONE,       "opt_int_none",     FAM_TYPES,   TY_OPT_INT, 0, {0}, {0}, {0}, 1},
    {R_OPT_INT_PARAM,      "opt_int_param",    FAM_TYPES,   TY_OPT_INT, 0, {0}, {0}, {0}, 2},
    {R_OPT_BOX_NONE,       "opt_box_none",     FAM_TYPES,   TY_OPT_BOX, 0, {0}, {0}, {0}, 1},
    {R_BOX_PARAM,          "box_param",        FAM_TYPES,   TY_BOX,     0, {0}, {0}, {0}, 2},
    {R_TAG_LIT,            "tag_lit",          FAM_STMT,    TY_TAG,     0, {0}, {0}, {0}, 2},
    {R_TAG_PARAM,          "tag_param",        FAM_STMT,    TY_TAG,     0, {0}, {0}, {0}, 2},

    /* Unary */
    {R_INT_NEG,            "int_neg",          FAM_EXPR,    TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 2},
    {R_INT_INOUT_CALL,     "inout_call",       FAM_TYPES,   TY_INT,     1, {TY_INT},     {VC_LVALUE_VAR}, {EC_NON_ESC}, 6},
    {R_INT_AUTOCLOSURE,    "autoclosure",      FAM_CLOSURE, TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 6},
    {R_INT_ANY_OPEN,       "any_open",         FAM_GENERIC, TY_INT,     1, {TY_ANY_P},   {VC_RVALUE},     {EC_NON_ESC}, 6},
    {R_INT_SOME_CALL,      "some_call",        FAM_GENERIC, TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 6},
    {R_INT_GENERIC_CALL,   "generic_where",    FAM_GENERIC, TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 6},
    {R_INT_COMBO_PQ,       "proto_comp_pq",    FAM_GENERIC, TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 5},
    {R_INT_OPT_BOX_VAL,    "opt_chain_box",    FAM_EXPR,    TY_INT,     1, {TY_OPT_BOX}, {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_STR_COUNT,      "str_count",        FAM_TYPES,   TY_INT,     1, {TY_STRING},  {VC_RVALUE},     {EC_NON_ESC}, 3},
    {R_INT_DOUBLE_ROUND,   "double_to_int",    FAM_TYPES,   TY_INT,     1, {TY_DOUBLE},  {VC_RVALUE},     {EC_NON_ESC}, 3},
    {R_INT_ARR_SUM,        "arr_sum",          FAM_TYPES,   TY_INT,     1, {TY_ARR_INT}, {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_TUP_FIRST,      "tup_dot0",         FAM_EXPR,    TY_INT,     1, {TY_TUP_IB},  {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_RANGE_SUM,      "range_sum",        FAM_EXPR,    TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_WEAK_CAP,       "weak_capture",     FAM_CLOSURE, TY_INT,     1, {TY_BOX},     {VC_RVALUE},     {EC_ESC},     6},
    {R_INT_UNOWNED_CAP,    "unowned_capture",  FAM_CLOSURE, TY_INT,     1, {TY_BOX},     {VC_RVALUE},     {EC_ESC},     6},
    {R_INT_NESTED_CLOSURE, "nested_closure",   FAM_CLOSURE, TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 6},
    {R_INT_MUT_CAP,        "mut_capture",      FAM_CLOSURE, TY_INT,     1, {TY_INT},     {VC_LVALUE_VAR}, {EC_NON_ESC}, 5},
    {R_INT_IF_LET,         "if_let_stmt",      FAM_STMT,    TY_INT,     1, {TY_OPT_INT}, {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_GUARD_LET,      "guard_let_stmt",   FAM_STMT,    TY_INT,     1, {TY_OPT_INT}, {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_WHILE_LET,      "while_let_stmt",   FAM_STMT,    TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_SWITCH_TAG,     "switch_tag_stmt",  FAM_STMT,    TY_INT,     1, {TY_TAG},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_DEFER_BOX,      "defer_stmt",       FAM_STMT,    TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_INT_DO_CATCH,       "do_catch_stmt",    FAM_STMT,    TY_INT,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_BOOL_NOT,           "bool_not",         FAM_EXPR,    TY_BOOL,    1, {TY_BOOL},    {VC_RVALUE},     {EC_NON_ESC}, 2},
    {R_BOOL_TUP_SECOND,    "tup_dot1",         FAM_EXPR,    TY_BOOL,    1, {TY_TUP_IB},  {VC_RVALUE},     {EC_NON_ESC}, 3},
    {R_OPT_INT_SOME,       "opt_int_some",     FAM_TYPES,   TY_OPT_INT, 1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_OPT_BOX_SOME,       "opt_box_some",     FAM_TYPES,   TY_OPT_BOX, 1, {TY_BOX},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_BOX_MAKE,           "box_make",         FAM_TYPES,   TY_BOX,     1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 4},
    {R_ANY_P_MAKE,         "any_p_make",       FAM_GENERIC, TY_ANY_P,   1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 5},
    {R_ARR_SINGLE,         "arr_single",       FAM_TYPES,   TY_ARR_INT, 1, {TY_INT},     {VC_RVALUE},     {EC_NON_ESC}, 3},

    /* Binary */
    {R_INT_ADD,            "int_add",          FAM_EXPR,    TY_INT,     2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 3},
    {R_INT_SUB,            "int_sub",          FAM_EXPR,    TY_INT,     2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 3},
    {R_INT_MUL,            "int_mul",          FAM_EXPR,    TY_INT,     2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 2},
    {R_INT_COALESCE,       "nil_coalesce",     FAM_EXPR,    TY_INT,     2, {TY_OPT_INT, TY_INT},     {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 5},
    {R_INT_TRAILING_APPLY, "trailing_closure", FAM_CLOSURE, TY_INT,     2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 6},
    {R_INT_PAIR_GENERIC,   "pair_generic",     FAM_GENERIC, TY_INT,     2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 5},
    {R_BOOL_LT,            "bool_lt",          FAM_EXPR,    TY_BOOL,    2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 3},
    {R_BOOL_EQ,            "bool_eq",          FAM_EXPR,    TY_BOOL,    2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 3},
    {R_BOOL_AND,           "bool_and",         FAM_EXPR,    TY_BOOL,    2, {TY_BOOL, TY_BOOL},       {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 2},
    {R_BOOL_OR,            "bool_or",          FAM_EXPR,    TY_BOOL,    2, {TY_BOOL, TY_BOOL},       {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 2},
    {R_DOUBLE_ADD,         "double_add",       FAM_EXPR,    TY_DOUBLE,  2, {TY_DOUBLE, TY_DOUBLE},   {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 2},
    {R_STR_CONCAT,         "str_concat",       FAM_EXPR,    TY_STRING,  2, {TY_STRING, TY_STRING},   {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 2},
    {R_ARR_PAIR,           "arr_pair",         FAM_TYPES,   TY_ARR_INT, 2, {TY_INT, TY_INT},         {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 3},
    {R_TUP_MAKE,           "tup_make",         FAM_TYPES,   TY_TUP_IB,  2, {TY_INT, TY_BOOL},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 4},

    /* Ternary */
    {R_INT_TERNARY,        "int_ternary",      FAM_EXPR,    TY_INT,     3, {TY_BOOL, TY_INT, TY_INT}, {VC_RVALUE, VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC, EC_NON_ESC}, 4},

    /* Adversarial squeezed valid rules */
    {R_INT_DOUBLE_OPT,     "double_opt",       FAM_TYPES,   TY_INT,     1, {TY_OPT_INT},            {VC_RVALUE},            {EC_NON_ESC},             6},
    {R_INT_DEFER_LIFO,     "defer_lifo",       FAM_STMT,    TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             6},
    {R_INT_TYPED_THROWS,   "typed_throws",     FAM_STMT,    TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             6},
    {R_INT_RETHROWS,       "rethrows_call",    FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             6},
    {R_INT_TRY_OPT,        "try_opt_coalesce", FAM_EXPR,    TY_INT,     2, {TY_INT, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 6},
    {R_INT_AUTO_SIDE_EFF,  "auto_side_eff",    FAM_CLOSURE, TY_INT,     2, {TY_BOOL, TY_INT},       {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 7},
    {R_INT_AUTO_THROW,     "auto_throw",       FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             6},
    {R_INT_ESC_STORE,      "esc_store_weak",   FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_ESC},                 7},
    {R_INT_NESTED_CAP_MUT, "nested_cap_mut",   FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_LVALUE_VAR},        {EC_NON_ESC},             7},
    {R_INT_CAP_EXPR_EVAL,  "cap_expr_timing",  FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_LVALUE_VAR},        {EC_ESC},                 7},
    {R_INT_INOUT_SUBSCRIPT,"inout_subscript",  FAM_TYPES,   TY_INT,     2, {TY_INT, TY_INT},        {VC_LVALUE_VAR, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 7},
    {R_INT_OPT_CHAIN_MUT,  "opt_chain_mut",    FAM_EXPR,    TY_INT,     2, {TY_OPT_BOX, TY_INT},    {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 6},
    {R_INT_SWITCH_WHERE,   "switch_where_ft",  FAM_STMT,    TY_INT,     2, {TY_TAG, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 7},
    {R_INT_SWITCH_TUPLE,   "switch_tuple",     FAM_STMT,    TY_INT,     2, {TY_TAG, TY_BOOL},       {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 6},
    {R_INT_PROTO_EXT_DISP, "proto_ext_disp",   FAM_GENERIC, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             7},
    {R_INT_GEN_WHERE_SAME, "gen_where_same",   FAM_GENERIC, TY_INT,     2, {TY_INT, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 7},
    {R_INT_MULTI_CLOSURE,  "multi_trailing",   FAM_CLOSURE, TY_INT,     2, {TY_INT, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 6},
    {R_INT_COW_INOUT,      "cow_arr_inout",    FAM_TYPES,   TY_INT,     2, {TY_INT, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 6},
    /* Round 3 hard-mode squeezed rules */
    {R_INT_WEAK_DEINIT,    "weak_deinit_nil",  FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_ESC},                 8},
    {R_INT_CLASS_OVERRIDE, "class_override",   FAM_TYPES,   TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_INDIRECT_ENUM,  "indirect_enum",    FAM_STMT,    TY_INT,     2, {TY_INT, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 8},
    {R_INT_MULTI_PAYLOAD,  "multi_payload",    FAM_STMT,    TY_INT,     2, {TY_INT, TY_STRING},     {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 8},
    {R_INT_DICT_DEFAULT,   "dict_default_sub", FAM_EXPR,    TY_INT,     2, {TY_STRING, TY_INT},     {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 8},
    {R_INT_OPT_MAP_FLAT,   "opt_map_flatmap",  FAM_CLOSURE, TY_INT,     1, {TY_OPT_INT},            {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_KEYPATH_MUT,    "keypath_mut",      FAM_EXPR,    TY_INT,     2, {TY_BOX, TY_INT},        {VC_RVALUE, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 8},
    {R_INT_DIDSET_INOUT,   "didset_inout",     FAM_TYPES,   TY_INT,     2, {TY_INT, TY_INT},        {VC_LVALUE_VAR, VC_RVALUE}, {EC_NON_ESC, EC_NON_ESC}, 8},
    {R_INT_LAZY_VAR,       "lazy_var_self",    FAM_CLOSURE, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_EXIST_CAST,     "exist_cast_as",    FAM_GENERIC, TY_INT,     1, {TY_ANY_P},              {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_COND_CONF,      "cond_conformance", FAM_GENERIC, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_SELF_PROTO,     "proto_self_ret",   FAM_GENERIC, TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_DEFER_THROW,    "defer_on_throw",   FAM_STMT,    TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             8},
    {R_INT_CONV_INIT,      "conv_init_sub",    FAM_TYPES,   TY_INT,     1, {TY_INT},                {VC_RVALUE},            {EC_NON_ESC},             8},
};

/* Exact DP table for weighted Boltzmann/budget-split uniform valid tree sampling (double avoids saturation) */
static constexpr int MAX_BUDGET = 32;
static double g_ways[TY_COUNT][MAX_BUDGET + 1];

static double rule_ways_for_budget(const ValidRule *r, int sz) {
    if (r->arity == 0) return (sz == 1) ? (double)r->weight : 0.0;
    if (sz < 1 + r->arity) return 0.0;
    double total = 0.0;
    int rem = sz - 1;
    if (r->arity == 1) {
        total = g_ways[r->child_ty[0]][rem];
    } else if (r->arity == 2) {
        for (int a = 1; a <= rem - 1; a++) {
            int b = rem - a;
            total += g_ways[r->child_ty[0]][a] * g_ways[r->child_ty[1]][b];
        }
    } else if (r->arity == 3) {
        for (int a = 1; a <= rem - 2; a++) {
            for (int b = 1; b <= rem - a - 1; b++) {
                int c = rem - a - b;
                total += g_ways[r->child_ty[0]][a] * g_ways[r->child_ty[1]][b] * g_ways[r->child_ty[2]][c];
            }
        }
    }
    return total * (double)r->weight;
}

static double rng_unit(Rng *r) {
    return (double)(rng_u64(r) >> 11) * (1.0 / 9007199254740992.0);
}

static void init_dp_tables(void) {
    memset(g_ways, 0, sizeof(g_ways));
    for (int sz = 1; sz <= MAX_BUDGET; sz++) {
        for (int ri = 0; ri < R_RULE_COUNT; ri++) {
            const ValidRule *r = &VALID_RULES[ri];
            g_ways[r->result_ty][sz] += rule_ways_for_budget(r, sz);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* AST node representation & valid tree sampling                             */
/* ------------------------------------------------------------------------- */

typedef struct Node {
    ValidRuleId rule;
    int size;
    int lit_i;
    bool lit_b;
    double lit_d;
    const char *lit_s;
    CtxState ctx;
    struct Node *ch[3];
} Node;

static void node_free(Node *n) {
    if (!n) return;
    for (int i = 0; i < 3; i++) node_free(n->ch[i]);
    c_free(n);
}

static Node *sample_valid_tree(Rng *r, TyId ty, int sz, CtxState ctx, int fam_bias) {
    if (sz < 1) sz = 1;
    if (sz > MAX_BUDGET) sz = MAX_BUDGET;

    /* Compute rule weights for (ty, sz) with optional family bias */
    double weights[R_RULE_COUNT];
    double sum = 0.0;
    for (int ri = 0; ri < R_RULE_COUNT; ri++) {
        const ValidRule *vr = &VALID_RULES[ri];
        if (vr->result_ty != ty) {
            weights[ri] = 0.0;
            continue;
        }
        double w = rule_ways_for_budget(vr, sz);
        if (w > 0.0 && fam_bias >= 0 && (int)vr->family == fam_bias) {
            w *= 3.0;
        }
        weights[ri] = w;
        sum += w;
    }

    int chosen = -1;
    if (sum <= 0.0) {
        /* Fallback: leaf of requested type if impossible exact budget */
        for (int ri = 0; ri < R_RULE_COUNT; ri++) {
            if (VALID_RULES[ri].result_ty == ty && VALID_RULES[ri].arity == 0) {
                chosen = ri;
                break;
            }
        }
        if (chosen < 0) die("no leaf rule for ty=%d", (int)ty);
    } else {
        double pick = rng_unit(r) * sum;
        double acc = 0.0;
        for (int ri = 0; ri < R_RULE_COUNT; ri++) {
            if (weights[ri] <= 0.0) continue;
            acc += weights[ri];
            chosen = ri;
            if (pick < acc) break;
        }
    }

    const ValidRule *vr = &VALID_RULES[chosen];
    Node *n = c_malloc(sizeof(Node));
    memset(n, 0, sizeof(*n));
    n->rule = vr->id;
    n->size = 1;
    n->ctx = ctx;

    static const char *const STR_LITS[] = {"a", "hi", "ok", "xyz", "comb", "k1"};
    n->lit_i = rng_range(r, 1, 17);
    n->lit_b = rng_chance(r, 1, 2);
    n->lit_d = (double)rng_range(r, 1, 9) + 0.5;
    n->lit_s = STR_LITS[rng_u64(r) % 6];

    int rem = sz - 1;
    if (vr->arity == 1) {
        CtxState cctx = {.expected = vr->child_ty[0], .vctx = vr->child_vc[0], .esc = vr->child_ec[0]};
        n->ch[0] = sample_valid_tree(r, vr->child_ty[0], rem, cctx, fam_bias);
        n->size += n->ch[0]->size;
    } else if (vr->arity == 2) {
        double split_sum = 0.0;
        for (int a = 1; a <= rem - 1; a++) {
            split_sum += g_ways[vr->child_ty[0]][a] * g_ways[vr->child_ty[1]][rem - a];
        }
        int ca = rem / 2;
        if (ca < 1) ca = 1;
        if (split_sum > 0.0) {
            double pick = rng_unit(r) * split_sum;
            double acc = 0.0;
            for (int a = 1; a <= rem - 1; a++) {
                double w = g_ways[vr->child_ty[0]][a] * g_ways[vr->child_ty[1]][rem - a];
                if (w <= 0.0) continue;
                acc += w;
                ca = a;
                if (pick < acc) break;
            }
        }
        int cb = rem - ca;
        CtxState c0 = {.expected = vr->child_ty[0], .vctx = vr->child_vc[0], .esc = vr->child_ec[0]};
        CtxState c1 = {.expected = vr->child_ty[1], .vctx = vr->child_vc[1], .esc = vr->child_ec[1]};
        n->ch[0] = sample_valid_tree(r, vr->child_ty[0], ca, c0, fam_bias);
        n->ch[1] = sample_valid_tree(r, vr->child_ty[1], cb, c1, fam_bias);
        n->size += n->ch[0]->size + n->ch[1]->size;
    } else if (vr->arity == 3) {
        double split_sum = 0.0;
        for (int a = 1; a <= rem - 2; a++) {
            for (int b = 1; b <= rem - a - 1; b++) {
                int c = rem - a - b;
                split_sum += g_ways[vr->child_ty[0]][a] * g_ways[vr->child_ty[1]][b] * g_ways[vr->child_ty[2]][c];
            }
        }
        int ca = 1, cb = 1;
        if (split_sum > 0.0) {
            double pick = rng_unit(r) * split_sum;
            double acc = 0.0;
            bool done = false;
            for (int a = 1; a <= rem - 2 && !done; a++) {
                for (int b = 1; b <= rem - a - 1; b++) {
                    int c = rem - a - b;
                    double w = g_ways[vr->child_ty[0]][a] * g_ways[vr->child_ty[1]][b] * g_ways[vr->child_ty[2]][c];
                    if (w <= 0.0) continue;
                    acc += w;
                    ca = a;
                    cb = b;
                    if (pick < acc) { done = true; break; }
                }
            }
        }
        int cc = rem - ca - cb;
        CtxState c0 = {.expected = vr->child_ty[0], .vctx = vr->child_vc[0], .esc = vr->child_ec[0]};
        CtxState c1 = {.expected = vr->child_ty[1], .vctx = vr->child_vc[1], .esc = vr->child_ec[1]};
        CtxState c2 = {.expected = vr->child_ty[2], .vctx = vr->child_vc[2], .esc = vr->child_ec[2]};
        n->ch[0] = sample_valid_tree(r, vr->child_ty[0], ca, c0, fam_bias);
        n->ch[1] = sample_valid_tree(r, vr->child_ty[1], cb, c1, fam_bias);
        n->ch[2] = sample_valid_tree(r, vr->child_ty[2], cc, c2, fam_bias);
        n->size += n->ch[0]->size + n->ch[1]->size + n->ch[2]->size;
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/* Swift expression emitter for valid AST nodes                              */
/* ------------------------------------------------------------------------- */

static void emit_node(Buf *b, const Node *n, int *tmp_seq) {
    int id = (*tmp_seq)++;
    switch (n->rule) {
    case R_INT_LIT:       buf_printf(b, "%d", n->lit_i); break;
    case R_INT_PARAM:     buf_puts(b, "pI"); break;
    case R_BOOL_LIT:      buf_puts(b, n->lit_b ? "true" : "false"); break;
    case R_BOOL_PARAM:    buf_puts(b, "pB"); break;
    case R_DOUBLE_LIT:    buf_printf(b, "%.1f", n->lit_d); break;
    case R_STR_LIT:       buf_printf(b, "\"%s\"", n->lit_s); break;
    case R_STR_PARAM:     buf_puts(b, "pS"); break;
    case R_OPT_INT_NONE:  buf_puts(b, "(nil as Int?)"); break;
    case R_OPT_INT_PARAM: buf_puts(b, "pOI"); break;
    case R_OPT_BOX_NONE:  buf_puts(b, "(nil as CombBox?)"); break;
    case R_BOX_PARAM:     buf_puts(b, "pBox"); break;
    case R_TAG_LIT:
        buf_puts(b, (n->lit_i % 3 == 0) ? "CombTag.alpha" : (n->lit_i % 3 == 1) ? "CombTag.beta" : "CombTag.gamma");
        break;
    case R_TAG_PARAM:     buf_puts(b, "pTag"); break;

    case R_INT_NEG:
        buf_puts(b, "(0 &- (");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_INOUT_CALL:
        buf_printf(b, "({ () -> Int in var v%d: Int = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); combBump(&v%d, %d); return v%d }())", id, (n->lit_i % 5) + 1, id);
        break;
    case R_INT_AUTOCLOSURE:
        buf_printf(b, "combAuto(%s, ", n->lit_b ? "true" : "false");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_INT_ANY_OPEN:
        buf_puts(b, "combOpenAny(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_INT_SOME_CALL:
        buf_puts(b, "combUseSome(combMakeSome(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_GENERIC_CALL:
        buf_puts(b, "combAssocInt(CombIntWrap(item: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_COMBO_PQ:
        buf_puts(b, "combNeedPQ(CombBoth(val: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_OPT_BOX_VAL:
        buf_puts(b, "((");
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ")?.val ?? %d)", n->lit_i);
        break;
    case R_INT_STR_COUNT:
        buf_puts(b, "(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ").count");
        break;
    case R_INT_DOUBLE_ROUND:
        buf_puts(b, "Int((");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ").rounded())");
        break;
    case R_INT_ARR_SUM:
        buf_puts(b, "combArrSum(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_INT_TUP_FIRST:
        buf_puts(b, "(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ").0");
        break;
    case R_INT_RANGE_SUM:
        buf_puts(b, "combRangeSum(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_INT_WEAK_CAP:
        buf_printf(b, "({ () -> Int in let b%d = ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "; return combRunEscaping { [weak b%d] in return b%d?.val ?? -1 } }())", id, id);
        break;
    case R_INT_UNOWNED_CAP:
        buf_printf(b, "({ () -> Int in let b%d = ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "; return combRunEscaping { [unowned b%d] in return b%d.val } }())", id, id);
        break;
    case R_INT_NESTED_CLOSURE:
        buf_printf(b, "combApply(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") { x%d in let f%d: (Int) -> Int = { y%d in y%d &+ %d }; return f%d(x%d) }",
                   id, id, id, id, n->lit_i, id, id);
        break;
    case R_INT_MUT_CAP:
        buf_printf(b, "({ () -> Int in var acc%d: Int = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); combRunNonEsc { acc%d &+= %d }; return acc%d }())", id, n->lit_i, id);
        break;
    case R_INT_IF_LET:
        buf_printf(b, "({ () -> Int in if let u%d = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") { return u%d &+ %d } else { return %d } }())", id, n->lit_i, n->lit_i);
        break;
    case R_INT_GUARD_LET:
        buf_printf(b, "({ () -> Int in guard let u%d = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") else { return %d }; return u%d &+ 1 }())", n->lit_i, id);
        break;
    case R_INT_WHILE_LET:
        buf_printf(b, "({ () -> Int in var k%d = abs((", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") %% 4); var acc%d = 0; while let step%d = (k%d > 0 ? Optional(k%d) : nil) { acc%d &+= step%d; k%d -= 1 }; return acc%d }())",
                   id, id, id, id, id, id, id, id);
        break;
    case R_INT_SWITCH_TAG:
        buf_printf(b, "({ () -> Int in switch (");
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") { case .alpha: return %d; case .beta: return %d; case .gamma: return %d } }())",
                   n->lit_i, n->lit_i + 1, n->lit_i + 2);
        break;
    case R_INT_DEFER_BOX:
        buf_printf(b, "({ () -> Int in let box%d = CombBox(val: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); let _ = { defer { box%d.val &+= 1 }; box%d.val &+= %d }(); return box%d.val }())",
                   id, id, n->lit_i, id);
        break;
    case R_INT_DO_CATCH:
        buf_puts(b, "({ () -> Int in do { return try combMaybeThrow(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") } catch CombErr.bad(let c%d) { return c%d &+ %d } catch { return 0 } }())",
                   id, id, n->lit_i);
        break;

    case R_BOOL_NOT:
        buf_puts(b, "!(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_BOOL_TUP_SECOND:
        buf_puts(b, "(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ").1");
        break;
    case R_OPT_INT_SOME:
        buf_puts(b, "Optional(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_OPT_BOX_SOME:
        buf_puts(b, "Optional(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_BOX_MAKE:
        buf_puts(b, "CombBox(val: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")");
        break;
    case R_ANY_P_MAKE:
        buf_puts(b, "(CombBoth(val: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ") as any CombP)");
        break;
    case R_ARR_SINGLE:
        buf_puts(b, "[");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "]");
        break;

    case R_INT_ADD:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") &+ (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_INT_SUB:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") &- (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_INT_MUL:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") &* ((");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, ") % 7))");
        break;
    case R_INT_COALESCE:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") ?? (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_INT_TRAILING_APPLY:
        buf_puts(b, "combApply2("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ", ");
        emit_node(b, n->ch[1], tmp_seq); buf_printf(b, ") { a%d, b%d in a%d &+ b%d }", id, id, id, id);
        break;
    case R_INT_PAIR_GENERIC:
        buf_puts(b, "combPairSame(CombBoth(val: "); emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "), CombBoth(val: "); emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_BOOL_LT:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") < (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_BOOL_EQ:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") == (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_BOOL_AND:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") && (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_BOOL_OR:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") || (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_DOUBLE_ADD:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") + (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_STR_CONCAT:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") + (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "))");
        break;
    case R_ARR_PAIR:
        buf_puts(b, "["); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ", ");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, "]");
        break;
    case R_TUP_MAKE:
        buf_puts(b, "("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ", ");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, ")");
        break;
    case R_INT_TERNARY:
        buf_puts(b, "(("); emit_node(b, n->ch[0], tmp_seq); buf_puts(b, ") ? (");
        emit_node(b, n->ch[1], tmp_seq); buf_puts(b, ") : (");
        emit_node(b, n->ch[2], tmp_seq); buf_puts(b, "))");
        break;
    case R_INT_DOUBLE_OPT:
        buf_printf(b, "({ () -> Int in let dd%d: Int?? = Optional(", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); if case .some(.some(let v%d)) = dd%d { return v%d &+ %d } else if case .some(nil) = dd%d { return -2 } else { return -3 } }())",
                   id, id, id, n->lit_i, id);
        break;
    case R_INT_DEFER_LIFO:
        buf_printf(b, "({ () -> Int in let b%d = CombBox(val: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); func step%d(_ bx: CombBox) -> Int { defer { bx.val = bx.val &* 2 }; defer { bx.val &+= 3 }; bx.val &+= %d; return bx.val }; let r%d = step%d(b%d); return r%d &+ b%d.val }())",
                   id, n->lit_i, id, id, id, id, id);
        break;
    case R_INT_TYPED_THROWS:
        buf_puts(b, "({ () -> Int in do { return try combTypedThrow(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ") } catch let e%d as CombErr { switch e%d { case .bad(let c%d): return c%d &+ %d } } catch { return -1 } }())",
                   id, id, id, id, n->lit_i);
        break;
    case R_INT_RETHROWS:
        buf_printf(b, "({ () -> Int in let v%d: Int = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); let a%d = combRethrow(v%d) { x in x &+ 2 }; let b%d = (try? combRethrow(v%d) { x in if x %% 2 == 0 { throw CombErr.bad(x) }; return x &* 3 }) ?? -5; return a%d &+ b%d }())",
                   id, id, id, id, id, id, id);
        break;
    case R_INT_TRY_OPT:
        buf_puts(b, "((try? combMaybeThrow(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")) ?? (");
        emit_node(b, n->ch[1], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_AUTO_SIDE_EFF:
        buf_printf(b, "({ () -> Int in var hits%d = 0; let f%d: Bool = (", id, id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); let res%d = combAuto(f%d, { () -> Int in hits%d &+= 1; return (", id, id, id);
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, ") }()); return res%d &+ (hits%d &* 10) }())", id, id);
        break;
    case R_INT_AUTO_THROW:
        buf_printf(b, "({ () -> Int in let x%d: Int = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); return (try? combAutoThrow(true, try combMaybeThrow(x%d))) ?? -7 }())", id);
        break;
    case R_INT_ESC_STORE:
        buf_printf(b, "({ () -> Int in let h%d = CombHolder(); let bx%d = CombBox(val: ", id, id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); h%d.cb = { [weak bx%d] in bx%d?.val &+= 1; return bx%d?.val ?? -1 }; let r1%d = h%d.run(); let r2%d = h%d.run(); return r1%d &+ r2%d }())",
                   id, id, id, id, id, id, id, id, id, id);
        break;
    case R_INT_NESTED_CAP_MUT:
        buf_printf(b, "({ () -> Int in var acc%d: Int = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); combRunNonEsc { combRunNonEsc { acc%d &+= %d }; acc%d &*= 2 }; return acc%d }())",
                   id, n->lit_i, id, id);
        break;
    case R_INT_CAP_EXPR_EVAL:
        buf_printf(b, "({ () -> Int in var m%d: Int = (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); let fn%d: () -> Int = { [snap = m%d] in snap &+ 1 }; m%d &+= 100; return combRunEscaping(fn%d) &+ m%d }())",
                   id, id, id, id, id);
        break;
    case R_INT_INOUT_SUBSCRIPT:
        buf_printf(b, "({ () -> Int in var g%d = CombGrid(a: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ", b: ");
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "); combBump(&g%d[1], %d); return g%d[0] &+ g%d[1] }())", id, n->lit_i, id, id);
        break;
    case R_INT_OPT_CHAIN_MUT:
        buf_printf(b, "({ () -> Int in let ob%d: CombBox? = ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "; ob%d?.val &+= (", id);
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "); return ob%d?.val ?? -4 }())", id);
        break;
    case R_INT_SWITCH_WHERE:
        buf_printf(b, "({ () -> Int in let t%d = ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "; let n%d: Int = (", id);
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "); var out%d = 0; switch t%d { case .alpha where n%d %% 2 == 0: out%d &+= 10; fallthrough; case .alpha: out%d &+= n%d; case .beta: out%d &+= 3; case .gamma: out%d &+= 5 }; return out%d }())",
                   id, id, id, id, id, id, id, id, id);
        break;
    case R_INT_SWITCH_TUPLE:
        buf_puts(b, "({ () -> Int in switch (");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ", ");
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, ") { case (.alpha, true): return %d; case (.alpha, false): return %d; case (.beta, _): return %d; case (.gamma, let fl%d): return fl%d ? 8 : 9 } }())",
                   n->lit_i, n->lit_i + 1, n->lit_i + 2, id, id);
        break;
    case R_INT_PROTO_EXT_DISP:
        buf_printf(b, "({ () -> Int in let v%d = CombExtImpl(val: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); return combDispatchExt(v%d) &+ v%d.dynTag() &+ v%d.statTag() }())", id, id, id);
        break;
    case R_INT_GEN_WHERE_SAME:
        buf_puts(b, "combSameItem(CombIntWrap(item: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "), CombIntWrap2(item: ");
        emit_node(b, n->ch[1], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_MULTI_CLOSURE:
        buf_puts(b, "combMulti(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ") { a in a &+ 1 } second: { b in b &* 2 &+ (");
        emit_node(b, n->ch[1], tmp_seq);
        buf_puts(b, ") }");
        break;
    case R_INT_COW_INOUT:
        buf_printf(b, "({ () -> Int in var arr%d: [Int] = [", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ", ");
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "]; let snap%d = arr%d; combMutArr(&arr%d, %d); return combArrSum(arr%d) &+ combArrSum(snap%d) }())",
                   id, id, id, n->lit_i, id, id);
        break;
    case R_INT_WEAK_DEINIT:
        buf_printf(b, "({ () -> Int in let h%d = CombHolder(); let v%d: Int = (", id, id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); do { let bx%d = CombBox(val: v%d); h%d.cb = { [weak bx%d] in bx%d?.val ?? -99 } }; return h%d.run() }())",
                   id, id, id, id, id, id);
        break;
    case R_INT_CLASS_OVERRIDE:
        buf_printf(b, "({ () -> Int in let base%d: CombBase = CombSub(delta: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); return base%d.work(%d) }())", id, n->lit_i);
        break;
    case R_INT_INDIRECT_ENUM:
        buf_puts(b, "combTreeSum(CombTree.node(.leaf(");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "), .leaf(");
        emit_node(b, n->ch[1], tmp_seq);
        buf_puts(b, ")))");
        break;
    case R_INT_MULTI_PAYLOAD:
        buf_puts(b, "combRichScore(CombRich.both(CombBox(val: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, "), ");
        emit_node(b, n->ch[1], tmp_seq);
        buf_puts(b, "))");
        break;
    case R_INT_DICT_DEFAULT:
        buf_printf(b, "({ () -> Int in var d%d: [String: Int] = [:]; let k%d = ", id, id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "; d%d[k%d, default: %d] &+= (", id, id, n->lit_i);
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "); return d%d[k%d, default: 0] }())", id, id);
        break;
    case R_INT_OPT_MAP_FLAT:
        buf_puts(b, "((");
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ").map { $0 &+ %d }.flatMap { $0 %% 2 == 0 ? Optional($0 &* 3) : nil } ?? -6)", n->lit_i);
        break;
    case R_INT_KEYPATH_MUT:
        buf_printf(b, "({ () -> Int in let b%d = CombBox(val: (", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, ").val); b%d[keyPath: \\CombBox.val] &+= (", id);
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "); return b%d[keyPath: \\CombBox.val] }())", id);
        break;
    case R_INT_DIDSET_INOUT:
        buf_printf(b, "({ () -> Int in var w%d = CombWatch(value: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); combBump(&w%d.value, ", id);
        emit_node(b, n->ch[1], tmp_seq);
        buf_printf(b, "); return w%d.value &+ w%d.hits }())", id, id);
        break;
    case R_INT_LAZY_VAR:
        buf_printf(b, "({ () -> Int in let l%d = CombLazy(base: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); l%d.base &+= 3; return l%d.computed &+ l%d.computed }())", id, id, id);
        break;
    case R_INT_EXIST_CAST:
        buf_printf(b, "({ () -> Int in let p%d: any CombP = ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "; if let b%d = p%d as? CombBoth { return b%d.extra() }; return p%d is CombOnlyP ? 11 : 12 }())",
                   id, id, id, id);
        break;
    case R_INT_COND_CONF:
        buf_puts(b, "combUseSome(CombWrap(inner: CombOnlyP(val: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")))");
        break;
    case R_INT_SELF_PROTO:
        buf_puts(b, "combBumpSelf(CombSelfVal(n: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ")).n");
        break;
    case R_INT_DEFER_THROW:
        buf_printf(b, "({ () -> Int in let b%d = CombBox(val: ", id);
        emit_node(b, n->ch[0], tmp_seq);
        buf_printf(b, "); do { try combDeferThrow(b%d) } catch { b%d.val &+= 10 }; return b%d.val }())",
                   id, id, id);
        break;
    case R_INT_CONV_INIT:
        buf_puts(b, "CombSub(scaled: ");
        emit_node(b, n->ch[0], tmp_seq);
        buf_puts(b, ").work(4)");
        break;
    default:
        die("unhandled valid rule %d", (int)n->rule);
    }
}

/* Shared valid support module compiled alongside every test case */
static const char *SUPPORT_SWIFT =
    "protocol CombP {\n"
    "    func score() -> Int\n"
    "}\n"
    "protocol CombQ {\n"
    "    func extra() -> Int\n"
    "}\n"
    "protocol CombAssoc {\n"
    "    associatedtype Item\n"
    "    var item: Item { get }\n"
    "}\n"
    "struct CombBoth: CombP, CombQ {\n"
    "    var val: Int\n"
    "    func score() -> Int { val &+ 1 }\n"
    "    func extra() -> Int { val &* 2 }\n"
    "}\n"
    "struct CombOnlyP: CombP {\n"
    "    var val: Int\n"
    "    func score() -> Int { val &+ 3 }\n"
    "}\n"
    "struct CombOtherP: CombP {\n"
    "    var val: Int\n"
    "    func score() -> Int { val &- 2 }\n"
    "}\n"
    "struct CombIntWrap: CombAssoc {\n"
    "    var item: Int\n"
    "}\n"
    "struct CombStrWrap: CombAssoc {\n"
    "    var item: String\n"
    "}\n"
    "struct CombCounter {\n"
    "    var n: Int\n"
    "    mutating func inc() { n &+= 1 }\n"
    "}\n"
    "final class CombBox {\n"
    "    var val: Int\n"
    "    init(val: Int) { self.val = val }\n"
    "}\n"
    "class CombBase {\n"
    "    func work(_ n: Int) -> Int { n }\n"
    "}\n"
    "enum CombTag {\n"
    "    case alpha, beta, gamma\n"
    "}\n"
    "enum CombPayload {\n"
    "    case num(Int)\n"
    "    case str(String)\n"
    "}\n"
    "enum CombErr: Error {\n"
    "    case bad(Int)\n"
    "}\n"
    "func combBump(_ x: inout Int, _ d: Int) {\n"
    "    x &+= d\n"
    "}\n"
    "func combAuto(_ flag: Bool, _ val: @autoclosure () -> Int) -> Int {\n"
    "    flag ? val() : 7\n"
    "}\n"
    "func combOpenAny(_ p: any CombP) -> Int {\n"
    "    func helper<T: CombP>(_ x: T) -> Int { x.score() }\n"
    "    return helper(p)\n"
    "}\n"
    "func combMakeSome(_ x: Int) -> some CombP {\n"
    "    CombOnlyP(val: x)\n"
    "}\n"
    "func combUseSome<T: CombP>(_ x: T) -> Int {\n"
    "    x.score()\n"
    "}\n"
    "func combAssocInt<T: CombAssoc>(_ x: T) -> Int where T.Item == Int {\n"
    "    x.item\n"
    "}\n"
    "func combNeedPQ(_ x: any CombP & CombQ) -> Int {\n"
    "    x.score() &+ x.extra()\n"
    "}\n"
    "func combPairSame<T: CombP>(_ a: T, _ b: T) -> Int {\n"
    "    a.score() &+ b.score()\n"
    "}\n"
    "func combPairSameAssoc<T: CombAssoc>(_ a: T, _ b: T) -> Int {\n"
    "    _ = (a, b)\n"
    "    return 1\n"
    "}\n"
    "func combArrSum(_ xs: [Int]) -> Int {\n"
    "    var s = 0\n"
    "    for x in xs { s &+= x }\n"
    "    return s\n"
    "}\n"
    "func combRangeSum(_ n: Int) -> Int {\n"
    "    let k = abs(n % 5)\n"
    "    var s = 0\n"
    "    for i in 0..<k { s &+= i }\n"
    "    return s\n"
    "}\n"
    "func combRunEscaping(_ fn: @escaping () -> Int) -> Int {\n"
    "    let saved = fn\n"
    "    return saved()\n"
    "}\n"
    "func combRunNonEsc(_ fn: () -> Void) {\n"
    "    fn()\n"
    "}\n"
    "func combApply(_ x: Int, _ fn: (Int) -> Int) -> Int {\n"
    "    fn(x)\n"
    "}\n"
    "func combApply2(_ a: Int, _ b: Int, _ fn: (Int, Int) -> Int) -> Int {\n"
    "    fn(a, b)\n"
    "}\n"
    "func combMaybeThrow(_ x: Int) throws -> Int {\n"
    "    if x % 3 == 0 { throw CombErr.bad(x) }\n"
    "    return x &+ 5\n"
    "}\n"
    "func combTypedThrow(_ x: Int) throws(CombErr) -> Int {\n"
    "    if x % 2 == 0 { throw .bad(x) }\n"
    "    return x &+ 4\n"
    "}\n"
    "func combRethrow(_ x: Int, _ fn: (Int) throws -> Int) rethrows -> Int {\n"
    "    try fn(x)\n"
    "}\n"
    "func combAutoThrow(_ flag: Bool, _ val: @autoclosure () throws -> Int) rethrows -> Int {\n"
    "    flag ? try val() : 11\n"
    "}\n"
    "func combTwoInout(_ a: inout Int, _ b: inout Int) {\n"
    "    let t = a; a = b; b = t\n"
    "}\n"
    "final class CombHolder {\n"
    "    var cb: (() -> Int)?\n"
    "    func run() -> Int { cb?() ?? 0 }\n"
    "}\n"
    "struct CombGrid {\n"
    "    var a: Int\n"
    "    var b: Int\n"
    "    subscript(idx: Int) -> Int {\n"
    "        get { idx == 0 ? a : b }\n"
    "        set { if idx == 0 { a = newValue } else { b = newValue } }\n"
    "    }\n"
    "    subscript(readonly idx: Int) -> Int {\n"
    "        get { idx == 0 ? a : b }\n"
    "    }\n"
    "}\n"
    "struct CombIntWrap2: CombAssoc {\n"
    "    var item: Int\n"
    "}\n"
    "func combSameItem<T: CombAssoc, U: CombAssoc>(_ a: T, _ b: U) -> Int where T.Item == U.Item, T.Item == Int {\n"
    "    a.item &+ b.item\n"
    "}\n"
    "protocol CombExtP {\n"
    "    func dynTag() -> Int\n"
    "}\n"
    "extension CombExtP {\n"
    "    func dynTag() -> Int { 10 }\n"
    "    func statTag() -> Int { 20 }\n"
    "}\n"
    "extension CombP where Self: CombQ {\n"
    "    func pqBonus() -> Int { score() &+ extra() }\n"
    "}\n"
    "struct CombExtImpl: CombExtP {\n"
    "    var val: Int\n"
    "    func dynTag() -> Int { val &+ 100 }\n"
    "    func statTag() -> Int { val &+ 200 }\n"
    "}\n"
    "func combDispatchExt<T: CombExtP>(_ x: T) -> Int {\n"
    "    x.dynTag() &+ x.statTag()\n"
    "}\n"
    "func combMulti(_ x: Int, first: (Int) -> Int, second: (Int) -> Int) -> Int {\n"
    "    first(x) &+ second(x)\n"
    "}\n"
    "func combMutArr(_ xs: inout [Int], _ d: Int) {\n"
    "    if !xs.isEmpty { xs[0] &+= d }\n"
    "    xs.append(d)\n"
    "}\n"
    "class CombSub: CombBase {\n"
    "    let delta: Int\n"
    "    init(delta: Int) { self.delta = delta }\n"
    "    convenience init(scaled x: Int) { self.init(delta: x &* 3) }\n"
    "    override func work(_ n: Int) -> Int { super.work(n) &+ delta }\n"
    "}\n"
    "indirect enum CombTree {\n"
    "    case leaf(Int)\n"
    "    case node(CombTree, CombTree)\n"
    "}\n"
    "func combTreeSum(_ t: CombTree) -> Int {\n"
    "    switch t {\n"
    "    case .leaf(let v): return v\n"
    "    case .node(let l, let r): return combTreeSum(l) &+ combTreeSum(r)\n"
    "    }\n"
    "}\n"
    "enum CombRich {\n"
    "    case empty\n"
    "    case text(String)\n"
    "    case both(CombBox, String)\n"
    "}\n"
    "func combRichScore(_ r: CombRich) -> Int {\n"
    "    switch r {\n"
    "    case .empty: return 0\n"
    "    case .text(let s): return s.count\n"
    "    case .both(let bx, let s): return bx.val &+ s.count\n"
    "    }\n"
    "}\n"
    "struct CombWatch {\n"
    "    var hits: Int = 0\n"
    "    var value: Int { didSet { hits &+= 1 } }\n"
    "    init(value: Int) { self.value = value }\n"
    "}\n"
    "final class CombLazy {\n"
    "    var base: Int\n"
    "    lazy var computed: Int = { self.base &* 2 &+ 1 }()\n"
    "    init(base: Int) { self.base = base }\n"
    "}\n"
    "struct CombWrap<T> {\n"
    "    var inner: T\n"
    "}\n"
    "extension CombWrap: CombP where T: CombP {\n"
    "    func score() -> Int { inner.score() &+ 5 }\n"
    "}\n"
    "protocol CombSelfP {\n"
    "    func bumped() -> Self\n"
    "}\n"
    "struct CombSelfVal: CombSelfP {\n"
    "    var n: Int\n"
    "    func bumped() -> CombSelfVal { CombSelfVal(n: n &+ 1) }\n"
    "}\n"
    "func combBumpSelf<T: CombSelfP>(_ x: T) -> T {\n"
    "    x.bumped()\n"
    "}\n"
    "func combDeferThrow(_ b: CombBox) throws {\n"
    "    defer { b.val = b.val &* 3 }\n"
    "    defer { b.val &+= 2 }\n"
    "    if b.val % 2 == 0 { throw CombErr.bad(b.val) }\n"
    "    b.val &+= 1\n"
    "}\n";

/* ------------------------------------------------------------------------- */
/* Negative "trees with one mistake" rule table (55 rules, 5 families)       */
/* ------------------------------------------------------------------------- */

typedef struct {
    int id;
    FamilyId family;
    const char *name;
    int default_tier; /* 3 = soundness/breaks valid callers, 4 = harmless invalid accepted */
    int arity;
    TyId child_ty[2];
} NegRule;

static const NegRule NEG_RULES[] = {
    /* Family 0: Types (10 soundness rules) */
    {0,  FAM_TYPES,   "type_assign_int_to_string",       3, 1, {TY_INT}},
    {1,  FAM_TYPES,   "type_assign_opt_to_nonopt",       3, 1, {TY_OPT_INT}},
    {2,  FAM_TYPES,   "type_assign_double_to_int",       3, 1, {TY_DOUBLE}},
    {3,  FAM_TYPES,   "type_assign_bool_to_int",         3, 1, {TY_BOOL}},
    {4,  FAM_TYPES,   "type_array_elem_mismatch",        3, 2, {TY_INT, TY_STRING}},
    {5,  FAM_TYPES,   "type_tuple_elem_mismatch",        3, 2, {TY_INT, TY_STRING}},
    {6,  FAM_TYPES,   "type_fn_param_mismatch",          3, 1, {TY_INT}},
    {7,  FAM_TYPES,   "type_some_return_as_concrete",    3, 1, {TY_INT}},
    {8,  FAM_TYPES,   "type_any_call_concrete_param",    3, 1, {TY_ANY_P}},
    {9,  FAM_TYPES,   "type_inout_missing_amp",          3, 1, {TY_INT}},

    /* Family 1: Expressions & operators (10 soundness rules) */
    {10, FAM_EXPR,    "expr_add_int_string",             3, 2, {TY_INT, TY_STRING}},
    {11, FAM_EXPR,    "expr_opt_chain_no_unwrap",        3, 1, {TY_OPT_BOX}},
    {12, FAM_EXPR,    "expr_nil_coalesce_type_mismatch", 3, 2, {TY_OPT_INT, TY_STRING}},
    {13, FAM_EXPR,    "expr_ternary_cond_not_bool",      3, 2, {TY_INT, TY_INT}},
    {14, FAM_EXPR,    "expr_ternary_branch_mismatch",    3, 2, {TY_BOOL, TY_STRING}},
    {15, FAM_EXPR,    "expr_tuple_oob_index",            3, 1, {TY_TUP_IB}},
    {16, FAM_EXPR,    "expr_range_mismatch",             3, 2, {TY_INT, TY_DOUBLE}},
    {17, FAM_EXPR,    "expr_assign_to_let",              3, 2, {TY_INT, TY_INT}},
    {18, FAM_EXPR,    "expr_inout_pass_let",             3, 1, {TY_INT}},
    {19, FAM_EXPR,    "expr_mutating_on_let_struct",     3, 1, {TY_INT}},

    /* Family 2: Closures & captures (10 soundness rules) */
    {20, FAM_CLOSURE, "closure_escape_nonescaping",      3, 1, {TY_INT}},
    {21, FAM_CLOSURE, "closure_capture_inout_escaping",  3, 1, {TY_INT}},
    {22, FAM_CLOSURE, "closure_weak_missing_opt",        3, 1, {TY_BOX}},
    {23, FAM_CLOSURE, "closure_capture_list_mutate",     3, 2, {TY_INT, TY_INT}},
    {24, FAM_CLOSURE, "closure_self_implicit_escaping",  3, 1, {TY_INT}},
    {25, FAM_CLOSURE, "closure_ret_type_mismatch",       3, 2, {TY_INT, TY_STRING}},
    {26, FAM_CLOSURE, "closure_trailing_wrong_arity",    3, 1, {TY_INT}},
    {27, FAM_CLOSURE, "closure_unowned_nonclass",        3, 1, {TY_INT}},
    {28, FAM_CLOSURE, "closure_autoclosure_brace_pass",  3, 1, {TY_INT}},
    {29, FAM_CLOSURE, "closure_nested_ret_mismatch",     3, 1, {TY_INT}},

    /* Family 3: Generics & constraints (10 soundness rules) */
    {30, FAM_GENERIC, "gen_missing_conformance",         3, 1, {TY_STRING}},
    {31, FAM_GENERIC, "gen_where_assoc_mismatch",        3, 1, {TY_STRING}},
    {32, FAM_GENERIC, "gen_composition_missing_q",       3, 1, {TY_INT}},
    {33, FAM_GENERIC, "gen_return_concrete_for_t",       3, 1, {TY_INT}},
    {34, FAM_GENERIC, "gen_same_type_two_params",        3, 2, {TY_INT, TY_INT}},
    {35, FAM_GENERIC, "gen_assoc_type_assign_mismatch",  3, 1, {TY_INT}},
    {36, FAM_GENERIC, "gen_existential_as_concrete_same",3, 2, {TY_INT, TY_STRING}},
    {37, FAM_GENERIC, "gen_opaque_branch_mismatch",      3, 2, {TY_BOOL, TY_INT}},
    {38, FAM_GENERIC, "gen_shadowed_missing_method",     3, 1, {TY_INT}},
    {39, FAM_GENERIC, "gen_where_class_bound_struct",    3, 1, {TY_INT}},

    /* Family 4: Statements & patterns (10 soundness rules) */
    {40, FAM_STMT,    "stmt_if_let_non_optional",        3, 1, {TY_INT}},
    {41, FAM_STMT,    "stmt_guard_let_falls_through",    3, 2, {TY_OPT_INT, TY_INT}},
    {42, FAM_STMT,    "stmt_switch_non_exhaustive",      3, 2, {TY_TAG, TY_INT}},
    {43, FAM_STMT,    "stmt_switch_binding_mismatch",    3, 1, {TY_INT}},
    {44, FAM_STMT,    "stmt_while_let_non_optional",     3, 1, {TY_INT}},
    {45, FAM_STMT,    "stmt_defer_contains_return",      3, 1, {TY_INT}},
    {46, FAM_STMT,    "stmt_do_catch_missing_try",       3, 1, {TY_INT}},
    {47, FAM_STMT,    "stmt_non_throwing_calls_throw",   3, 1, {TY_INT}},
    {48, FAM_STMT,    "stmt_void_func_returns_value",    3, 1, {TY_INT}},
    {49, FAM_STMT,    "stmt_missing_return_branch",      3, 2, {TY_BOOL, TY_INT}},

    /* Tier 4 harmless invalid rules (5 rules, one per family) */
    {50, FAM_TYPES,   "t4_private_type_in_internal_sig", 4, 1, {TY_INT}},
    {51, FAM_EXPR,    "t4_let_uninitialized_unused",     4, 1, {TY_INT}},
    {52, FAM_CLOSURE, "t4_missing_override_kw",          4, 1, {TY_INT}},
    {53, FAM_GENERIC, "t4_redundant_final_on_struct",    4, 1, {TY_INT}},
    {54, FAM_STMT,    "t4_fallthrough_last_case",        4, 2, {TY_TAG, TY_INT}},

    /* Adversarial soundness negative rules (25 rules, 5 per family) */
    {55, FAM_TYPES,   "type_double_opt_to_single",       3, 1, {TY_OPT_INT}},
    {56, FAM_TYPES,   "type_weak_non_optional",          3, 1, {TY_BOX}},
    {57, FAM_TYPES,   "type_weak_on_struct",             3, 1, {TY_INT}},
    {58, FAM_TYPES,   "type_escaping_var_attr",          3, 1, {TY_INT}},
    {59, FAM_TYPES,   "type_fn_inout_mismatch",          3, 1, {TY_INT}},
    {60, FAM_EXPR,    "expr_readonly_subscript_assign",  3, 2, {TY_INT, TY_INT}},
    {61, FAM_EXPR,    "expr_tuple_label_mismatch",       3, 2, {TY_INT, TY_BOOL}},
    {62, FAM_EXPR,    "expr_prefix_bang_int",            3, 1, {TY_INT}},
    {63, FAM_EXPR,    "expr_double_plus_eq_int",         3, 2, {TY_DOUBLE, TY_INT}},
    {64, FAM_EXPR,    "expr_opt_chain_mut_let_struct",   3, 1, {TY_INT}},
    {65, FAM_CLOSURE, "closure_store_nonescaping",      3, 1, {TY_INT}},
    {66, FAM_CLOSURE, "closure_cap_expr_mutate",         3, 2, {TY_INT, TY_INT}},
    {67, FAM_CLOSURE, "closure_throw_to_nonthrow",       3, 1, {TY_INT}},
    {68, FAM_CLOSURE, "closure_rethrows_direct_throw",   3, 1, {TY_INT}},
    {69, FAM_CLOSURE, "closure_multi_label_mismatch",    3, 2, {TY_INT, TY_INT}},
    {70, FAM_GENERIC, "gen_where_same_item_mismatch",    3, 2, {TY_INT, TY_STRING}},
    {71, FAM_GENERIC, "gen_where_eq_int_violated",       3, 1, {TY_STRING}},
    {72, FAM_GENERIC, "gen_ext_where_self_q_missing",    3, 1, {TY_INT}},
    {73, FAM_GENERIC, "gen_self_nonfinal_class",       3, 1, {TY_INT}},
    {74, FAM_GENERIC, "gen_assoc_existential_as_int",    3, 1, {TY_INT}},
    {75, FAM_STMT,    "stmt_switch_where_nonexhaustive", 3, 2, {TY_TAG, TY_INT}},
    {76, FAM_STMT,    "stmt_switch_tuple_missing_arm",   3, 2, {TY_TAG, TY_BOOL}},
    {77, FAM_STMT,    "stmt_switch_ft_into_binding",     3, 1, {TY_INT}},
    {78, FAM_STMT,    "stmt_defer_contains_throw",       3, 1, {TY_INT}},
    {79, FAM_STMT,    "stmt_definite_init_one_branch",   3, 2, {TY_BOOL, TY_INT}},

    /* Round 3 hard-mode negative rules (20 rules, 80..99) */
    {80, FAM_TYPES,   "class_missing_super_init",        3, 1, {TY_INT}},
    {81, FAM_TYPES,   "class_override_nonexistent",      3, 1, {TY_INT}},
    {82, FAM_TYPES,   "class_override_final",            3, 1, {TY_INT}},
    {83, FAM_TYPES,   "class_convenience_no_delegate",   3, 1, {TY_INT}},
    {84, FAM_EXPR,    "expr_keypath_readonly_assign",    3, 1, {TY_INT}},
    {85, FAM_EXPR,    "expr_dict_non_hashable_key",      3, 1, {TY_INT}},
    {86, FAM_EXPR,    "expr_inout_readonly_prop",        3, 1, {TY_INT}},
    {87, FAM_EXPR,    "expr_cast_as_unrelated",          3, 1, {TY_INT}},
    {88, FAM_CLOSURE, "closure_sendable_capture_var",    3, 1, {TY_INT}},
    {89, FAM_CLOSURE, "closure_nonescaping_in_array",    3, 1, {TY_INT}},
    {90, FAM_CLOSURE, "closure_lazy_let",                3, 1, {TY_INT}},
    {91, FAM_CLOSURE, "closure_willset_in_computed",     3, 1, {TY_INT}},
    {92, FAM_GENERIC, "gen_cond_conf_missing_bound",     3, 1, {TY_STRING}},
    {93, FAM_GENERIC, "gen_self_mismatch_generic",       3, 1, {TY_INT}},
    {94, FAM_GENERIC, "gen_proto_init_missing_required", 3, 1, {TY_INT}},
    {95, FAM_GENERIC, "gen_exist_mutating_on_let",       3, 1, {TY_INT}},
    {96, FAM_STMT,    "stmt_enum_missing_indirect",      3, 1, {TY_INT}},
    {97, FAM_STMT,    "stmt_enum_payload_arity",         3, 1, {TY_INT}},
    {98, FAM_STMT,    "stmt_guard_else_break_noloop",    3, 2, {TY_OPT_INT, TY_INT}},
    {99, FAM_STMT,    "stmt_for_case_binding_mismatch",  3, 1, {TY_INT}},
};

static constexpr int NEG_RULE_COUNT = (int)(sizeof(NEG_RULES) / sizeof(NEG_RULES[0]));

/* ------------------------------------------------------------------------- */
/* Program representation                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    char *code;
    size_t len;
} ProgFile;

typedef struct {
    ProgFile files[3]; /* 0: CombSupport.swift, 1: Comb.swift, 2: main.swift (if pos) */
    int nfiles;
    int subj_idx; /* always 1 (Comb.swift) */
    int main_idx; /* 2 for pos, -1 for neg */
    bool expect_invalid;
    FamilyId family;
    int rule_id;
    const char *rule_name;
    int default_tier;
    int tree_nodes;
    int idx;
    uint64_t seed;
} Program;

static void prog_free(Program *p) {
    for (int i = 0; i < p->nfiles; i++) c_free(p->files[i].code);
    memset(p, 0, sizeof(*p));
}

static Program prog_clone(const Program *p) {
    Program c = *p;
    for (int i = 0; i < p->nfiles; i++) {
        c.files[i].code = c_strdup(p->files[i].code);
    }
    return c;
}

static int count_lines(const char *s, size_t len) {
    int n = 0;
    for (size_t i = 0; i < len; i++) if (s[i] == '\n') n++;
    if (len > 0 && s[len - 1] != '\n') n++;
    return n;
}

/* Emit a negative tree with strictly valid children summing to target_size */
static Program gen_neg_program(int idx, uint64_t pseed) {
    Rng r;
    rng_seed(&r, pseed, (uint64_t)(idx + 100001));

    int ri = 0;
    if (g_opt.only_rule >= 0 && g_opt.only_rule < NEG_RULE_COUNT) {
        ri = g_opt.only_rule;
    } else if (g_opt.only_family >= 0 && g_opt.only_family < FAM_COUNT) {
        int cands[NEG_RULE_COUNT], nc = 0;
        for (int i = 0; i < NEG_RULE_COUNT; i++)
            if ((int)NEG_RULES[i].family == g_opt.only_family) cands[nc++] = i;
        ri = cands[rng_u64(&r) % (uint64_t)nc];
    } else {
        ri = idx % NEG_RULE_COUNT;
    }
    const NegRule *nr = &NEG_RULES[ri];

    int target_nodes = rng_range(&r, g_opt.neg_min, g_opt.neg_max);
    int rem = target_nodes - 1;
    Node *ch[2] = {nullptr, nullptr};
    int tree_nodes = 1;
    if (nr->arity == 1) {
        CtxState ctx = {.expected = nr->child_ty[0]};
        ch[0] = sample_valid_tree(&r, nr->child_ty[0], rem, ctx, (int)nr->family);
        tree_nodes += ch[0]->size;
    } else if (nr->arity == 2) {
        double split_sum = 0.0;
        for (int a = 1; a <= rem - 1; a++) {
            split_sum += g_ways[nr->child_ty[0]][a] * g_ways[nr->child_ty[1]][rem - a];
        }
        int a = rem / 2;
        if (split_sum > 0.0) {
            double pick = rng_unit(&r) * split_sum;
            double acc = 0.0;
            for (int k = 1; k <= rem - 1; k++) {
                double w = g_ways[nr->child_ty[0]][k] * g_ways[nr->child_ty[1]][rem - k];
                if (w <= 0.0) continue;
                acc += w;
                a = k;
                if (pick < acc) break;
            }
        }
        if (a < 1) a = 1;
        if (rem - a < 1) a = rem - 1;
        int b = rem - a;
        CtxState c0 = {.expected = nr->child_ty[0]};
        CtxState c1 = {.expected = nr->child_ty[1]};
        ch[0] = sample_valid_tree(&r, nr->child_ty[0], a, c0, (int)nr->family);
        ch[1] = sample_valid_tree(&r, nr->child_ty[1], b, c1, (int)nr->family);
        tree_nodes += ch[0]->size + ch[1]->size;
    }

    Buf b = {0};
    int tseq = 0;
    const char *sig =
        "func combNegEntry(_ pI: Int, _ pB: Bool, _ pS: String, _ pOI: Int?, _ pBox: CombBox, _ pTag: CombTag)";

    switch (nr->id) {
    /* Family 0: Types */
    case 0:
        buf_printf(&b, "%s -> String {\n    let x: String = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return x\n}\n");
        break;
    case 1:
        buf_printf(&b, "%s -> Int {\n    let x: Int = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return x\n}\n");
        break;
    case 2:
        buf_printf(&b, "%s -> Int {\n    let x: Int = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return x\n}\n");
        break;
    case 3:
        buf_printf(&b, "%s -> Int {\n    let x: Int = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return x\n}\n");
        break;
    case 4:
        buf_printf(&b, "%s -> [Int] {\n    let xs: [Int] = [", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ", ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "]\n    return xs\n}\n");
        break;
    case 5:
        buf_printf(&b, "%s -> (Int, Bool) {\n    let t: (Int, Bool) = (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ", ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n    return t\n}\n");
        break;
    case 6:
        buf_printf(&b, "%s -> Int {\n    let fn: (Int) -> Int = { (s: String) in return s.count }\n    return fn(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 7:
        buf_printf(&b, "%s -> Int {\n    let x: Int = combMakeSome(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    return x\n}\n");
        break;
    case 8:
        buf_printf(&b, "%s -> Int {\n    func needInt(_ v: Int) -> Int { v }\n    return needInt(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 9:
        buf_printf(&b, "%s -> Int {\n    var v = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    combBump(v, 1)\n    return v\n}\n");
        break;

    /* Family 1: Expressions & Operators */
    case 10:
        buf_printf(&b, "%s -> Int {\n    return (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") + (");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 11:
        buf_printf(&b, "%s -> Int {\n    let b: CombBox? = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    let r: Int = b?.val\n    return r\n}\n");
        break;
    case 12:
        buf_printf(&b, "%s -> Int {\n    return (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") ?? (");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 13:
        buf_printf(&b, "%s -> Int {\n    return (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") ? (");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ") : 0\n}\n");
        break;
    case 14:
        buf_printf(&b, "%s -> Int {\n    return (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") ? 1 : (");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 15:
        buf_printf(&b, "%s -> Int {\n    let t = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return t.2\n}\n");
        break;
    case 16:
        buf_printf(&b, "%s -> Int {\n    let rg = (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")..<(");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n    return rg.isEmpty ? 0 : 1\n}\n");
        break;
    case 17:
        buf_printf(&b, "%s -> Int {\n    let a = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    a = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    return a\n}\n");
        break;
    case 18:
        buf_printf(&b, "%s -> Int {\n    let a = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    combBump(&a, 1)\n    return a\n}\n");
        break;
    case 19:
        buf_printf(&b, "%s -> Int {\n    let c = CombCounter(n: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    c.inc()\n    return c.n\n}\n");
        break;

    /* Family 2: Closures & Captures */
    case 20:
        buf_printf(&b, "%s -> Int {\n    func leak(_ fn: () -> Int) -> Int { combRunEscaping(fn) }\n    let v = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return leak { v }\n}\n");
        break;
    case 21:
        buf_printf(&b, "%s -> Int {\n    func escInout(_ x: inout Int) -> Int {\n        return combRunEscaping { x &+= 1; return x }\n    }\n    var v = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return escInout(&v)\n}\n");
        break;
    case 22:
        buf_printf(&b, "%s -> Int {\n    let b = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return combRunEscaping { [weak b] in return b.val }\n}\n");
        break;
    case 23:
        buf_printf(&b, "%s -> Int {\n    let x = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    let y = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    return combRunEscaping { [x] in x = y; return x }\n}\n");
        break;
    case 24:
        buf_printf(&b, "class CombNegHost {\n    var k: Int = 1\n    %s -> Int {\n        let d = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n        return combRunEscaping { k &+ d }\n    }\n}\n");
        break;
    case 25:
        buf_printf(&b, "%s -> Int {\n    let fn: (Int) -> Int = { x in\n        if x > 0 { return ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " }\n        return ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    }\n    return fn(pI)\n}\n");
        break;
    case 26:
        buf_printf(&b, "%s -> Int {\n    return combApply(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") { (a: Int, b: Int) in a &+ b }\n}\n");
        break;
    case 27:
        buf_printf(&b, "%s -> Int {\n    let x = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return combRunEscaping { [unowned x] in return x }\n}\n");
        break;
    case 28:
        buf_printf(&b, "%s -> Int {\n    return combAuto(pB, { ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " })\n}\n");
        break;
    case 29:
        buf_printf(&b, "%s -> Int {\n    return combApply(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") { x in\n        let inner: () -> Bool = { x &+ 1 }\n        return inner() ? 1 : 0\n    }\n}\n");
        break;

    /* Family 3: Generics & Constraints */
    case 30:
        buf_printf(&b, "%s -> Int {\n    return combUseSome(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 31:
        buf_printf(&b, "%s -> Int {\n    return combAssocInt(CombStrWrap(item: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "))\n}\n");
        break;
    case 32:
        buf_printf(&b, "%s -> Int {\n    return combNeedPQ(CombOnlyP(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "))\n}\n");
        break;
    case 33:
        buf_printf(&b, "%s -> Int {\n    func badRet<T: CombP>(_ x: T) -> T {\n        _ = x\n        return CombOnlyP(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    }\n    return badRet(CombOnlyP(val: pI)).score()\n}\n");
        break;
    case 34:
        buf_printf(&b, "%s -> Int {\n    return combPairSame(CombOnlyP(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "), CombOtherP(val: ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "))\n}\n");
        break;
    case 35:
        buf_printf(&b, "%s -> Int {\n    func badAssoc<T: CombAssoc>(_ x: T) -> Int where T.Item == String {\n        return x.item\n    }\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return badAssoc(CombStrWrap(item: pS))\n}\n");
        break;
    case 36:
        buf_printf(&b, "%s -> Int {\n    let a: any CombAssoc = CombIntWrap(item: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    let b: any CombAssoc = CombStrWrap(item: ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n    return combPairSameAssoc(a, b)\n}\n");
        break;
    case 37:
        buf_printf(&b, "%s -> Int {\n    func badOpaque(_ flag: Bool) -> some CombP {\n        if flag { return CombOnlyP(val: ", sig);
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ") }\n        return CombOtherP(val: 1)\n    }\n    return combUseSome(badOpaque(");
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "))\n}\n");
        break;
    case 38:
        buf_printf(&b, "%s -> Int {\n    func badMem<T: CombP>(_ x: T) -> Int { return x.noSuchMethod() }\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return badMem(CombOnlyP(val: pI))\n}\n");
        break;
    case 39:
        buf_printf(&b, "%s -> Int {\n    func needObj<T: AnyObject>(_ x: T) -> Int { _ = x; return 1 }\n    return needObj(CombOnlyP(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "))\n}\n");
        break;

    /* Family 4: Statements & Patterns */
    case 40:
        buf_printf(&b, "%s -> Int {\n    if let y = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " { return y }\n    return 0\n}\n");
        break;
    case 41:
        buf_printf(&b, "%s -> Int {\n    guard let y = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " else {\n        let z = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n        _ = z\n    }\n    return y\n}\n");
        break;
    case 42:
        buf_printf(&b, "%s -> Int {\n    switch ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " {\n    case .alpha: return ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    case .beta: return 2\n    }\n}\n");
        break;
    case 43:
        buf_printf(&b, "%s -> Int {\n    let p = CombPayload.num(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    switch p {\n    case .num(let s): return s.count\n    case .str(let n): return n\n    }\n}\n");
        break;
    case 44:
        buf_printf(&b, "%s -> Int {\n    while let y = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " { return y }\n    return 0\n}\n");
        break;
    case 45:
        buf_printf(&b, "%s -> Int {\n    defer { return ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " }\n    return 0\n}\n");
        break;
    case 46:
        buf_printf(&b, "%s -> Int {\n    do {\n        return combMaybeThrow(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    } catch {\n        return 0\n    }\n}\n");
        break;
    case 47:
        buf_printf(&b, "%s -> Int {\n    return try combMaybeThrow(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 48:
        buf_printf(&b, "%s {\n    return ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n}\n");
        break;
    case 49:
        buf_printf(&b, "%s -> Int {\n    if ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " {\n        return ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    }\n}\n");
        break;

    /* Tier 4 harmless invalid rules */
    case 50:
        buf_printf(&b, "private struct CombHidden { var v: Int }\n%s -> CombHidden {\n    return CombHidden(v: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 51:
        buf_printf(&b, "%s -> Int {\n    let unusedConst: Int\n    _ = unusedConst\n    return ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n}\n");
        break;
    case 52:
        buf_printf(&b, "class CombNegSub: CombBase {\n    func work(_ n: Int) -> Int {\n        return n &+ ");
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    }\n}\n");
        break;
    case 53:
        buf_printf(&b, "struct CombBadFinal {\n    final var k: Int = ");
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n}\n");
        break;
    case 54:
        buf_printf(&b, "%s -> Int {\n    switch ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " {\n    case .alpha: return ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    case .beta: return 2\n    case .gamma: fallthrough\n    }\n}\n");
        break;
    /* Adversarial soundness negative rules (55..79) */
    case 55:
        buf_printf(&b, "%s -> Int? {\n    let dd: Int?? = Optional(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    let x: Int? = dd\n    return x\n}\n");
        break;
    case 56:
        buf_printf(&b, "%s -> Int {\n    weak var w: CombBox = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return w.val\n}\n");
        break;
    case 57:
        buf_printf(&b, "%s -> Int {\n    weak var w: CombOnlyP? = CombOnlyP(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    return w?.val ?? 0\n}\n");
        break;
    case 58:
        buf_printf(&b, "%s -> Int {\n    let x: Int = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    let cb: @escaping () -> Int = { x }\n    return cb()\n}\n");
        break;
    case 59:
        buf_printf(&b, "%s -> Int {\n    let fn: (Int) -> Int = { (x: inout Int) in x &+= 1; return x }\n    return fn(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 60:
        buf_printf(&b, "%s -> Int {\n    var g = CombGrid(a: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ", b: 1)\n    g[readonly: 0] = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    return g.a\n}\n");
        break;
    case 61:
        buf_printf(&b, "%s -> Int {\n    func needLab(_ t: (x: Int, y: Bool)) -> Int { t.x }\n    let t: (a: Int, b: Bool) = (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ", ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ")\n    return needLab(t)\n}\n");
        break;
    case 62:
        buf_printf(&b, "%s -> Int {\n    let flag = !(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    return flag ? 1 : 0\n}\n");
        break;
    case 63:
        buf_printf(&b, "%s -> Int {\n    var d: Double = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    d += ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    return Int(d)\n}\n");
        break;
    case 64:
        buf_printf(&b, "%s -> Int {\n    let c: CombCounter? = CombCounter(n: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    c?.n &+= 1\n    return c?.n ?? 0\n}\n");
        break;
    case 65:
        buf_printf(&b, "%s -> Int {\n    let h = CombHolder()\n    let x = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    func stash(_ fn: () -> Int) { h.cb = fn }\n    stash { x }\n    return h.run()\n}\n");
        break;
    case 66:
        buf_printf(&b, "%s -> Int {\n    let x = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    let y = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    return combRunEscaping { [snap = x] in snap = y; return snap }\n}\n");
        break;
    case 67:
        buf_printf(&b, "%s -> Int {\n    return combApply(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") { x in try combMaybeThrow(x) }\n}\n");
        break;
    case 68:
        buf_printf(&b, "func combBadRethrow(_ x: Int, _ fn: (Int) throws -> Int) rethrows -> Int {\n    if x == 0 { throw CombErr.bad(x) }\n    return try fn(x)\n}\n%s -> Int {\n    return combBadRethrow(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") { $0 }\n}\n");
        break;
    case 69:
        buf_printf(&b, "%s -> Int {\n    return combMulti(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") { $0 } wrongLabel: { $0 &+ (");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ") }\n}\n");
        break;
    case 70:
        buf_printf(&b, "%s -> Int {\n    return combSameItem(CombIntWrap(item: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "), CombStrWrap(item: ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "))\n}\n");
        break;
    case 71:
        buf_printf(&b, "%s -> Int {\n    func onlyInt<T>(_ x: T) -> Int where T == Int { x }\n    return onlyInt(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 72:
        buf_printf(&b, "%s -> Int {\n    let x = CombOnlyP(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    return x.pqBonus()\n}\n");
        break;
    case 73:
        buf_printf(&b, "class CombBadSelf: CombSelfP {\n    var n: Int = 0\n    func bumped() -> CombBadSelf { CombBadSelf() }\n}\n%s -> Int {\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return CombBadSelf().n\n}\n");
        break;
    case 74:
        buf_printf(&b, "%s -> Int {\n    let a: any CombAssoc = CombIntWrap(item: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    let r: Int = a.item\n    return r\n}\n");
        break;
    case 75:
        buf_printf(&b, "%s -> Int {\n    switch ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " {\n    case .alpha where pB: return ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    case .beta: return 2\n    case .gamma: return 3\n    }\n}\n");
        break;
    case 76:
        buf_printf(&b, "%s -> Int {\n    switch (", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ", ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, ") {\n    case (.alpha, true): return 1\n    case (.beta, _): return 2\n    case (.gamma, _): return 3\n    }\n}\n");
        break;
    case 77:
        buf_printf(&b, "%s -> Int {\n    let p = CombPayload.num(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    switch p {\n    case .num: fallthrough\n    case .str(let s): return s.count\n    }\n}\n");
        break;
    case 78:
        buf_printf(&b, "func combBadDeferThrow(_ x: Int) throws -> Int {\n    defer { throw CombErr.bad(x) }\n    return x\n}\n%s -> Int {\n    return (try? combBadDeferThrow(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")) ?? 0\n}\n");
        break;
    case 79:
        buf_printf(&b, "%s -> Int {\n    let r: Int\n    if ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " {\n        r = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "\n    }\n    return r\n}\n");
        break;
    /* Round 3 hard-mode negative rules (80..99) */
    case 80:
        buf_printf(&b, "class CombNoSuper: CombSub {\n    var extra: Int\n    init(extra: Int) {\n        self.extra = extra\n    }\n}\n%s -> Int {\n    return CombNoSuper(extra: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ").extra\n}\n");
        break;
    case 81:
        buf_printf(&b, "class CombBadOver: CombBase {\n    override func noSuch(_ n: Int) -> Int { n }\n}\n%s -> Int {\n    return CombBadOver().work(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n}\n");
        break;
    case 82:
        buf_printf(&b, "class CombFinalBase { final func lock() -> Int { 1 } }\nclass CombFinalSub: CombFinalBase {\n    override func lock() -> Int { 2 }\n}\n%s -> Int {\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return CombFinalSub().lock()\n}\n");
        break;
    case 83:
        buf_printf(&b, "class CombBadConv {\n    var x: Int\n    init(x: Int) { self.x = x }\n    convenience init(bad: Int) { self.x = bad }\n}\n%s -> Int {\n    return CombBadConv(bad: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ").x\n}\n");
        break;
    case 84:
        buf_printf(&b, "struct CombRO { let v: Int }\n%s -> Int {\n    var r = CombRO(v: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    r[keyPath: \\CombRO.v] = 9\n    return r.v\n}\n");
        break;
    case 85:
        buf_printf(&b, "%s -> Int {\n    let d: [CombOnlyP: Int] = [:]\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return d.count\n}\n");
        break;
    case 86:
        buf_printf(&b, "struct CombComp { var v: Int { get { 1 } } }\n%s -> Int {\n    var c = CombComp()\n    combBump(&c.v, ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    return c.v\n}\n");
        break;
    case 87:
        buf_printf(&b, "%s -> String {\n    let x: Int = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return x as String\n}\n");
        break;
    case 88:
        buf_printf(&b, "func combRunSend(_ fn: @escaping @Sendable () -> Int) -> Int { fn() }\n%s -> Int {\n    var m = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return combRunSend { m &+= 1; return m }\n}\n");
        break;
    case 89:
        buf_printf(&b, "%s -> Int {\n    func store(_ fn: () -> Int) -> [() -> Int] { return [fn] }\n    let x = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return store { x }.count\n}\n");
        break;
    case 90:
        buf_printf(&b, "class CombBadLazy {\n    lazy let v: Int = 1\n}\n%s -> Int {\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return CombBadLazy().v\n}\n");
        break;
    case 91:
        buf_printf(&b, "struct CombBadObs {\n    var v: Int {\n        get { 1 }\n        willSet { _ = newValue }\n    }\n}\n%s -> Int {\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return CombBadObs().v\n}\n");
        break;
    case 92:
        buf_printf(&b, "%s -> Int {\n    return combUseSome(CombWrap(inner: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "))\n}\n");
        break;
    case 93:
        buf_printf(&b, "%s -> Int {\n    func bad<T: CombSelfP>(_ x: T) -> T { _ = x; return CombSelfVal(n: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ") }\n    return bad(CombSelfVal(n: pI)).n\n}\n");
        break;
    case 94:
        buf_printf(&b, "protocol CombReqInit { init(val: Int) }\nclass CombMissReq: CombReqInit {\n    var v: Int\n    init(val: Int) { self.v = val }\n}\n%s -> Int {\n    return CombMissReq(val: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ").v\n}\n");
        break;
    case 95:
        buf_printf(&b, "protocol CombMutP { mutating func bump() }\nstruct CombMutS: CombMutP { var x: Int; mutating func bump() { x &+= 1 } }\n%s -> Int {\n    let p: any CombMutP = CombMutS(x: ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    p.bump()\n    return 1\n}\n");
        break;
    case 96:
        buf_printf(&b, "enum CombNoInd { case leaf(Int); case pair(CombNoInd, CombNoInd) }\n%s -> Int {\n    _ = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, "\n    return 0\n}\n");
        break;
    case 97:
        buf_printf(&b, "%s -> Int {\n    let p = CombPayload.num(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")\n    switch p {\n    case .num(let a, let b): return a &+ b\n    case .str(let s): return s.count\n    }\n}\n");
        break;
    case 98:
        buf_printf(&b, "%s -> Int {\n    guard let y = ", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, " else { _ = ");
        emit_node(&b, ch[1], &tseq);
        buf_puts(&b, "; break }\n    return y\n}\n");
        break;
    case 99:
        buf_printf(&b, "%s -> Int {\n    let items: [CombPayload] = [.num(", sig);
        emit_node(&b, ch[0], &tseq);
        buf_puts(&b, ")]\n    for case let .num(s) in items { return s.count }\n    return 0\n}\n");
        break;
    default:
        die("unhandled neg rule %d", nr->id);
    }

    node_free(ch[0]);
    node_free(ch[1]);

    Program p = {
        .subj_idx = 1,
        .main_idx = -1,
        .expect_invalid = true,
        .family = nr->family,
        .rule_id = nr->id,
        .rule_name = nr->name,
        .default_tier = nr->default_tier,
        .tree_nodes = tree_nodes,
        .idx = idx,
        .seed = pseed,
        .nfiles = 2,
    };
    p.files[0].name = "CombSupport.swift";
    p.files[0].code = c_strdup(SUPPORT_SWIFT);
    p.files[0].len = strlen(SUPPORT_SWIFT);
    p.files[1].name = "Comb.swift";
    p.files[1].len = b.len;
    p.files[1].code = buf_take(&b);
    return p;
}

/* Emit a valid 20-30 node program with differential runtime driver */
static Program gen_pos_program(int idx, uint64_t pseed) {
    Rng r;
    rng_seed(&r, pseed, (uint64_t)(idx + 500001));

    int fam_bias = (g_opt.only_family >= 0 && g_opt.only_family < FAM_COUNT)
        ? g_opt.only_family : (idx % FAM_COUNT);
    int target_nodes = rng_range(&r, g_opt.pos_min, g_opt.pos_max);
    CtxState root_ctx = {.expected = TY_INT, .vctx = VC_RVALUE, .esc = EC_NON_ESC};
    Node *root = sample_valid_tree(&r, TY_INT, target_nodes, root_ctx, fam_bias);
    int tree_nodes = root->size;

    Buf b = {0};
    int tseq = 0;
    buf_puts(&b, "func combEval(_ pI: Int, _ pB: Bool, _ pS: String, _ pOI: Int?, _ pBox: CombBox, _ pTag: CombTag) -> Int {\n");
    buf_puts(&b, "    return ");
    emit_node(&b, root, &tseq);
    buf_puts(&b, "\n}\n");

    Buf m = {0};
    buf_puts(&m, "let boxA = CombBox(val: 7)\n");
    buf_puts(&m, "let boxB = CombBox(val: 11)\n");
    buf_puts(&m, "print(combEval(3, true, \"hi\", 5, boxA, .alpha))\n");
    buf_puts(&m, "print(combEval(6, false, \"comb\", nil, boxB, .beta))\n");
    buf_puts(&m, "print(combEval(9, true, \"\", 12, boxA, .gamma))\n");
    buf_puts(&m, "print(boxA.val, boxB.val)\n");

    node_free(root);

    Program p = {
        .subj_idx = 1,
        .main_idx = 2,
        .expect_invalid = false,
        .family = (FamilyId)fam_bias,
        .rule_id = -1,
        .rule_name = "valid_tree",
        .default_tier = 0,
        .tree_nodes = tree_nodes,
        .idx = idx,
        .seed = pseed,
        .nfiles = 3,
    };
    p.files[0].name = "CombSupport.swift";
    p.files[0].code = c_strdup(SUPPORT_SWIFT);
    p.files[0].len = strlen(SUPPORT_SWIFT);
    p.files[1].name = "Comb.swift";
    p.files[1].len = b.len;
    p.files[1].code = buf_take(&b);
    p.files[2].name = "main.swift";
    p.files[2].len = m.len;
    p.files[2].code = buf_take(&m);
    return p;
}

/* ------------------------------------------------------------------------- */
/* Differential oracle & Tier 1-4 classification                             */
/* ------------------------------------------------------------------------- */

typedef enum {
    VERDICT_VALID_PASS = 0,
    VERDICT_INVALID_REJECTED,
    VERDICT_HONEST_REFUSED,
    VERDICT_WRONG_CODE,       /* Tier 1 */
    VERDICT_CRASH,            /* Tier 2 */
    VERDICT_TIMEOUT,          /* Tier 2 */
    VERDICT_LINK_FAIL,        /* Tier 2 */
    VERDICT_FALSE_REJECT,     /* Tier 2 */
    VERDICT_FALSE_ACCEPT_T3,  /* Tier 3 */
    VERDICT_FALSE_ACCEPT_T4,  /* Tier 4 */
    VERDICT_GEN_SKIP,
    VERDICT_COUNT,
} Verdict;

static const char *const VERDICT_NAMES[VERDICT_COUNT] = {
    "valid_pass", "invalid_rejected", "honest_refused",
    "wrong_code", "crash", "timeout", "link_fail", "false_reject",
    "false_accept_t3", "false_accept_t4", "gen_skip"
};

static int verdict_tier(Verdict v) {
    switch (v) {
    case VERDICT_WRONG_CODE:      return 1;
    case VERDICT_CRASH:
    case VERDICT_TIMEOUT:
    case VERDICT_LINK_FAIL:
    case VERDICT_FALSE_REJECT:    return 2;
    case VERDICT_FALSE_ACCEPT_T3: return 3;
    case VERDICT_FALSE_ACCEPT_T4: return 4;
    default:                      return 0;
    }
}

static bool is_bug_verdict(Verdict v) {
    return verdict_tier(v) > 0;
}

typedef struct {
    Verdict verdict;
    int tier;
    int stock_status;
    int rapidc_status;
    int stock_run_exit;
    int our_run_exit;
    bool dylib_ok;
    char detail[512];
    char *stock_out;
    char *our_out;
    char *stock_err;
    char *rapidc_err;
} EvalRes;

static void eval_res_free(EvalRes *e) {
    c_free(e->stock_out);
    c_free(e->our_out);
    c_free(e->stock_err);
    c_free(e->rapidc_err);
    memset(e, 0, sizeof(*e));
}

static void clean_detail(char *dst, size_t cap, const char *src) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 1 < cap; i++) {
        char c = src[i];
        dst[j++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
    dst[j] = '\0';
}

static bool link_objects(const char *const *objs, int n_objs, const char *out_bin,
                         bool as_dylib, int timeout_sec, char *err_buf, size_t err_cap) {
    const char *argv[96];
    int argc = 0;
    if (!as_dylib && g_opt.use_direct_ld) {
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
        if (as_dylib) argv[argc++] = "-emit-library";
        for (int j = 0; j < n_objs && argc < 90; j++) argv[argc++] = objs[j];
        argv[argc++] = "-o";
        argv[argc++] = out_bin;
    }
    argv[argc] = nullptr;
    RunRes r = run_cmd(argv, nullptr, timeout_sec);
    bool ok = (r.status == 0 && file_exists_nonempty(out_bin));
    if (!ok && err_buf && err_cap) {
        snprintf(err_buf, err_cap, "link status %d: %.220s", r.status, r.err ? r.err : "");
    }
    run_res_free(&r);
    return ok;
}

static bool parse_one_report_has_source_error(const char *path, int target_file_idx) {
    char *txt = read_text_file(path, nullptr);
    if (!txt) return false;
    bool found = false;
    char *save = nullptr;
    for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
        /* Format: file_idx\tstage\tkind\tcap\tline\tcol\tplace\ttext */
        char *f0 = strchr(line, '\t');
        if (!f0) continue;
        *f0 = '\0';
        char *f1 = strchr(f0 + 1, '\t');
        if (!f1) continue;
        char *f2 = strchr(f1 + 1, '\t');
        if (!f2) continue;
        if (strcmp(line, "-") == 0) continue;
        int fidx = atoi(line);
        bool file_match = (target_file_idx < 0) || (fidx == target_file_idx);
        size_t s_len = (size_t)(f1 - (f0 + 1));
        size_t k_len = (size_t)(f2 - (f1 + 1));
        bool is_src = (k_len == 6 && !strncmp(f1 + 1, "source", 6)) ||
                      (s_len == 6 && !strncmp(f0 + 1, "source", 6));
        if (file_match && is_src) {
            found = true;
            break;
        }
    }
    c_free(txt);
    return found;
}

static EvalRes eval_program(const Program *p, const char *work_dir) {
    EvalRes er = {.verdict = VERDICT_GEN_SKIP, .stock_status = -1, .rapidc_status = -1};
    rm_rf(work_dir);
    mkdir_p(work_dir);

    char src_paths[3][1024], stock_objs[3][1024], our_objs[3][1024];
    for (int i = 0; i < p->nfiles; i++) {
        snprintf(src_paths[i], sizeof(src_paths[i]), "%s/%s", work_dir, p->files[i].name);
        snprintf(stock_objs[i], sizeof(stock_objs[i]), "%s/stock_%d.o", work_dir, i);
        snprintf(our_objs[i], sizeof(our_objs[i]), "%s/our_%d.o", work_dir, i);
        write_text_file(src_paths[i], p->files[i].code, p->files[i].len);
    }

    /* 1. Compile with stock swiftc */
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
    s_argv[s_argc++] = "CombMod";
    s_argv[s_argc++] = "-swift-version";
    s_argv[s_argc++] = g_opt.mode;
    s_argv[s_argc++] = g_opt.opt_mode ? "-O" : "-Onone";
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
    er.stock_err = c_strdup(sr.err ? sr.err : "");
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
        snprintf(er.detail, sizeof(er.detail), "neg rule unexpectedly accepted by swiftc");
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

    /* 2. For valid programs: run stock reference (with ASan+UBSan when enabled) */
    if (stock_ok && p->main_idx >= 0) {
        char stock_bin[1024];
        snprintf(stock_bin, sizeof(stock_bin), "%s/stock_bin", work_dir);
        if (g_opt.use_san) {
            const char *san_argv[32];
            int sa = 0;
            san_argv[sa++] = g_opt.swiftc;
            san_argv[sa++] = "-module-name";
            san_argv[sa++] = "CombMod";
            san_argv[sa++] = "-swift-version";
            san_argv[sa++] = g_opt.mode;
            san_argv[sa++] = g_opt.opt_mode ? "-O" : "-Onone";
            san_argv[sa++] = "-sanitize=address";
            san_argv[sa++] = "-sanitize=undefined";
            san_argv[sa++] = "-target";
            san_argv[sa++] = "arm64-apple-macosx15.0";
            san_argv[sa++] = "-sdk";
            san_argv[sa++] = g_opt.sdk_path;
            for (int i = 0; i < p->nfiles; i++) san_argv[sa++] = src_paths[i];
            san_argv[sa++] = "-o";
            san_argv[sa++] = stock_bin;
            san_argv[sa] = nullptr;
            RunRes sb = run_cmd(san_argv, work_dir, g_opt.timeout_sec);
            if (sb.status != 0 || !file_exists_nonempty(stock_bin)) {
                clean_detail(er.detail, sizeof(er.detail), sb.err);
                run_res_free(&sb);
                er.verdict = VERDICT_GEN_SKIP;
                return er;
            }
            run_res_free(&sb);
        } else {
            const char *objs[3];
            for (int i = 0; i < p->nfiles; i++) objs[i] = stock_objs[i];
            char lerr[300] = {0};
            if (!link_objects(objs, p->nfiles, stock_bin, false, g_opt.timeout_sec, lerr, sizeof(lerr))) {
                clean_detail(er.detail, sizeof(er.detail), lerr);
                er.verdict = VERDICT_GEN_SKIP;
                return er;
            }
        }
        RunRes srun = run_cmd_env((const char *[]){stock_bin, nullptr}, work_dir, g_opt.run_timeout_sec, g_opt.use_san);
        if (srun.status != 0) {
            snprintf(er.detail, sizeof(er.detail), "stock ref failed/sanitized (%d): %.160s",
                     srun.status, srun.err ? srun.err : "");
            run_res_free(&srun);
            er.verdict = VERDICT_GEN_SKIP;
            return er;
        }
        er.stock_run_exit = srun.status;
        er.stock_out = c_strdup(srun.out ? srun.out : "");
        run_res_free(&srun);
    }

    /* 3. Compile non-main files with rapidc_v6 --one=only --one-open=all */
    char batch_path[1024], report_path[1024];
    snprintf(batch_path, sizeof(batch_path), "%s/batch.tsv", work_dir);
    snprintf(report_path, sizeof(report_path), "%s/one.tsv", work_dir);
    Buf batch = {0};
    int subj_map[3], n_subj = 0, comb_pos = -1;
    for (int i = 0; i < p->nfiles; i++) {
        if (i == p->main_idx) continue;
        if (i == p->subj_idx) comb_pos = n_subj;
        subj_map[n_subj++] = i;
        buf_printf(&batch, "%s\t%s\n", src_paths[i], our_objs[i]);
    }
    write_text_file(batch_path, batch.data, batch.len);
    buf_free(&batch);

    const char *r_argv[32];
    int ra = 0;
    r_argv[ra++] = g_opt.rapidc;
    r_argv[ra++] = "--batch";
    r_argv[ra++] = batch_path;
    r_argv[ra++] = "--target";
    r_argv[ra++] = "macos";
    r_argv[ra++] = "--minos";
    r_argv[ra++] = "15.0";
    r_argv[ra++] = "--sdk";
    r_argv[ra++] = "27.0";
    r_argv[ra++] = "--module-name";
    r_argv[ra++] = "CombMod";
    r_argv[ra++] = "-swift-version";
    r_argv[ra++] = g_opt.mode;
    if (g_opt.opt_mode) r_argv[ra++] = "-O";
    r_argv[ra++] = "--sdk-image";
    r_argv[ra++] = g_opt.sdk_image;
    r_argv[ra++] = "-sdk";
    r_argv[ra++] = g_opt.sdk_path;
    r_argv[ra++] = "-parse-as-library";
    r_argv[ra++] = "--one=only";
    r_argv[ra++] = "--one-open=all";
    char rep_opt[1100];
    snprintf(rep_opt, sizeof(rep_opt), "--one-report=%s", report_path);
    r_argv[ra++] = rep_opt;
    r_argv[ra] = nullptr;

    RunRes rr = run_cmd(r_argv, work_dir, g_opt.timeout_sec);
    er.rapidc_status = rr.status;
    er.rapidc_err = c_strdup(rr.err ? rr.err : "");

    if (rr.status == RUN_TIMEOUT || rr.status == RUN_MEM_LIMIT) {
        snprintf(er.detail, sizeof(er.detail), "rapidc %s", rr.status == RUN_TIMEOUT ? "timeout" : "mem_limit");
        run_res_free(&rr);
        er.verdict = VERDICT_TIMEOUT;
        er.tier = verdict_tier(er.verdict);
        return er;
    }
    if (rr.status == RUN_STOPPED) {
        run_res_free(&rr);
        er.verdict = VERDICT_GEN_SKIP;
        return er;
    }
    if (rr.status < 0) {
        snprintf(er.detail, sizeof(er.detail), "rapidc signal %d: %.180s", -rr.status, rr.err ? rr.err : "");
        run_res_free(&rr);
        er.verdict = VERDICT_CRASH;
        er.tier = verdict_tier(er.verdict);
        return er;
    }
    if (rr.status != 0) {
        snprintf(er.detail, sizeof(er.detail), "rapidc exit %d: %.180s", rr.status, rr.err ? rr.err : "");
        run_res_free(&rr);
        er.verdict = VERDICT_CRASH;
        er.tier = verdict_tier(er.verdict);
        return er;
    }

    /* Parse batch protocol lines */
    bool file_ok[3] = {false}, file_fb[3] = {false};
    char fb_why[3][256] = {{0}};
    int seen = 0;
    bool proto_err = false;
    char *copy = c_strdup(rr.out ? rr.out : "");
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
        if (seen >= n_subj || strcmp(tab1, src_paths[subj_map[seen]]) != 0) {
            proto_err = true;
            break;
        }
        if (is_fb) {
            file_fb[seen] = true;
            if (tab2) clean_detail(fb_why[seen], sizeof(fb_why[seen]), tab2);
        } else {
            file_ok[seen] = true;
        }
        seen++;
    }
    c_free(copy);
    run_res_free(&rr);

    if (proto_err || seen != n_subj || comb_pos < 0) {
        snprintf(er.detail, sizeof(er.detail), "rapidc bad batch protocol (%d/%d)", seen, n_subj);
        er.verdict = VERDICT_CRASH;
        er.tier = verdict_tier(er.verdict);
        return er;
    }
    for (int k = 0; k < n_subj; k++) {
        if (file_ok[k] && !file_exists_nonempty(our_objs[subj_map[k]])) {
            snprintf(er.detail, sizeof(er.detail), "rapidc emitted OK with empty object");
            er.verdict = VERDICT_CRASH;
            er.tier = verdict_tier(er.verdict);
            return er;
        }
    }

    bool comb_fb = file_fb[comb_pos];
    bool any_fb = false;
    int first_fb = comb_fb ? comb_pos : -1;
    for (int k = 0; k < n_subj; k++) {
        if (file_fb[k]) {
            any_fb = true;
            if (first_fb < 0) first_fb = k;
        }
    }

    /* Case A: Negative program (swiftc rejected it) */
    if (!stock_ok) {
        bool comb_src_err = parse_one_report_has_source_error(report_path, comb_pos);
        if (!comb_fb && file_ok[comb_pos]) {
            /* Empirical check: does rapidc's accepted invalid object even link? */
            char dylib_path[1024], lerr[256] = {0};
            snprintf(dylib_path, sizeof(dylib_path), "%s/libneg.dylib", work_dir);
            const char *objs[2] = {stock_objs[0], our_objs[p->subj_idx]};
            er.dylib_ok = link_objects(objs, 2, dylib_path, true, g_opt.timeout_sec, lerr, sizeof(lerr));
            int tier = p->default_tier;
            if (!er.dylib_ok) tier = 3; /* broken object emitted! */
            er.verdict = (tier == 3) ? VERDICT_FALSE_ACCEPT_T3 : VERDICT_FALSE_ACCEPT_T4;
            er.tier = tier;
            snprintf(er.detail, sizeof(er.detail), "false_accept T%d (%s, dylib=%s)",
                     tier, p->rule_name, er.dylib_ok ? "ok" : "fail");
        } else if (comb_src_err) {
            er.verdict = VERDICT_INVALID_REJECTED;
            snprintf(er.detail, sizeof(er.detail), "rejected: %s", fb_why[comb_pos]);
        } else {
            er.verdict = VERDICT_HONEST_REFUSED;
            snprintf(er.detail, sizeof(er.detail), "refused: %s",
                     first_fb >= 0 ? fb_why[first_fb] : "unknown");
        }
        return er;
    }

    /* Case B: Valid program (swiftc compiled & ran clean under ASan+UBSan) */
    bool any_src_err = parse_one_report_has_source_error(report_path, -1);
    if (any_fb) {
        if (any_src_err) {
            er.verdict = VERDICT_FALSE_REJECT;
            er.tier = 2;
            snprintf(er.detail, sizeof(er.detail), "false_reject: %s",
                     first_fb >= 0 ? fb_why[first_fb] : "");
        } else {
            er.verdict = VERDICT_HONEST_REFUSED;
            snprintf(er.detail, sizeof(er.detail), "refused: %s",
                     first_fb >= 0 ? fb_why[first_fb] : "");
        }
        return er;
    }

    /* Isolate Comb.swift: link stock CombSupport.o + our Comb.o + stock main.o */
    char our_bin[1024], lerr[300] = {0};
    snprintf(our_bin, sizeof(our_bin), "%s/our_bin", work_dir);
    const char *objs[3] = {stock_objs[0], our_objs[p->subj_idx], stock_objs[p->main_idx]};
    if (!link_objects(objs, 3, our_bin, false, g_opt.timeout_sec, lerr, sizeof(lerr))) {
        clean_detail(er.detail, sizeof(er.detail), lerr);
        er.verdict = VERDICT_LINK_FAIL;
        er.tier = 2;
        return er;
    }

    RunRes orun = run_cmd((const char *[]){our_bin, nullptr}, work_dir, g_opt.run_timeout_sec);
    if (orun.status == RUN_TIMEOUT || orun.status == RUN_MEM_LIMIT) {
        snprintf(er.detail, sizeof(er.detail), "our binary %s", orun.status == RUN_TIMEOUT ? "timeout" : "mem_limit");
        run_res_free(&orun);
        er.verdict = VERDICT_TIMEOUT;
        er.tier = 2;
        return er;
    }
    er.our_run_exit = orun.status;
    er.our_out = c_strdup(orun.out ? orun.out : "");
    run_res_free(&orun);

    if (er.our_run_exit < 0) {
        snprintf(er.detail, sizeof(er.detail), "our binary crashed sig=%d", -er.our_run_exit);
        er.verdict = VERDICT_WRONG_CODE;
        er.tier = 1;
        return er;
    }
    if (er.our_run_exit != er.stock_run_exit) {
        snprintf(er.detail, sizeof(er.detail), "exit mismatch stock=%d ours=%d", er.stock_run_exit, er.our_run_exit);
        er.verdict = VERDICT_WRONG_CODE;
        er.tier = 1;
        return er;
    }
    if (strcmp(er.stock_out ? er.stock_out : "", er.our_out ? er.our_out : "") != 0) {
        snprintf(er.detail, sizeof(er.detail), "stdout mismatch");
        er.verdict = VERDICT_WRONG_CODE;
        er.tier = 1;
        return er;
    }
    er.verdict = VERDICT_VALID_PASS;
    return er;
}

/* ------------------------------------------------------------------------- */
/* Mechanical line + balanced-bracket + token minimizer                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    size_t start;
    size_t end;
} Span;

static char *remove_span(const char *s, size_t len, size_t a, size_t b, const char *repl) {
    Buf out = {0};
    buf_putn(&out, s, a);
    if (repl && *repl) buf_puts(&out, repl);
    buf_putn(&out, s + b, len - b);
    return buf_take(&out);
}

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

static int tokenize_swift(const char *s, size_t len, Span *toks, int max_toks) {
    int nt = 0;
    size_t i = 0;
    while (i < len && nt < max_toks) {
        while (i < len && isspace((unsigned char)s[i])) i++;
        if (i >= len) break;
        size_t st = i;
        char c = s[i];
        if (c == '"') {
            i++;
            while (i < len && s[i] != '"') {
                if (s[i] == '\\' && i + 1 < len) i++;
                i++;
            }
            if (i < len) i++;
        } else if (isalpha((unsigned char)c) || c == '_' || c == '@') {
            i++;
            while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
        } else if (isdigit((unsigned char)c)) {
            i++;
            while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '.')) i++;
        } else {
            /* keep 2-char operators together */
            i++;
            if (i < len) {
                char d = s[i];
                if ((c == '-' && d == '>') || (c == '?' && d == '?') ||
                    (c == '&' && (d == '+' || d == '-' || d == '*')) ||
                    (c == '=' && d == '=') || (c == '!' && d == '=') ||
                    (c == '<' && d == '=') || (c == '>' && d == '=') ||
                    (c == '.' && d == '.')) {
                    i++;
                }
            }
        }
        toks[nt++] = (Span){st, i};
    }
    return nt;
}

static int find_matching_bracket(const char *s, size_t len, size_t open_pos) {
    char op = s[open_pos];
    char cl = (op == '(') ? ')' : (op == '{') ? '}' : (op == '[') ? ']' : '>';
    int depth = 0;
    bool in_str = false;
    for (size_t i = open_pos; i < len; i++) {
        char c = s[i];
        if (in_str) {
            if (c == '\\' && i + 1 < len) i++;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') { in_str = true; continue; }
        if (c == op) depth++;
        else if (c == cl) {
            depth--;
            if (depth == 0) return (int)i;
        }
    }
    return -1;
}

static Program shrink_program(const Program *orig, Verdict target, const char *work_dir,
                              int *out_probes, int *out_orig_toks, int *out_min_toks) {
    Program cur = prog_clone(orig);
    int fi = cur.subj_idx;
    int probes = 0;
    int budget = g_opt.max_shrink;

    Span toks_buf[2048];
    if (out_orig_toks) {
        *out_orig_toks = tokenize_swift(cur.files[fi].code, cur.files[fi].len, toks_buf, 2048);
    }

    /* Stage 1: Line ddmin */
    int nlines = count_lines(cur.files[fi].code, cur.files[fi].len);
    for (int gran = nlines / 2; gran >= 1 && probes < budget && !g_stopping; ) {
        bool progress = false;
        int idx = 0;
        while (idx < nlines && probes < budget && !g_stopping) {
            int end = idx + gran;
            if (end > nlines) end = nlines;
            if (end - idx == nlines) { idx = end; continue; }
            char *old_code = cur.files[fi].code;
            size_t old_len = cur.files[fi].len;
            char *cand = remove_line_range(old_code, old_len, idx, end);
            cur.files[fi].code = cand;
            cur.files[fi].len = strlen(cand);
            EvalRes ev = eval_program(&cur, work_dir);
            probes++;
            bool keep = (ev.verdict == target);
            eval_res_free(&ev);
            if (keep) {
                c_free(old_code);
                nlines = count_lines(cur.files[fi].code, cur.files[fi].len);
                progress = true;
            } else {
                c_free(cand);
                cur.files[fi].code = old_code;
                cur.files[fi].len = old_len;
                idx = end;
            }
        }
        if (gran == 1 && !progress) break;
        if (!progress) gran /= 2;
    }

    /* Stage 2: Balanced bracket expression replacement (largest inner subexpr -> minimal atom) */
    static const char *const ATOMS[] = {"0", "1", "true", "\"\"", "nil", ""};
    bool bracket_prog = true;
    int bracket_round = 0;
    while (bracket_prog && bracket_round < 2 && probes < budget && !g_stopping) {
        bracket_prog = false;
        bracket_round++;
        for (size_t pos = 0; pos < cur.files[fi].len && probes < budget && !g_stopping; pos++) {
            char c = cur.files[fi].code[pos];
            if (c != '(' && c != '{' && c != '[') continue;
            int close = find_matching_bracket(cur.files[fi].code, cur.files[fi].len, pos);
            if (close <= (int)pos + 2) continue;
            size_t span_len = (size_t)(close + 1) - pos;
            if (span_len < 6) continue;
            /* Don't wipe out the top-level function body braces blindly first */
            if (c == '{' && span_len + 4 >= cur.files[fi].len) continue;
            const char *try_repl = (c == '(') ? "0" : (c == '[') ? "" : "";
            for (int ai = 0; ai < (c == '(' ? 5 : 1) && probes < budget; ai++) {
                const char *repl = (c == '(') ? ATOMS[ai] : try_repl;
                if (strlen(repl) >= span_len) continue;
                char *old_code = cur.files[fi].code;
                size_t old_len = cur.files[fi].len;
                char *cand = remove_span(old_code, old_len, pos, (size_t)(close + 1), repl);
                cur.files[fi].code = cand;
                cur.files[fi].len = strlen(cand);
                EvalRes ev = eval_program(&cur, work_dir);
                probes++;
                bool keep = (ev.verdict == target);
                eval_res_free(&ev);
                if (keep) {
                    c_free(old_code);
                    bracket_prog = true;
                    break;
                } else {
                    c_free(cand);
                    cur.files[fi].code = old_code;
                    cur.files[fi].len = old_len;
                }
            }
        }
    }

    /* Stage 3: Small-granularity mechanical token slice deletion */
    for (int gran = 4; gran >= 1 && probes < budget && !g_stopping; gran /= 2) {
        int nt = tokenize_swift(cur.files[fi].code, cur.files[fi].len, toks_buf, 2048);
        int ti = 0;
        while (ti + gran <= nt && probes < budget && !g_stopping) {
            size_t a = toks_buf[ti].start;
            size_t b = toks_buf[ti + gran - 1].end;
            char *old_code = cur.files[fi].code;
            size_t old_len = cur.files[fi].len;
            char *cand = remove_span(old_code, old_len, a, b, " ");
            cur.files[fi].code = cand;
            cur.files[fi].len = strlen(cand);
            EvalRes ev = eval_program(&cur, work_dir);
            probes++;
            bool keep = (ev.verdict == target);
            eval_res_free(&ev);
            if (keep) {
                c_free(old_code);
                nt = tokenize_swift(cur.files[fi].code, cur.files[fi].len, toks_buf, 2048);
            } else {
                c_free(cand);
                cur.files[fi].code = old_code;
                cur.files[fi].len = old_len;
                ti += gran;
            }
        }
    }

    if (out_min_toks) {
        *out_min_toks = tokenize_swift(cur.files[fi].code, cur.files[fi].len, toks_buf, 2048);
    }
    if (out_probes) *out_probes = probes;
    return cur;
}

/* ------------------------------------------------------------------------- */
/* Artifact saving                                                           */
/* ------------------------------------------------------------------------- */

static void save_repro(const Program *orig, const Program *minp, const EvalRes *ev,
                       int shrink_probes, int orig_toks, int min_toks, int repro_id) {
    char dir[1024], odir[1024], mdir[1024], meta[1024];
    snprintf(dir, sizeof(dir), "%s/T%d_repro_%04d_%s_%s",
             g_opt.out_dir, ev->tier, repro_id, FAM_NAMES[orig->family], orig->rule_name);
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
    buf_printf(&b, "idx=%d\nseed=%llu\nphase=%s\nfamily=%s\nrule=%s\ntree_nodes=%d\n",
               orig->idx, (unsigned long long)orig->seed,
               orig->expect_invalid ? "neg" : "pos",
               FAM_NAMES[orig->family], orig->rule_name, orig->tree_nodes);
    buf_printf(&b, "tier=%d\nverdict=%s\ndetail=%s\n", ev->tier, VERDICT_NAMES[ev->verdict], ev->detail);
    buf_printf(&b, "mode=%s\nopt=%d\nsan=%d\ndylib_ok=%d\n",
               g_opt.mode, g_opt.opt_mode ? 1 : 0, g_opt.use_san ? 1 : 0, ev->dylib_ok ? 1 : 0);
    buf_printf(&b, "orig_tokens=%d\nmin_tokens=%d\nshrink_probes=%d\n",
               orig_toks, min_toks, shrink_probes);
    if (ev->stock_out && ev->stock_out[0]) buf_printf(&b, "\n--- stock stdout ---\n%s\n", ev->stock_out);
    if (ev->our_out && ev->our_out[0]) buf_printf(&b, "\n--- our stdout ---\n%s\n", ev->our_out);
    if (ev->stock_err && ev->stock_err[0]) buf_printf(&b, "\n--- stock stderr ---\n%s\n", ev->stock_err);
    if (ev->rapidc_err && ev->rapidc_err[0]) buf_printf(&b, "\n--- rapidc stderr ---\n%s\n", ev->rapidc_err);
    write_text_file(meta, b.data, b.len);
    buf_free(&b);
}

/* ------------------------------------------------------------------------- */
/* Parallel worker pool & statistics                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool is_neg;
    int idx;
} Job;

static Job *g_jobs = nullptr;
static int g_total_jobs = 0;
static atomic_int g_next_job = 0;

static pthread_mutex_t g_stats_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_completed = 0;
static int g_saved_repros = 0;
static int g_verdict_counts[VERDICT_COUNT];
static int g_tier_counts[5];
static int g_fam_neg[FAM_COUNT][VERDICT_COUNT];
static int g_fam_pos[FAM_COUNT][VERDICT_COUNT];
static int g_rule_seen[NEG_RULE_COUNT];
static int g_rule_rej[NEG_RULE_COUNT];
static int g_rule_ref[NEG_RULE_COUNT];
static int g_rule_fa[NEG_RULE_COUNT];
/* Size buckets for size-independence check: [0]=15..18, [1]=19..21, [2]=22..25, [3]=other */
static int g_size_tot[4], g_size_rej[4], g_size_ref[4], g_size_fa[4], g_size_skip[4];
static FILE *g_tsv = nullptr;

static int size_bucket(int nodes) {
    if (nodes >= 15 && nodes <= 18) return 0;
    if (nodes >= 19 && nodes <= 21) return 1;
    if (nodes >= 22 && nodes <= 25) return 2;
    return 3;
}

typedef struct {
    int tid;
} WorkerArg;

static void *worker_main(void *arg) {
    int tid = ((WorkerArg *)arg)->tid;
    char wdir[1024];
    snprintf(wdir, sizeof(wdir), "%s/w%d", g_opt.work_root, tid);

    for (;;) {
        if (g_stopping) break;
        int ji = atomic_fetch_add(&g_next_job, 1);
        if (ji >= g_total_jobs) break;
        Job job = g_jobs[ji];

        uint64_t pseed = g_opt.seed ^ ((uint64_t)(ji + 1) * 0x9e3779b97f4a7c15ull);
        Program prog = job.is_neg ? gen_neg_program(job.idx, pseed) : gen_pos_program(job.idx, pseed);
        EvalRes ev = eval_program(&prog, wdir);

        int orig_toks = 0, min_toks = 0, probes = 0, repro_id = -1;
        if (is_bug_verdict(ev.verdict)) {
            bool do_save = false;
            pthread_mutex_lock(&g_stats_lock);
            /* Always save Tier 1/2 bugs even if Tier 3/4 repros filled up part of cap */
            if (g_saved_repros < g_opt.max_repros) {
                repro_id = ++g_saved_repros;
                do_save = true;
            }
            pthread_mutex_unlock(&g_stats_lock);

            if (do_save) {
                Program minp = shrink_program(&prog, ev.verdict, wdir, &probes, &orig_toks, &min_toks);
                save_repro(&prog, &minp, &ev, probes, orig_toks, min_toks, repro_id);
                prog_free(&minp);
            }
        }

        pthread_mutex_lock(&g_stats_lock);
        g_completed++;
        g_verdict_counts[ev.verdict]++;
        if (ev.tier >= 1 && ev.tier <= 4) g_tier_counts[ev.tier]++;
        if (job.is_neg) {
            g_fam_neg[prog.family][ev.verdict]++;
            int sb = size_bucket(prog.tree_nodes);
            if (ev.verdict == VERDICT_GEN_SKIP) {
                g_size_skip[sb]++;
            } else {
                g_size_tot[sb]++;
                g_rule_seen[prog.rule_id]++;
                if (ev.verdict == VERDICT_INVALID_REJECTED) { g_size_rej[sb]++; g_rule_rej[prog.rule_id]++; }
                else if (ev.verdict == VERDICT_HONEST_REFUSED) { g_size_ref[sb]++; g_rule_ref[prog.rule_id]++; }
                else if (ev.verdict == VERDICT_FALSE_ACCEPT_T3 || ev.verdict == VERDICT_FALSE_ACCEPT_T4) {
                    g_size_fa[sb]++;
                    g_rule_fa[prog.rule_id]++;
                }
            }
        } else {
            g_fam_pos[prog.family][ev.verdict]++;
        }

        if (g_tsv) {
            fprintf(g_tsv, "%d\t%s\t%s\t%s\t%d\t%d\t%s\t%d\t%d\t%s\n",
                    ji, job.is_neg ? "neg" : "pos", FAM_NAMES[prog.family], prog.rule_name,
                    prog.tree_nodes, ev.tier, VERDICT_NAMES[ev.verdict],
                    orig_toks, min_toks, ev.detail);
            fflush(g_tsv);
        }

        if (is_bug_verdict(ev.verdict) && !g_opt.quiet) {
            printf("[T%d] #%d %s/%s/%s nodes=%d -> %s (%d->%dtok, p=%d) %s\n",
                   ev.tier, ji, job.is_neg ? "neg" : "pos",
                   FAM_NAMES[prog.family], prog.rule_name, prog.tree_nodes,
                   VERDICT_NAMES[ev.verdict], orig_toks, min_toks, probes, ev.detail);
            fflush(stdout);
        } else if (!g_opt.quiet && (g_completed % 50 == 0 || g_completed == g_total_jobs)) {
            printf("[%d/%d] pass=%d rej=%d ref=%d T1=%d T2=%d T3=%d T4=%d skip=%d\n",
                   g_completed, g_total_jobs,
                   g_verdict_counts[VERDICT_VALID_PASS],
                   g_verdict_counts[VERDICT_INVALID_REJECTED],
                   g_verdict_counts[VERDICT_HONEST_REFUSED],
                   g_tier_counts[1], g_tier_counts[2], g_tier_counts[3], g_tier_counts[4],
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
        "Usage: swift_comb_test --rapidc PATH --sdk-image PATH --out DIR [options]\n"
        "  --seed N          PRNG seed (default 20261230)\n"
        "  --neg N           Negative one-mistake trees (default 750)\n"
        "  --pos N           Valid trees (default 350)\n"
        "  --neg-min N       Min nodes for negative trees (default 15)\n"
        "  --neg-max N       Max nodes for negative trees (default 25)\n"
        "  --pos-min N       Min nodes for valid trees (default 20)\n"
        "  --pos-max N       Max nodes for valid trees (default 30)\n"
        "  --only-phase P    pos | neg | both (default both)\n"
        "  --only-family F   0..4 (types/expr/closure/generic/stmt)\n"
        "  --only-rule R     0..%d (single negative rule)\n"
        "  --mode 5|6        Swift language mode (default 6)\n"
        "  --opt             Compile with -O\n"
        "  --no-san          Disable ASan/UBSan on stock swiftc reference\n"
        "  --jobs N          Worker threads (default 8)\n"
        "  --timeout SEC     Compile timeout (default 20)\n"
        "  --run-timeout SEC Run timeout (default 5)\n"
        "  --max-shrink N    Max shrink probes per repro (default 80)\n"
        "  --max-repros N    Max saved repro dirs (default 60)\n"
        "  --mem-mb MB       Tool heap cap in MB (default 512)\n"
        "  --child-mem-mb MB Child footprint cap in MB (default 2048)\n"
        "  --keep-tmp        Keep scratch dir\n"
        "  --quiet           Suppress progress lines\n",
        NEG_RULE_COUNT - 1);
    exit(2);
}

static void parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--opt")) g_opt.opt_mode = true;
        else if (!strcmp(a, "--no-san")) g_opt.use_san = false;
        else if (!strcmp(a, "--keep-tmp")) g_opt.keep_tmp = true;
        else if (!strcmp(a, "--quiet")) g_opt.quiet = true;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) usage();
        else if (i + 1 >= argc) die("missing value for %s", a);
        else if (!strcmp(a, "--seed")) g_opt.seed = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(a, "--neg")) g_opt.neg_count = atoi(argv[++i]);
        else if (!strcmp(a, "--pos")) g_opt.pos_count = atoi(argv[++i]);
        else if (!strcmp(a, "--neg-min")) g_opt.neg_min = atoi(argv[++i]);
        else if (!strcmp(a, "--neg-max")) g_opt.neg_max = atoi(argv[++i]);
        else if (!strcmp(a, "--pos-min")) g_opt.pos_min = atoi(argv[++i]);
        else if (!strcmp(a, "--pos-max")) g_opt.pos_max = atoi(argv[++i]);
        else if (!strcmp(a, "--only-family")) g_opt.only_family = atoi(argv[++i]);
        else if (!strcmp(a, "--only-rule")) g_opt.only_rule = atoi(argv[++i]);
        else if (!strcmp(a, "--only-phase")) {
            const char *p = argv[++i];
            if (!strcmp(p, "pos")) g_opt.phase = PHASE_POS;
            else if (!strcmp(p, "neg")) g_opt.phase = PHASE_NEG;
            else if (!strcmp(p, "both")) g_opt.phase = PHASE_BOTH;
            else die("bad --only-phase: %s", p);
        }
        else if (!strcmp(a, "--out")) g_opt.out_dir = argv[++i];
        else if (!strcmp(a, "--rapidc")) g_opt.rapidc = argv[++i];
        else if (!strcmp(a, "--sdk-image")) g_opt.sdk_image = argv[++i];
        else if (!strcmp(a, "--mode")) g_opt.mode = argv[++i];
        else if (!strcmp(a, "--jobs")) g_opt.jobs = atoi(argv[++i]);
        else if (!strcmp(a, "--timeout")) g_opt.timeout_sec = atoi(argv[++i]);
        else if (!strcmp(a, "--run-timeout")) g_opt.run_timeout_sec = atoi(argv[++i]);
        else if (!strcmp(a, "--max-shrink")) g_opt.max_shrink = atoi(argv[++i]);
        else if (!strcmp(a, "--max-repros")) g_opt.max_repros = atoi(argv[++i]);
        else if (!strcmp(a, "--mem-mb")) g_mem_cap = (size_t)strtoull(argv[++i], nullptr, 10) << 20;
        else if (!strcmp(a, "--child-mem-mb")) g_opt.child_mem_mb = (size_t)strtoull(argv[++i], nullptr, 10);
        else die("unknown argument: %s", a);
    }
    if (!g_opt.rapidc || !g_opt.sdk_image || !g_opt.out_dir) usage();
    char rp[PATH_MAX];
    if (realpath(g_opt.rapidc, rp)) g_opt.rapidc = c_strdup(rp);
    if (realpath(g_opt.sdk_image, rp)) g_opt.sdk_image = c_strdup(rp);
    if (realpath(g_opt.out_dir, rp)) g_opt.out_dir = c_strdup(rp);
    if (strcmp(g_opt.mode, "5") != 0 && strcmp(g_opt.mode, "6") != 0) die("--mode must be 5 or 6");
    if (g_opt.jobs < 1) g_opt.jobs = 1;
    if (g_opt.jobs > 16) g_opt.jobs = 16;
    if (g_opt.neg_min < 4) g_opt.neg_min = 4;
    if (g_opt.neg_max > MAX_BUDGET) g_opt.neg_max = MAX_BUDGET;
    if (g_opt.pos_min < 4) g_opt.pos_min = 4;
    if (g_opt.pos_max > MAX_BUDGET) g_opt.pos_max = MAX_BUDGET;
}

int main(int argc, char **argv) {
    parse_args(argc, argv);
    init_dp_tables();

    struct sigaction sa = {0};
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    mkdir_p(g_opt.out_dir);
    char tmpl[] = "/tmp/swift_comb_work.XXXXXX";
    if (!mkdtemp(tmpl)) die("mkdtemp: %s", strerror(errno));
    g_opt.work_root = c_strdup(tmpl);

    init_toolchain();

    int n_neg = (g_opt.phase == PHASE_POS) ? 0 : g_opt.neg_count;
    int n_pos = (g_opt.phase == PHASE_NEG) ? 0 : g_opt.pos_count;
    g_total_jobs = n_neg + n_pos;
    if (g_total_jobs <= 0) die("no jobs scheduled");
    g_jobs = c_malloc((size_t)g_total_jobs * sizeof(Job));
    int ji = 0;
    /* Run valid jobs first so Tier 1/2 bugs get priority in repro saving */
    for (int i = 0; i < n_pos; i++) g_jobs[ji++] = (Job){.is_neg = false, .idx = i};
    for (int i = 0; i < n_neg; i++) g_jobs[ji++] = (Job){.is_neg = true,  .idx = i};

    char tsv_path[1024];
    snprintf(tsv_path, sizeof(tsv_path), "%s/results.tsv", g_opt.out_dir);
    g_tsv = fopen(tsv_path, "w");
    if (!g_tsv) die("fopen %s: %s", tsv_path, strerror(errno));
    fprintf(g_tsv, "idx\tphase\tfamily\trule\ttree_nodes\ttier\tverdict\torig_tokens\tmin_tokens\tdetail\n");

    double t0 = now_sec();
    if (!g_opt.quiet) {
        printf("swift_comb_test: seed=%llu pos=%d(%d..%d) neg=%d(%d..%d) mode=%s opt=%d san=%d jobs=%d\n",
               (unsigned long long)g_opt.seed, n_pos, g_opt.pos_min, g_opt.pos_max,
               n_neg, g_opt.neg_min, g_opt.neg_max, g_opt.mode,
               g_opt.opt_mode ? 1 : 0, g_opt.use_san ? 1 : 0, g_opt.jobs);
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
    buf_printf(&sum, "SWIFT_COMB_TEST seed=%llu pos=%d neg=%d completed=%d mode=%s opt=%d san=%d elapsed=%.1fs\n",
               (unsigned long long)g_opt.seed, n_pos, n_neg, g_completed,
               g_opt.mode, g_opt.opt_mode ? 1 : 0, g_opt.use_san ? 1 : 0, elapsed);
    buf_printf(&sum, "COUNTS valid_pass=%d invalid_rejected=%d honest_refused=%d wrong_code=%d crash=%d timeout=%d link_fail=%d false_reject=%d false_accept_t3=%d false_accept_t4=%d gen_skip=%d repros_saved=%d\n",
               g_verdict_counts[VERDICT_VALID_PASS],
               g_verdict_counts[VERDICT_INVALID_REJECTED],
               g_verdict_counts[VERDICT_HONEST_REFUSED],
               g_verdict_counts[VERDICT_WRONG_CODE],
               g_verdict_counts[VERDICT_CRASH],
               g_verdict_counts[VERDICT_TIMEOUT],
               g_verdict_counts[VERDICT_LINK_FAIL],
               g_verdict_counts[VERDICT_FALSE_REJECT],
               g_verdict_counts[VERDICT_FALSE_ACCEPT_T3],
               g_verdict_counts[VERDICT_FALSE_ACCEPT_T4],
               g_verdict_counts[VERDICT_GEN_SKIP],
               g_saved_repros);
    buf_printf(&sum, "TIERS T1_wrong=%d T2_refuse_or_crash=%d T3_soundness_fa=%d T4_harmless_fa=%d\n",
               g_tier_counts[1], g_tier_counts[2], g_tier_counts[3], g_tier_counts[4]);

    if (n_neg > 0) {
        buf_puts(&sum, "NEG_SIZE_INDEPENDENCE:\n");
        static const char *const BNAMES[4] = {"15..18", "19..21", "22..25", "other "};
        for (int b = 0; b < 4; b++) {
            if (!g_size_tot[b] && !g_size_skip[b]) continue;
            double rate = g_size_tot[b] ? (100.0 * (double)g_size_fa[b] / (double)g_size_tot[b]) : 0.0;
            buf_printf(&sum, "  nodes=%s valid_neg=%3d rej=%3d ref=%3d fa=%3d fa_rate=%.2f%% skip=%d\n",
                       BNAMES[b], g_size_tot[b], g_size_rej[b], g_size_ref[b], g_size_fa[b], rate, g_size_skip[b]);
        }
        buf_puts(&sum, "NEG_BY_FAMILY:\n");
        for (int f = 0; f < FAM_COUNT; f++) {
            int tot = 0;
            for (int v = 0; v < VERDICT_COUNT; v++) tot += g_fam_neg[f][v];
            if (!tot) continue;
            int fa = g_fam_neg[f][VERDICT_FALSE_ACCEPT_T3] + g_fam_neg[f][VERDICT_FALSE_ACCEPT_T4];
            buf_printf(&sum, "  %-8s total=%3d rej=%3d ref=%3d fa_t3=%2d fa_t4=%2d fa_tot=%2d crash=%2d to=%2d skip=%2d\n",
                       FAM_NAMES[f], tot,
                       g_fam_neg[f][VERDICT_INVALID_REJECTED],
                       g_fam_neg[f][VERDICT_HONEST_REFUSED],
                       g_fam_neg[f][VERDICT_FALSE_ACCEPT_T3],
                       g_fam_neg[f][VERDICT_FALSE_ACCEPT_T4],
                       fa,
                       g_fam_neg[f][VERDICT_CRASH],
                       g_fam_neg[f][VERDICT_TIMEOUT],
                       g_fam_neg[f][VERDICT_GEN_SKIP]);
        }
        buf_puts(&sum, "NEG_RULES_WITH_FALSE_ACCEPT:\n");
        int any_fa = 0;
        for (int ri = 0; ri < NEG_RULE_COUNT; ri++) {
            if (!g_rule_fa[ri]) continue;
            any_fa++;
            buf_printf(&sum, "  [%2d] T%d %-8s %-34s seen=%2d rej=%2d ref=%2d fa=%2d\n",
                       ri, NEG_RULES[ri].default_tier, FAM_NAMES[NEG_RULES[ri].family],
                       NEG_RULES[ri].name, g_rule_seen[ri], g_rule_rej[ri], g_rule_ref[ri], g_rule_fa[ri]);
        }
        if (!any_fa) buf_puts(&sum, "  (none)\n");
    }
    if (n_pos > 0) {
        buf_puts(&sum, "POS_BY_FAMILY:\n");
        for (int f = 0; f < FAM_COUNT; f++) {
            int tot = 0;
            for (int v = 0; v < VERDICT_COUNT; v++) tot += g_fam_pos[f][v];
            if (!tot) continue;
            buf_printf(&sum, "  %-8s total=%3d pass=%3d ref=%3d wrong=%2d crash=%2d link=%2d fr=%2d to=%2d skip=%2d\n",
                       FAM_NAMES[f], tot,
                       g_fam_pos[f][VERDICT_VALID_PASS],
                       g_fam_pos[f][VERDICT_HONEST_REFUSED],
                       g_fam_pos[f][VERDICT_WRONG_CODE],
                       g_fam_pos[f][VERDICT_CRASH],
                       g_fam_pos[f][VERDICT_LINK_FAIL],
                       g_fam_pos[f][VERDICT_FALSE_REJECT],
                       g_fam_pos[f][VERDICT_TIMEOUT],
                       g_fam_pos[f][VERDICT_GEN_SKIP]);
        }
    }

    char sum_path[1024];
    snprintf(sum_path, sizeof(sum_path), "%s/summary.txt", g_opt.out_dir);
    write_text_file(sum_path, sum.data, sum.len);
    fputs(sum.data, stdout);
    buf_free(&sum);

    c_free(g_jobs);
    if (!g_opt.keep_tmp) rm_rf(g_opt.work_root);
    return g_stopping ? 130 : 0;
}
