// Linked only into a second, untimed executable built from the same object.
// The two calls bracketing the workload start and stop sampling. A separate
// thread signals the benchmark thread, leaving the runtime alarm untouched.
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ucontext.h>
#include <time.h>

static pthread_t worker, subject;
static atomic_bool active;
static volatile sig_atomic_t used;
static _Atomic(uintptr_t) pcs[32768];

static void record(int sig, siginfo_t *info, void *state) {
    (void)sig;
    (void)info;
    // A signal sent just before shutdown may arrive during the join.
    if (!atomic_load_explicit(&active, memory_order_relaxed)) return;
    const ucontext_t *context = state;
    if ((size_t)used < sizeof(pcs) / sizeof(pcs[0])) {
        atomic_store_explicit(&pcs[used++], context->uc_mcontext->__ss.__pc, memory_order_relaxed);
    }
}

static void *poll_subject(void *unused) {
    (void)unused;
    const struct timespec delay = {0, 100000};
    while (atomic_load(&active)) {
        nanosleep(&delay, NULL);
        if (atomic_load(&active)) pthread_kill(subject, SIGPROF);
    }
    return NULL;
}

static void start_sampling(void) {
    struct sigaction action = {.sa_sigaction = record, .sa_flags = SA_SIGINFO | SA_RESTART};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGPROF, &action, NULL) != 0) abort();
    subject = pthread_self();
    atomic_store(&active, 1);
    if (pthread_create(&worker, NULL, poll_subject, NULL) != 0) abort();
}

static void finish_sampling(void) {
    if (pthread_join(worker, NULL) != 0) abort();
    const intptr_t slide = _dyld_get_image_vmaddr_slide(0);
    for (int i = 0; i < used; i++) {
        // Symbol lookup and I/O happen only after the sampler has stopped.
        uintptr_t pc = atomic_load_explicit(&pcs[i], memory_order_relaxed);
        Dl_info image;
        if (dladdr((void *)pc, &image) && image.dli_fbase != _dyld_get_image_header(0)) {
            fprintf(stderr, "external %s\n", image.dli_sname ? image.dli_sname : "[unnamed]");
        } else {
            fprintf(stderr, "pc %lx\n", (unsigned long)(pc - slide));
        }
    }
}

// Only this executable's two clock references bind to the local definition.
int clock_gettime(clockid_t clock, struct timespec *value) {
    int finishing = atomic_exchange(&active, 0);
    uint64_t now = clock_gettime_nsec_np(clock);
    value->tv_sec = now / 1000000000;
    value->tv_nsec = now % 1000000000;
    if (finishing) finish_sampling();
    else start_sampling();
    return 0;
}
