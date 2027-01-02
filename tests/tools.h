/* What the test tools in this directory need to read files and to run programs. Each tool is one C file that includes this. */
#ifndef RAPIDC_TEST_TOOLS_H
#define RAPIDC_TEST_TOOLS_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <libproc.h>
#include <poll.h>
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

/* ---- memory: one arena for each case, freed at once ---- */

typedef struct Block { struct Block *next; size_t used, cap; } Block;
typedef struct { Block *head; } Arena;

static void die(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fprintf(stderr, "%s: ", getprogname());
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(3);
}

static void *arena_alloc(Arena *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!a->head || a->head->cap - a->head->used < n) {
        size_t cap = n > 65536 ? n : 65536;
        Block *b = malloc(sizeof(Block) + 16 + cap);
        if (!b) die("out of memory");
        *b = (Block){a->head, 0, cap};
        a->head = b;
    }
    char *base = (char *)(((uintptr_t)(a->head + 1) + 15) & ~(uintptr_t)15);
    void *p = base + a->head->used;
    a->head->used += n;
    return memset(p, 0, n);
}

static void arena_free(Arena *a) {
    while (a->head) {
        Block *next = a->head->next;
        free(a->head);
        a->head = next;
    }
}

static char *text_n(Arena *a, const char *s, size_t n) {
    char *p = arena_alloc(a, n + 1);
    memcpy(p, s, n);
    return p;
}

__attribute__((format(printf, 2, 3))) static char *text(Arena *a, const char *format, ...) {
    va_list ap, again;
    va_start(ap, format);
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, format, ap);
    char *p = arena_alloc(a, (size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, format, again);
    va_end(again);
    va_end(ap);
    return p;
}

typedef struct { char *data; size_t len, cap; } Buffer;

static void put_n(Buffer *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->data = realloc(b->data, b->cap);
        if (!b->data) die("out of memory");
    }
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void put(Buffer *b, const char *s) { put_n(b, s, strlen(s)); }

static char *finish(Arena *a, Buffer *b) {
    char *p = text_n(a, b->data ? b->data : "", b->len);
    free(b->data);
    *b = (Buffer){0};
    return p;
}

/* ---- files ---- */

static char *read_file(Arena *a, const char *path, size_t *size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return NULL;
    if (fstat(fd, &st) != 0) return close(fd), NULL;
    char *p = arena_alloc(a, (size_t)st.st_size + 1);
    size_t n = 0;
    for (ssize_t got; n < (size_t)st.st_size && (got = read(fd, p + n, (size_t)st.st_size - n)) > 0;) n += (size_t)got;
    close(fd);
    if (size) *size = n;
    return p;
}

static bool write_file(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "we");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static bool is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st, (void)type, (void)ftw;
    return remove(path);
}

/* Programs that were killed may still write for a moment, so it tries again. */
static void remove_tree(const char *path) {
    for (int i = 0; i < 10 && access(path, F_OK) == 0; i++) {
        if (i) usleep(50000);
        nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Sorted names in a directory that end in `suffix`. */
static char **list_dir(Arena *a, const char *path, const char *suffix, size_t *count) {
    size_t n = 0, cap = 64, len = strlen(suffix);
    char **names = arena_alloc(a, cap * sizeof *names);
    DIR *d = opendir(path);
    *count = 0;
    if (!d) return names;
    for (struct dirent *e; (e = readdir(d));) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l < len || strcmp(e->d_name + l - len, suffix) != 0) continue;
        if (n == cap) {
            char **more = arena_alloc(a, 2 * cap * sizeof *more);
            memcpy(more, names, n * sizeof *more);
            names = more;
            cap *= 2;
        }
        names[n++] = text(a, "%s", e->d_name);
    }
    closedir(d);
    qsort(names, n, sizeof *names, by_name);
    *count = n;
    return names;
}

/* ---- programs ---- */

typedef struct { int status; char *out; size_t out_len; char *err; } Run; /* status -signal, -999 for a time-out */

static atomic_bool stopping;

static void on_signal(int sig) { (void)sig, stopping = true; }

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Runs a program in its own process group, with limits on time and memory. `merge` puts stderr into `out`; `env` NULL: ours. */
static Run run(Arena *a, const char *const *argv, char *const *env, const char *cwd, double seconds, bool merge) {
    enum { LIMIT_MB = 6144 };
    Run r = {.status = -1, .out = "", .err = ""};
    int fds[2][2];
    if (stopping) return r;
    for (int i = 0; i < 2; i++)
        if (pipe(fds[i]) != 0) die("pipe: %s", strerror(errno));
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    sigset_t none;
    sigemptyset(&none);
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, fds[0][1], 1);
    posix_spawn_file_actions_adddup2(&actions, merge ? fds[0][1] : fds[1][1], 2);
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (cwd) posix_spawn_file_actions_addchdir(&actions, cwd);
#else
    if (cwd) posix_spawn_file_actions_addchdir_np(&actions, cwd);
#endif
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setsigmask(&attr, &none);
    pid_t pid;
    int error = posix_spawnp(&pid, argv[0], &actions, &attr, (char *const *)(uintptr_t)argv, env ? env : environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    close(fds[0][1]);
    close(fds[1][1]);
    Buffer got[2] = {0};
    if (error) {
        put(&got[0], argv[0]), put(&got[0], ": "), put(&got[0], strerror(error));
    } else {
        struct pollfd p[2] = {{fds[0][0], POLLIN, 0}, {fds[1][0], POLLIN, 0}};
        double end = now() + seconds;
        const char *killed = NULL;
        while ((p[0].fd >= 0 || p[1].fd >= 0) && !killed) {
            poll(p, 2, 50);
            for (int i = 0; i < 2; i++) {
                char chunk[65536];
                if (p[i].fd < 0 || !p[i].revents) continue;
                ssize_t n = read(p[i].fd, chunk, sizeof chunk);
                if (n > 0) put_n(&got[i], chunk, (size_t)n);
                else if (n == 0 || errno != EINTR) p[i].fd = -1;
            }
            struct rusage_info_v4 usage;
            if (now() > end) killed = "timeout";
            else if (stopping) killed = "stopped";
            else if (got[0].len + got[1].len > 64u << 20) killed = "too much output";
            else if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&usage) == 0 &&
                     usage.ri_phys_footprint >> 20 > LIMIT_MB) killed = "too much memory";
        }
        int status = 0;
        while (!killed) { /* the output is closed, so the program ends now, unless it closed it by itself */
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno != EINTR)) break;
            if (now() > end || stopping) killed = "timeout";
            else usleep(500);
        }
        if (killed) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            got[0].len = 0;
            put(&got[0], killed);
            r.status = -999;
        } else {
            r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
        }
    }
    close(fds[0][0]);
    close(fds[1][0]);
    r.out_len = got[0].len;
    r.out = finish(a, &got[0]);
    r.err = finish(a, &got[1]);
    return r;
}

#endif
