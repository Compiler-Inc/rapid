/* A scheduler that makes trouble, for programs that a Swift compiler made. Loaded with DYLD_INSERT_LIBRARIES by
 * tests/stress.c; the program is not changed. CHAOS=<seed> switches it on, the same seed makes the same choices.
 *
 * It sits on the runtime's own hooks:
 *   the global pool          promises no order: jobs wait in a bag and leave it early, late or in another order
 *   the main actor           runs jobs in the order they came: they are only late
 *   sleeps and deadlines     end a little later, which is always allowed
 * It does not reach executors that the program brings itself.
 *
 * CHAOS_LEAKS=<file>: at the end of the program, what leaks(1) says about it goes there.
 *
 * With nothing to do no thread of it runs, so that the caller can tell a program that hangs from one that is slow.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#define SWIFTCALL __attribute__((swiftcall))
typedef void Job;
typedef SWIFTCALL void (*Give)(Job *);
typedef SWIFTCALL void (*GiveLater)(unsigned long long delay, Job *);
typedef SWIFTCALL void (*GiveAt)(long long s, long long ns, long long ts, long long tns, int clock, Job *);
extern SWIFTCALL void (*swift_task_enqueueGlobal_hook)(Job *, Give);
extern SWIFTCALL void (*swift_task_enqueueMainExecutor_hook)(Job *, Give);
extern SWIFTCALL void (*swift_task_enqueueGlobalWithDelay_hook)(unsigned long long, Job *, GiveLater);
extern SWIFTCALL void (*swift_task_enqueueGlobalWithDeadline_hook)(long long, long long, long long, long long, int, Job *, GiveAt);

typedef struct { Job **items; size_t first, end, cap; } Jobs;      /* items[first ..< end] */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t filled = PTHREAD_COND_INITIALIZER;
static Jobs bag, line;                                             /* the global pool, the main actor */
static Give give_global, give_main;
static uint64_t state;
static enum { ANY_ORDER, NEWEST_FIRST, ALL_LATE, MOSTLY_AT_ONCE, STYLES } style;
static size_t most;
static atomic_long came, left;
/* Naps end when they are used up. A chain of 100,000 jobs would not end otherwise. */
static long nap_budget = 1500000;
enum { FULL = 64, LONGEST_NAP = 4000 };

static uint64_t next_random(void) {
    state ^= state << 13;
    state ^= state >> 7;
    return state ^= state << 17;
}

static void add(Jobs *q, Job *job) {
    if (q->end == q->cap) {
        size_t n = q->end - q->first;
        if (q->first < q->cap / 2 || !q->cap) {
            q->cap = q->cap ? q->cap * 2 : 256;
            Job **more = malloc(q->cap * sizeof *more);
            if (!more) abort();
            for (size_t i = 0; i < n; i++) more[i] = q->items[q->first + i];
            free(q->items);
            q->items = more;
        } else {
            for (size_t i = 0; i < n; i++) q->items[i] = q->items[q->first + i];
        }
        q->first = 0;
        q->end = n;
    }
    q->items[q->end++] = job;
    pthread_cond_signal(&filled);
}

static size_t held(const Jobs *q) { return q->end - q->first; }

static Job *take_from_bag(void) {
    if (!held(&bag)) return NULL;
    size_t at = style == NEWEST_FIRST ? bag.end - 1 : bag.first + next_random() % held(&bag);
    Job *job = bag.items[at];
    bag.items[at] = bag.items[--bag.end];
    return job;
}

static void hand_over(Give give, Job *job) {
    if (!job) return;
    atomic_fetch_add(&left, 1);
    give(job);
}

static SWIFTCALL void on_global(Job *job, Give original) {
    pthread_mutex_lock(&lock);
    atomic_fetch_add(&came, 1);
    give_global = original;
    add(&bag, job);
    if (held(&bag) > most) most = held(&bag);
    Job *now = NULL, *more = NULL;
    if (held(&bag) > FULL) now = take_from_bag();
    if (style == MOSTLY_AT_ONCE ? next_random() % 8 != 0 : style != ALL_LATE && next_random() % 2) more = take_from_bag();
    bool yield = next_random() % 8 == 0;
    pthread_mutex_unlock(&lock);
    hand_over(original, now);
    if (yield) sched_yield();
    hand_over(original, more);
}

static SWIFTCALL void on_main(Job *job, Give original) {
    pthread_mutex_lock(&lock);
    atomic_fetch_add(&came, 1);
    give_main = original;
    add(&line, job);                                               /* always through the line, or it would pass others */
    pthread_mutex_unlock(&lock);
}

static uint64_t some_nanoseconds(void) {
    pthread_mutex_lock(&lock);
    uint64_t n = next_random() % 2 ? 0 : next_random() % 300000;
    pthread_mutex_unlock(&lock);
    return n;
}

static SWIFTCALL void on_delay(unsigned long long delay, Job *job, GiveLater original) {
    uint64_t more = some_nanoseconds();
    original(delay > UINT64_MAX - more ? delay : delay + more, job);
}

static SWIFTCALL void on_deadline(long long s, long long ns, long long ts, long long tns, int clock, Job *job, GiveAt original) {
    long long later = ns + (long long)some_nanoseconds();
    if (later < 1000000000 && ns >= 0) ns = later;
    original(s, ns, ts, tns, clock, job);
}

static void *hand_out(void *unused) {
    pthread_mutex_lock(&lock);
    for (;;) {
        while (!held(&bag) && !held(&line)) pthread_cond_wait(&filled, &lock);
        long nap = nap_budget > 0 && held(&bag) + held(&line) < FULL && next_random() % 4 ? 10L << next_random() % 9 : 0;
        if (nap > LONGEST_NAP) nap = LONGEST_NAP;
        nap_budget -= nap;
        pthread_mutex_unlock(&lock);
        if (nap) usleep((useconds_t)nap);
        pthread_mutex_lock(&lock);
        bool to_main = held(&line) && (!held(&bag) || next_random() % 2);
        Job *job = to_main ? line.items[line.first++] : take_from_bag();
        Give give = to_main ? give_main : give_global;
        pthread_mutex_unlock(&lock);
        hand_over(give, job);
        pthread_mutex_lock(&lock);
    }
    return unused;
}

/* leaks(1) asks the program that is about to end. It cannot start the program, for then this library would not be loaded. */
static void ask_leaks(void) {
    char pid[24];
    snprintf(pid, sizeof pid, "%d", (int)getpid());
    char *argv[] = {"/usr/bin/leaks", "-quiet", pid, NULL}, *none[] = {NULL};
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 1, getenv("CHAOS_LEAKS"), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    pid_t leaks;
    int status;
    if (posix_spawn(&leaks, argv[0], &actions, NULL, argv, none)) return;                  /* the caller misses the file */
    while (waitpid(leaks, &status, 0) < 0 && errno == EINTR) {}
}

/* The caller wants this line: without it the program ran undisturbed. */
static void report(void) {
    fprintf(stderr, "\nchaos: came %ld left %ld most %zu style %d\n", atomic_load(&came), atomic_load(&left), most, (int)style);
}

__attribute__((constructor)) static void start(void) {
    const char *seed = getenv("CHAOS");
    if (!seed) return;
    uint64_t n = strtoull(seed, NULL, 10);
    style = n % STYLES;
    state = n * 0x9E3779B97F4A7C15u + 88172645463325252u;
    if (!state) state = 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, hand_out, NULL) != 0) abort();
    pthread_detach(thread);
    atexit(report);
    if (getenv("CHAOS_LEAKS")) atexit(ask_leaks);
    swift_task_enqueueGlobal_hook = on_global;
    swift_task_enqueueMainExecutor_hook = on_main;
    swift_task_enqueueGlobalWithDelay_hook = on_delay;
    swift_task_enqueueGlobalWithDeadline_hook = on_deadline;
}
