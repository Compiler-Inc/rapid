/*
 * crash.c: handlers for signals from outside and for faults of the compiler (crash.h).
 * What runs inside a handler uses only calls that are allowed there: no stdio, no malloc.
 */
#include "crash.h"
#include "input_limits.h"
#include "out_file.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CRASH_SANITIZED 1
#include <sanitizer/common_interface_defs.h>
#endif
#endif
#ifndef CRASH_SANITIZED
#define CRASH_SANITIZED 0
#endif

CrashNow crash_now;

static struct {
    char *volatile text;               /* memory shared with the parent; NULL: standard error */
    size_t text_size;
    volatile sig_atomic_t json;
    uintptr_t stack_low, stack_high;   /* of the thread that compiles */
    pid_t parent;                      /* in a worker */
} state;

/* ---- Workers ---- */

/* Like the notes of out_file.c: never freed, because a handler may be reading. A number that is done is taken again. */
typedef struct Worker {
    struct Worker *next;
    _Atomic pid_t pid;                 /* 0: free */
} Worker;
static _Atomic(Worker *) workers;

/* All that end a process from outside and can be caught. SIGPIPE: nobody reads what the compiler says any more. */
static const int k_endings[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGXCPU};
enum { ENDINGS = sizeof(k_endings) / sizeof(k_endings[0]) };

static void endings_set(sigset_t *set) {
    sigemptyset(set);
    for (int i = 0; i < ENDINGS; i++) sigaddset(set, k_endings[i]);
}

pid_t crash_fork_worker(void) {
    Worker *w = atomic_load(&workers);
    while (w && atomic_load(&w->pid)) w = w->next;
    if (!w) {
        w = calloc(1, sizeof(*w));
        if (!w) return -1;
        w->next = atomic_load(&workers);
        while (!atomic_compare_exchange_weak(&workers, &w->next, w)) {}
    }
    /* A signal between the fork and the note would leave a worker behind. */
    sigset_t block, before;
    endings_set(&block);
    pthread_sigmask(SIG_BLOCK, &block, &before);
    const pid_t me = getpid(), child = fork();
    if (child > 0) atomic_store(&w->pid, child);
    if (!child) {
        atomic_store(&workers, NULL);
        state.parent = me;
    }
    const int error = errno;
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    errno = error;
    return child;
}

bool crash_wait_worker(pid_t worker, int *status) {
    /* The number is taken off the list before the system may give it to somebody else. */
    siginfo_t info;
    while (waitid(P_PID, (id_t)worker, &info, WEXITED | WNOWAIT))
        if (errno != EINTR) break;
    for (Worker *w = atomic_load(&workers); w; w = w->next)
        if (atomic_load(&w->pid) == worker) atomic_store(&w->pid, 0);
    while (waitpid(worker, status, 0) < 0)
        if (errno != EINTR) return false;
    return true;
}

bool crash_is_orphan(void) {
    return state.parent && getppid() != state.parent;
}

/* Two seconds are plenty for a worker to remove its file; one that does not end by then is stopped. */
static void end_workers(void) {
    for (Worker *w = atomic_load(&workers); w; w = w->next) {
        const pid_t pid = atomic_load(&w->pid);
        if (pid) kill(pid, SIGTERM);
    }
    const struct timespec pause = {0, 5000000};
    int rounds = 400;
    for (Worker *w = atomic_load(&workers); w; w = w->next) {
        const pid_t pid = atomic_load(&w->pid);
        if (!pid) continue;
        while (rounds > 0 && !waitpid(pid, NULL, WNOHANG)) {
            nanosleep(&pause, NULL);
            rounds--;
        }
        if (rounds > 0) continue;
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
}

static _Noreturn void end_by(int number) {
    signal(number, SIG_DFL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, number);
    pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    kill(getpid(), number);
    for (;;) pause();
}

static void on_ending(int number) {
    end_workers();
    out_remove_unfinished();
    end_by(number);
}

/* ---- Faults ---- */

typedef struct Line {
    char items[900];
    size_t count;
} Line;

static void put(Line *l, const char *text) {
    while (text && *text && l->count + 1 < sizeof(l->items)) l->items[l->count++] = *text++;
}

static void put_quoted(Line *l, const char *text) {
    if (!state.json) {
        put(l, text);
        return;
    }
    for (; text && *text; text++) {
        char one[3] = {*text, 0, 0};
        if ((unsigned char)*text < ' ') one[0] = ' ';
        else if (*text == '"' || *text == '\\') {
            one[0] = '\\';
            one[1] = *text;
        }
        put(l, one);
    }
}

static void put_number(Line *l, uint64_t n) {
    char digits[24], *at = digits + sizeof(digits) - 1;
    *at = '\0';
    do *--at = (char)('0' + n % 10u); while (n /= 10u);
    put(l, at);
}

static void put_reason(Line *l, int number, bool deep) {
    put(l, "internal error: the compiler crashed (signal ");
    put_number(l, (uint64_t)number);
    put(l, deep ? ", no stack left)" : ")");
    if (crash_now.stage) {
        put(l, " in stage ");
        put(l, crash_now.stage);
    }
    if (crash_now.symbol) {
        put(l, " at ");
        put_quoted(l, crash_now.symbol);
    }
}

/* The last place that is known, else the start of the file: a tool that reads errors shows no line without one. */
static void put_line(Line *l, int number, bool deep) {
    const uint32_t line = crash_now.line ? crash_now.line : 1, col = crash_now.line && crash_now.col ? crash_now.col : 1;
    if (state.json) {
        put(l, "{\"file\":\"");
        put_quoted(l, crash_now.file);
        put(l, "\",\"line\":");
        put_number(l, line);
        put(l, ",\"column\":");
        put_number(l, col);
        put(l, ",\"severity\":\"error\",\"message\":\"");
        put_reason(l, number, deep);
        put(l, "\"}\n");
        return;
    }
    if (crash_now.file) {
        put(l, crash_now.file);
        put(l, ":");
        put_number(l, line);
        put(l, ":");
        put_number(l, col);
        put(l, ": error: ");
    } else put(l, "error: ");
    put_reason(l, number, deep);
    put(l, "\n");
}

static void report(int number, bool deep) {
    static Line line;                  /* the stack for handlers is small */
    char *shared = state.text;
    line.count = 0;
    if (shared) {
        put_reason(&line, number, deep);
        if (line.count >= state.text_size) line.count = state.text_size - 1;
        memcpy(shared, line.items, line.count);
        shared[line.count] = '\0';
        return;
    }
    put_line(&line, number, deep);
    for (size_t at = 0; at < line.count;) {
        const ssize_t n = write(STDERR_FILENO, line.items + at, line.count - at);
        if (n <= 0 && errno != EINTR) break;
        if (n > 0) at += (size_t)n;
    }
}

static void on_fault(int number, siginfo_t *info, void *context) {
    (void)context;
    const uintptr_t at = (uintptr_t)info->si_addr, near = 1u << 20;
    const bool deep = (number == SIGSEGV || number == SIGBUS) && state.stack_low &&
                      at + near >= state.stack_low && at < state.stack_low + near;
    report(number, deep);
    end_workers();
    out_remove_unfinished();
    end_by(number);
}

#if CRASH_SANITIZED
static void on_death(void) {
    end_workers();
    out_remove_unfinished();
}
#endif

/* A signal that was ignored when the process started stays ignored, as nohup wants it. */
static void install(void) {
    struct sigaction ending = {.sa_handler = on_ending, .sa_flags = SA_ONSTACK};
    endings_set(&ending.sa_mask);
    for (int i = 0; i < ENDINGS; i++) {
        struct sigaction before;
        if (!sigaction(k_endings[i], NULL, &before) && before.sa_handler == SIG_IGN) continue;
        sigaction(k_endings[i], &ending, NULL);
    }
#if CRASH_SANITIZED
    __sanitizer_set_death_callback(on_death);   /* its own report says more than ours would */
    (void)on_fault;
#else
    static const int faults[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS};
    struct sigaction fault = {.sa_sigaction = on_fault, .sa_flags = SA_ONSTACK | SA_SIGINFO | SA_RESETHAND};
    endings_set(&fault.sa_mask);
    for (size_t i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) sigaction(faults[i], &fault, NULL);
#endif
}

/* ---- The thread that compiles ---- */

typedef struct Guarded {
    int (*run)(void *);
    void *arg;
    int result;
} Guarded;

static void *guarded(void *arg) {
    Guarded *g = arg;
#if !CRASH_SANITIZED                 /* it gives every thread such a stack, and unmaps the one it finds at the end */
    static _Alignas(16) char handler_stack[1u << 16];
    const stack_t alternate = {.ss_sp = handler_stack, .ss_size = sizeof(handler_stack)};
    sigaltstack(&alternate, NULL);
#endif
    state.stack_high = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
    state.stack_low = state.stack_high - pthread_get_stacksize_np(pthread_self());
    sigset_t endings;
    endings_set(&endings);
    pthread_sigmask(SIG_UNBLOCK, &endings, NULL);
    g->result = g->run(g->arg);
    return NULL;
}

int crash_guarded(int (*run)(void *), void *arg) {
    Guarded g = {.run = run, .arg = arg};
    install();
    /* Only the thread that compiles gets the signals, so a handler never runs beside it. */
    sigset_t endings, before;
    endings_set(&endings);
    pthread_sigmask(SIG_BLOCK, &endings, &before);
    pthread_attr_t attr;
    pthread_t thread;
    bool started = !pthread_attr_init(&attr) && !pthread_attr_setstacksize(&attr, LIMIT_STACK_BYTES) &&
                   !pthread_create(&thread, &attr, guarded, &g);
    if (started) started = !pthread_join(thread, NULL);
    else g.result = -1;
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    return g.result;
}

void crash_report_to(char *text, size_t size) {
    state.text = size ? text : NULL;
    state.text_size = size;
}

void crash_report_json(bool json) { state.json = json; }
