/*
 * mx_host.c: the plugins of a compilation. An option names the modules that a plugin serves; the first question to one
 * starts it. A library is no program: the plugin server of the toolchain loads it.
 *
 * Measured with the stock compiler 6.4.4: the environment of a plugin is empty, standard error stays that of the compiler,
 * both sides first exchange their protocol versions, and a server has to name the feature `load-plugin-library`.
 */
#include "mx.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PROTOCOL 8u                            /* what we speak; plugins of version 7 differ in nothing that we use */
#define ANSWER_MAX (UINT64_C(1) << 31)         /* no expansion is as long as that: the length is junk */

/* One running program. */
typedef struct Process {
    const char *path;
    pid_t pid;                                 /* 0: not running */
    pid_t owner;                               /* the compiler process it belongs to */
    int to, from;
    bool loads;                                /* it is a server */
    ONE_VEC(const char *) loaded;              /* libraries */
} Process;

/* What an option says about one module. */
typedef struct Served {
    StrView module;
    const char *library;                       /* NULL: the program is the plugin itself */
    const char *program;                       /* NULL: there is no server for the library */
} Served;

typedef struct MxCacheEntry {
    uint32_t hash;
    StrView module;
    StrView message;
    StrView reply;
} MxCacheEntry;

struct MxHost {
    Arena *arena;
    const OneOptions *options;
    ONE_VEC(Process *) processes;
    ONE_VEC(Served) served;                    /* in the order of the options; without a module: a folder */
    ONE_VEC(Served) found;                     /* what was asked for */
    uint32_t patience;
    const char *server;                        /* of the toolchain, or NULL */
    MxCacheEntry *cache;
    uint32_t cache_cap, cache_count;
};

/* ---- What the options name ---- */

/* `a#b#c` in its parts; what is missing is empty. */
static StrView part_of(const char *text, uint32_t number) {
    for (; number > 0; number--) {
        text = strchr(text, '#');
        if (!text) return sv_empty();
        text++;
    }
    return sv_make(text, (uint32_t)strcspn(text, "#"));
}

static const char *copy_or_null(Arena *arena, StrView s) {
    return s.len ? arena_copy_bytes(arena, s.ptr, s.len) : NULL;
}

/* `A,B` */
static void serve_all(MxHost *h, StrView modules, const char *library, const char *program) {
    uint32_t from = 0;
    for (uint32_t i = 0; i <= modules.len; i++) {
        if (i < modules.len && modules.ptr[i] != ',') continue;
        if (i > from) *ONE_PUSH(h->arena, &h->served) = (Served){sv_make(modules.ptr + from, i - from), library, program};
        from = i + 1;
    }
}

/* `M` in `dir/libM.dylib` */
static StrView module_of_library(const char *path) {
    static const char k_end[] = ".dylib";
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    const size_t len = strlen(name), end = sizeof(k_end) - 1;
    if (strncmp(name, "lib", 3) != 0 || len <= 3 + end || strcmp(name + len - end, k_end) != 0) return sv_empty();
    return sv_make(name + 3, (uint32_t)(len - 3 - end));
}

/* The server stands beside the compiler that the SDK came with: `<developer>/Platforms/X.platform/...`. */
static const char *toolchain_server(MxHost *h) {
    const char *sdk = h->options->sdk_path, *platforms = sdk ? strstr(sdk, "/Platforms/") : NULL;
    if (!platforms) return NULL;
    const char *path = one_printf(h->arena, "%.*s/Toolchains/XcodeDefault.xctoolchain/usr/bin/swift-plugin-server",
                                  (int)(platforms - sdk), sdk);
    return access(path, X_OK) == 0 ? path : NULL;
}

/* Behind the options, the folders that the stock driver names without being asked: those of the platform, a simulator has
 * those of its device, with the server of the platform, then those of the toolchain. */
static void add_own_folders(MxHost *h) {
    static const char k_platform[] = ".platform/", k_simulator[] = "Simulator";
    static const char *const k_folders[] = {"usr/lib/swift/host/plugins", "usr/local/lib/swift/host/plugins"};
    const char *sdk = h->options->sdk_path, *platforms = sdk ? strstr(sdk, "/Platforms/") : NULL;
    const char *end = platforms ? strstr(platforms, k_platform) : NULL;
    if (!end) return;
    const size_t simulator = sizeof(k_simulator) - 1;
    const bool simulated = (size_t)(end - platforms) > simulator && !strncmp(end - simulator, k_simulator, simulator);
    const char *root = one_printf(h->arena, "%.*s%s.platform/Developer", (int)(end - sdk - (simulated ? (int)simulator : 0)), sdk,
                                  simulated ? "OS" : "");
    const char *server = one_printf(h->arena, "%s/usr/bin/swift-plugin-server", root);
    if (access(server, X_OK) != 0) server = h->server;
    const char *tools = one_printf(h->arena, "%.*s/Toolchains/XcodeDefault.xctoolchain", (int)(platforms - sdk), sdk);
    for (size_t i = 0; i < 2 * sizeof(k_folders) / sizeof(k_folders[0]); i++) {
        const bool own = i < 2;
        *ONE_PUSH(h->arena, &h->served) = (Served){.library = one_printf(h->arena, "%s/%s", own ? root : tools, k_folders[i % 2]),
                                                   .program = own ? server : h->server};
    }
}

/* Folders are looked into when a module is asked for; everything else names its modules. */
static void read_options(MxHost *h) {
    for (uint32_t i = 0; i < h->options->plugin_count; i++) {
        const OnePlugin *p = &h->options->plugins[i];
        const char *first = copy_or_null(h->arena, part_of(p->text, 0));
        const char *second = copy_or_null(h->arena, part_of(p->text, 1));
        switch (p->kind) {
            case ONE_PLUGIN_EXECUTABLE: serve_all(h, part_of(p->text, 1), NULL, first); break;
            case ONE_PLUGIN_LIBRARY: serve_all(h, first ? module_of_library(first) : sv_empty(), first, h->server); break;
            case ONE_PLUGIN_RESOLVED:
                serve_all(h, part_of(p->text, 2), first, second ? second : first ? h->server : NULL);
                break;
            case ONE_PLUGIN_PATH: case ONE_PLUGIN_EXTERNAL_PATH:
                *ONE_PUSH(h->arena, &h->served) = (Served){.library = first,
                                                           .program = p->kind == ONE_PLUGIN_PATH ? h->server : second};
                break;
        }
    }
}

MxHost *mx_host_new(Arena *arena, const OneOptions *options) {
    MxHost *h = ONE_NEW(arena, MxHost);
    h->arena = arena;
    h->options = options;
    h->patience = 120000;
    h->server = toolchain_server(h);
    read_options(h);
    add_own_folders(h);
    return h;
}

void mx_host_patience(MxHost *host, uint32_t ms) { host->patience = ms; }

/* The first option that has a plugin for the module, as the stock compiler takes it. */
static bool look_up(MxHost *h, StrView module, Served *out) {
    for (uint32_t i = 0; i < h->served.count; i++) {
        *out = h->served.items[i];
        if (sv_eq(out->module, module)) return true;
        if (out->module.len || !out->library) continue;
        out->module = arena_copy_sv(h->arena, module);
        out->library = one_printf(h->arena, "%s/lib%.*s.dylib", out->library, (int)module.len, module.ptr);
        if (access(out->library, R_OK) == 0) return true;
    }
    return false;
}

static bool find_served(MxHost *h, StrView module, Served *out) {
    for (uint32_t i = 0; i < h->found.count; i++) {
        *out = h->found.items[i];
        if (sv_eq(out->module, module)) return true;
    }
    if (!look_up(h, module, out)) return false;
    *ONE_PUSH(h->arena, &h->found) = *out;
    return true;
}

bool mx_serves(MxHost *host, StrView module) {
    Served s;
    return find_served(host, module, &s);
}

/* ---- Bytes to and from a process ---- */

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Waits until the pipe is ready. `until` moves with every byte: only silence counts. */
static bool wait_for(int fd, short what, int64_t until) {
    for (;;) {
        const int64_t left = until - now_ms();
        if (left <= 0) return false;
        struct pollfd p = {.fd = fd, .events = what};
        const int n = poll(&p, 1, left > 1000000 ? 1000000 : (int)left);
        if (n > 0) return true;
        if (n < 0 && errno != EINTR) return false;
    }
}

typedef enum Moved { MOVED = 0, GONE, SILENT } Moved;

static Moved move_bytes(int fd, void *bytes, size_t count, bool out, uint32_t patience) {
    char *at = bytes;
    int64_t until = now_ms() + patience;
    while (count) {
        const ssize_t n = out ? write(fd, at, count) : read(fd, at, count);
        if (n > 0) {
            at += n;
            count -= (size_t)n;
            until = now_ms() + patience;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return GONE;
        if (!wait_for(fd, out ? POLLOUT : POLLIN, until)) return SILENT;
    }
    return MOVED;
}

static uint64_t little_endian(uint64_t n) {
    unsigned char bytes[8];
    for (int i = 0; i < 8; i++) bytes[i] = (unsigned char)(n >> (8 * i));
    memcpy(&n, bytes, 8);
    return n;
}

/* ---- Processes ---- */

static void stop(Process *p) {
    if (!p->pid) return;
    close(p->to);
    close(p->from);
    if (p->owner == getpid()) {
        kill(p->pid, SIGKILL);
        while (waitpid(p->pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    p->pid = 0;
    p->loaded.count = 0;
    p->loads = false;
}

/* The pipes are ours alone: any other child of the compiler would keep a plugin alive that waits for their end. */
static bool our_end(int fd) {
    return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 && fcntl(fd, F_SETFL, O_NONBLOCK) == 0 && fcntl(fd, F_SETNOSIGPIPE, 1) == 0;
}

static bool spawn_with(const char *const *args, int in, int out, pid_t *pid) {
    char *const no_environment[] = {NULL};
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    if (posix_spawn_file_actions_init(&files) != 0) return false;
    if (posix_spawnattr_init(&attributes) != 0) {
        posix_spawn_file_actions_destroy(&files);
        return false;
    }
    const bool ok = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT) == 0 &&
                    posix_spawn_file_actions_adddup2(&files, in, STDIN_FILENO) == 0 &&
                    posix_spawn_file_actions_adddup2(&files, out, STDOUT_FILENO) == 0 &&
                    posix_spawn_file_actions_addinherit_np(&files, STDERR_FILENO) == 0 &&
                    posix_spawn(pid, args[0], &files, &attributes, (char *const *)(uintptr_t)args, no_environment) == 0;
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&files);
    return ok;
}

/* The rules that the stock compiler gives to sandbox-exec, word for word: a plugin may read libraries and start programs. */
static const char k_sandbox[] =
    "(version 1)\n(deny default)\n(import \"system.sb\")\n"
    "(deny mach-lookup (global-name-prefix \"\") (local-name-prefix \"\") (xpc-service-name-prefix \"\"))\n"
    "(allow file-read-metadata)\n(allow file-read* (regex #\"\\.dylib$\"))\n(allow process-exec*)\n";

static bool can_execute(const char *path) {
    struct stat st;
    if (!path || stat(path, &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) {
        errno = S_ISDIR(st.st_mode) ? EISDIR : EACCES;
        return false;
    }
    return access(path, X_OK) == 0;
}

static bool start(MxHost *h, Process *p) {
    if (!can_execute(p->path)) return false;
    const char *const confined[] = {"/usr/bin/sandbox-exec", "-p", k_sandbox, p->path, NULL};
    const char *const free_args[] = {p->path, NULL};
    int in[2], out[2];
    if (pipe(in) != 0) return false;
    if (pipe(out) != 0) {
        close(in[0]);
        close(in[1]);
        return false;
    }
    bool ok = our_end(in[1]) && our_end(out[0]);
    ok = ok && spawn_with(h->options->plugins_unconfined ? free_args : confined, in[0], out[1], &p->pid);
    close(in[0]);
    close(out[1]);
    if (!ok) {
        close(in[1]);
        close(out[0]);
        p->pid = 0;
        return false;
    }
    p->owner = getpid();
    p->to = in[1];
    p->from = out[0];
    return true;
}

static Process *process_at(MxHost *h, const char *path) {
    for (uint32_t i = 0; i < h->processes.count; i++) {
        if (!strcmp(h->processes.items[i]->path, path)) return h->processes.items[i];
    }
    Process *p = ONE_NEW(h->arena, Process);
    p->path = path;
    *ONE_PUSH(h->arena, &h->processes) = p;
    return p;
}

void mx_host_close(MxHost *host) {
    for (uint32_t i = 0; host && i < host->processes.count; i++) stop(host->processes.items[i]);
}

/* ---- Questions ---- */

static const MxValue *exchange(MxHost *h, Arena *arena, Process *p, StrView module, StrView message,
                               const char *answer, const char **why) {
    uint64_t length = little_endian(message.len);
    Moved moved = move_bytes(p->to, &length, sizeof(length), true, h->patience);
    if (moved == MOVED) moved = move_bytes(p->to, (void *)(uintptr_t)message.ptr, message.len, true, h->patience);
    if (moved == MOVED) moved = move_bytes(p->from, &length, sizeof(length), false, h->patience);
    length = little_endian(length);
    const MxValue *result = NULL;
    if (moved == SILENT) {
        *why = one_printf(arena, "the plugin of a macro does not answer ('%s' for module '%.*s')",
                          p->path, (int)module.len, module.ptr);
    } else {
        *why = one_printf(arena, "failed to receive result from plugin '%s' for module '%.*s'",
                          p->path, (int)module.len, module.ptr);
    }
    if (moved == MOVED && length < ANSWER_MAX) {
        char *text = ONE_NEW_N(arena, char, length + 1);
        moved = move_bytes(p->from, text, (size_t)length, false, h->patience);
        if (moved == SILENT) {
            *why = one_printf(arena, "the plugin of a macro does not answer ('%s' for module '%.*s')",
                              p->path, (int)module.len, module.ptr);
        }
        if (moved == MOVED) result = mx_member(mx_parse(arena, sv_make(text, (uint32_t)length)), answer);
    }
    if (!result) stop(p);
    return result;
}

static bool agree_on_protocol(MxHost *h, Arena *arena, Process *p, StrView module, const char **why) {
    const char *message = one_printf(arena, "{\"getCapability\":{\"capability\":{\"protocolVersion\":%u}}}", PROTOCOL);
    const MxValue *answer = exchange(h, arena, p, module, sv_from_cstr(message), "getCapabilityResult", why);
    if (!answer) return false;
    const MxValue *features = mx_member(mx_member(answer, "capability"), "features");
    for (const MxValue *f = features && features->kind == MX_ARRAY ? features->first : NULL; f; f = f->next) {
        p->loads |= sv_eq_cstr(mx_string(f), "load-plugin-library");
    }
    return true;
}

static bool load_library(MxHost *h, Arena *arena, Process *p, const char *library, StrView module, const char **why) {
    for (uint32_t i = 0; i < p->loaded.count; i++) {
        if (!strcmp(p->loaded.items[i], library)) return true;
    }
    if (!p->loads) {
        *why = one_printf(arena, "the server '%s' for macro library '%s' (module '%.*s') cannot load one",
                          p->path, library, (int)module.len, module.ptr);
        return false;
    }
    OneText t = {.arena = arena};
    one_text(&t, "{\"loadPluginLibrary\":{\"libraryPath\":");
    mx_put_string(&t, sv_from_cstr(library));
    one_text(&t, ",\"moduleName\":");
    mx_put_string(&t, module);
    one_text(&t, "}}");
    const MxValue *answer = exchange(h, arena, p, module, sv_make(t.items, t.count), "loadPluginLibraryResult", why);
    if (!answer) return false;
    const MxValue *loaded = mx_member(answer, "loaded");
    if (!loaded || loaded->kind != MX_TRUE) {
        *why = one_printf(arena, "the server '%s' cannot load macro library '%s' (module '%.*s')",
                          p->path, library, (int)module.len, module.ptr);
        return false;
    }
    *ONE_PUSH(h->arena, &p->loaded) = library;
    return true;
}

static uint32_t cache_hash(StrView module, StrView message) {
    uint32_t h = sv_hash(module) ^ (sv_hash(message) * 2654435761u);
    return h ? h : 1u;
}

static void cache_grow(MxHost *h) {
    uint32_t ncap = h->cache_cap ? h->cache_cap * 2u : 128u;
    MxCacheEntry *nt = ONE_NEW_N(h->arena, MxCacheEntry, ncap);
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < h->cache_cap; i++) {
        if (!h->cache[i].hash) continue;
        uint32_t idx = h->cache[i].hash & mask;
        while (nt[idx].hash) idx = (idx + 1u) & mask;
        nt[idx] = h->cache[i];
    }
    h->cache = nt;
    h->cache_cap = ncap;
}

static const MxCacheEntry *cache_get(const MxHost *h, StrView module, StrView message) {
    if (!h->cache_cap) return NULL;
    uint32_t hash = cache_hash(module, message);
    uint32_t mask = h->cache_cap - 1u;
    uint32_t idx = hash & mask;
    for (;;) {
        const MxCacheEntry *e = &h->cache[idx];
        if (!e->hash) return NULL;
        if (e->hash == hash && sv_eq(e->module, module) && sv_eq(e->message, message)) return e;
        idx = (idx + 1u) & mask;
    }
}

static void cache_put(MxHost *h, StrView module, StrView message, const char *raw, uint32_t len) {
    if (cache_get(h, module, message)) return;
    if ((h->cache_count + 1u) * 2u >= h->cache_cap) cache_grow(h);
    uint32_t hash = cache_hash(module, message);
    uint32_t mask = h->cache_cap - 1u;
    uint32_t idx = hash & mask;
    while (h->cache[idx].hash) idx = (idx + 1u) & mask;
    h->cache[idx] = (MxCacheEntry){
        hash,
        arena_copy_sv(h->arena, module),
        arena_copy_sv(h->arena, message),
        arena_copy_sv(h->arena, sv_make(raw, len)),
    };
    h->cache_count++;
}

typedef struct PrefetchWorker {
    const MxPrefetchJob *jobs;
    const Served *served;
    char **replies;
    uint32_t *reply_lens;
    uint32_t count;
    uint32_t wid;
    uint32_t stride;
    uint32_t patience;
    bool unconfined;
} PrefetchWorker;

static bool worker_spawn_raw(bool unconfined, const char *program, pid_t *pid, int *to, int *from) {
    if (!can_execute(program)) return false;
    const char *const confined[] = {"/usr/bin/sandbox-exec", "-p", k_sandbox, program, NULL};
    const char *const free_args[] = {program, NULL};
    int in[2], out[2];
    if (pipe(in) != 0) return false;
    if (pipe(out) != 0) { close(in[0]); close(in[1]); return false; }
    bool ok = our_end(in[1]) && our_end(out[0]);
    ok = ok && spawn_with(unconfined ? free_args : confined, in[0], out[1], pid);
    close(in[0]);
    close(out[1]);
    if (!ok) { close(in[1]); close(out[0]); *pid = 0; return false; }
    *to = in[1];
    *from = out[0];
    return true;
}

static char *worker_exchange_raw(int to, int from, StrView msg, uint32_t patience, uint32_t *out_len) {
    uint64_t length = little_endian(msg.len);
    Moved moved = move_bytes(to, &length, sizeof(length), true, patience);
    if (moved == MOVED) moved = move_bytes(to, (void *)(uintptr_t)msg.ptr, msg.len, true, patience);
    if (moved == MOVED) moved = move_bytes(from, &length, sizeof(length), false, patience);
    length = little_endian(length);
    if (moved != MOVED || length >= ANSWER_MAX) return NULL;
    char *buf = malloc((size_t)length + 1u);
    if (!buf) return NULL;
    moved = move_bytes(from, buf, (size_t)length, false, patience);
    if (moved != MOVED) { free(buf); return NULL; }
    buf[length] = '\0';
    *out_len = (uint32_t)length;
    return buf;
}

static void worker_stop_raw(pid_t pid, int to, int from) {
    if (!pid) return;
    close(to);
    close(from);
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static bool json_has_loaded_true(const char *r) {
    const char *p = strstr(r, "\"loaded\"");
    if (!p) return false;
    p += 8;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return strncmp(p, "true", 4) == 0;
}

/* Minimal JSON string append into a malloc'd buffer for worker loadPluginLibrary calls. */
static bool worker_load_lib(int to, int from, const char *lib, StrView mod, uint32_t patience) {
    char cap_msg[128];
    int cn = snprintf(cap_msg, sizeof(cap_msg), "{\"getCapability\":{\"capability\":{\"protocolVersion\":%u}}}", PROTOCOL);
    if (cn <= 0) return false;
    uint32_t rlen = 0;
    char *r = worker_exchange_raw(to, from, sv_make(cap_msg, (uint32_t)cn), patience, &rlen);
    if (!r) return false;
    bool loads = strstr(r, "load-plugin-library") != NULL;
    free(r);
    if (!loads) return false;
    size_t lcap = strlen(lib) * 2u + mod.len * 2u + 128u;
    char *lmsg = malloc(lcap);
    if (!lmsg) return false;
    int ln = snprintf(lmsg, lcap, "{\"loadPluginLibrary\":{\"libraryPath\":\"%s\",\"moduleName\":\"%.*s\"}}",
                      lib, (int)mod.len, mod.ptr);
    if (ln <= 0) { free(lmsg); return false; }
    r = worker_exchange_raw(to, from, sv_make(lmsg, (uint32_t)ln), patience, &rlen);
    free(lmsg);
    if (!r) return false;
    bool ok = json_has_loaded_true(r);
    free(r);
    return ok;
}

static void *prefetch_thread(void *arg) {
    PrefetchWorker *w = arg;
    pid_t pid = 0;
    int to = -1, from = -1;
    const char *cur_prog = NULL;
    const char *cur_lib = NULL;
    const char *failed_prog = NULL;
    const char *failed_lib = NULL;
    for (uint32_t i = w->wid; i < w->count; i += w->stride) {
        const Served *s = &w->served[i];
        if (!s->program || (s->library && (strchr(s->library, '"') || strchr(s->library, '\\')))) continue;
        if (failed_prog == s->program && failed_lib == s->library) continue;
        if (pid && cur_prog != s->program && strcmp(cur_prog, s->program) != 0) {
            worker_stop_raw(pid, to, from);
            pid = 0;
            cur_prog = NULL;
            cur_lib = NULL;
        }
        if (!pid) {
            if (!worker_spawn_raw(w->unconfined, s->program, &pid, &to, &from)) {
                failed_prog = s->program; failed_lib = s->library;
                continue;
            }
            cur_prog = s->program;
            if (s->library) {
                if (!worker_load_lib(to, from, s->library, w->jobs[i].module, w->patience)) {
                    worker_stop_raw(pid, to, from);
                    pid = 0; cur_prog = NULL; cur_lib = NULL;
                    failed_prog = s->program; failed_lib = s->library;
                    continue;
                }
                cur_lib = s->library;
            } else {
                char cap_msg[128];
                int cn = snprintf(cap_msg, sizeof(cap_msg), "{\"getCapability\":{\"capability\":{\"protocolVersion\":%u}}}", PROTOCOL);
                uint32_t rlen = 0;
                char *r = cn > 0 ? worker_exchange_raw(to, from, sv_make(cap_msg, (uint32_t)cn), w->patience, &rlen) : NULL;
                if (!r) {
                    worker_stop_raw(pid, to, from);
                    pid = 0; cur_prog = NULL; cur_lib = NULL;
                    failed_prog = s->program; failed_lib = s->library;
                    continue;
                }
                free(r);
            }
        } else if (s->library && (!cur_lib || (cur_lib != s->library && strcmp(cur_lib, s->library) != 0))) {
            /* Different library on the same server: let the main thread handle it on miss to keep worker simple. */
            continue;
        }
        uint32_t rlen = 0;
        char *reply = worker_exchange_raw(to, from, w->jobs[i].message, w->patience, &rlen);
        if (!reply) {
            worker_stop_raw(pid, to, from);
            pid = 0; cur_prog = NULL; cur_lib = NULL;
            continue;
        }
        w->replies[i] = reply;
        w->reply_lens[i] = rlen;
    }
    worker_stop_raw(pid, to, from);
    return NULL;
}

void mx_host_prefetch(MxHost *host, const MxPrefetchJob *jobs, uint32_t count) {
    if (!host || !jobs || count < 8u) return;
    /* Pre-resolve every module on the main thread so workers only read immutable data. */
    Served *served = calloc(count, sizeof(*served));
    char **replies = calloc(count, sizeof(*replies));
    uint32_t *reply_lens = calloc(count, sizeof(*reply_lens));
    if (!served || !replies || !reply_lens) { free(served); free(replies); free(reply_lens); return; }
    uint32_t runnable = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (find_served(host, jobs[i].module, &served[i]) && served[i].program) runnable++;
    }
    if (runnable < 8u) { free(served); free(replies); free(reply_lens); return; }
    uint32_t nworkers = (runnable + 7u) / 8u;
    uint32_t max_workers = runnable >= 64u ? 8u : 6u;
    if (nworkers > max_workers) nworkers = max_workers;
    if (nworkers < 2u) nworkers = 2u;
    PrefetchWorker workers[8];
    pthread_t threads[8];
    bool started[8] = {0};
    for (uint32_t w = 0; w < nworkers; w++) {
        workers[w] = (PrefetchWorker){
            .jobs = jobs, .served = served, .replies = replies, .reply_lens = reply_lens,
            .count = count, .wid = w, .stride = nworkers, .patience = host->patience,
            .unconfined = host->options->plugins_unconfined,
        };
        started[w] = pthread_create(&threads[w], NULL, prefetch_thread, &workers[w]) == 0;
    }
    for (uint32_t w = 0; w < nworkers; w++) {
        if (started[w]) pthread_join(threads[w], NULL);
    }
    for (uint32_t i = 0; i < count; i++) {
        if (!replies[i]) continue;
        cache_put(host, jobs[i].module, jobs[i].message, replies[i], reply_lens[i]);
        free(replies[i]);
    }
    free(served);
    free(replies);
    free(reply_lens);
}

const MxValue *mx_ask(MxHost *host, Arena *arena, StrView module, StrView message, const char *answer, const char **why) {
    const MxCacheEntry *hit = cache_get(host, module, message);
    if (hit) {
        const MxValue *parsed = mx_parse(arena, hit->reply);
        const MxValue *result = mx_member(parsed, answer);
        if (result) return result;
    }
    Served s;
    if (!find_served(host, module, &s)) {
        *why = one_printf(arena, "no plugin is named for module '%.*s' of a macro", (int)module.len, module.ptr);
        return NULL;
    }
    if (!s.program) {
        *why = one_printf(arena, "the plugin server of the toolchain is not found for module '%.*s'",
                          (int)module.len, module.ptr);
        return NULL;
    }
    Process *p = process_at(host, s.program);
    if (p->pid && p->owner != getpid()) stop(p);        /* after a fork: that one talks to the other compiler process */
    if (!p->pid) {
        if (!start(host, p)) {
            const char *reason = strerror(errno);
            *why = one_printf(arena, "the plugin of a macro cannot be started ('%s' for module '%.*s': %s)",
                              p->path, (int)module.len, module.ptr, reason);
            return NULL;
        }
        if (!agree_on_protocol(host, arena, p, module, why)) return NULL;
    }
    if (s.library && !load_library(host, arena, p, s.library, module, why)) return NULL;
    return exchange(host, arena, p, module, message, answer, why);
}
