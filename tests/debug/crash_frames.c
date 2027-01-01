/*
 * crash_frames.c: linked into a program that crashes. The handler prints the frames of the program's own image, one
 * address per line, as a crash log has them: that of the instruction that stopped, then the ones the calls return to.
 * It follows the unwind tables, so a function without a frame of its own hides nobody, and wrong tables are seen.
 */
#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <unwind.h>

typedef struct Walk { uintptr_t base; bool seen, below; unsigned count; } Walk;

static _Unwind_Reason_Code step(struct _Unwind_Context *context, void *data) {
    Walk *w = data;
    uintptr_t pc = _Unwind_GetIP(context);
    Dl_info at;
    const bool known = dladdr((const void *)pc, &at) != 0, first = w->below;
    w->count++;
    w->below = !w->seen && known && at.dli_sname && !strcmp(at.dli_sname, "_sigtramp");   /* above it is the handler */
    w->seen |= first;
    /* The call stands in front of the address that it returns to. */
    if (w->seen && known && (uintptr_t)at.dli_fbase == w->base)
        fprintf(stderr, "FRAME 0x%lx\n", 0x100000000ul + (pc - (first ? 0 : 1) - w->base));
    return _URC_NO_REASON;
}

static void frames(int number, siginfo_t *info, void *context) {
    (void)info, (void)context;
    Dl_info self;
    dladdr((const void *)(uintptr_t)frames, &self);
    Walk w = {.base = (uintptr_t)self.dli_fbase};
    _Unwind_Backtrace(step, &w);
    if (!w.seen) fprintf(stderr, "NO FRAMES: the walk ended after %u\n", w.count);
    _exit(128 + number);
}

__attribute__((constructor)) static void begin(void) {
    struct sigaction a = {.sa_sigaction = frames, .sa_flags = SA_SIGINFO};
    const int all[] = {SIGTRAP, SIGILL, SIGABRT, SIGSEGV, SIGBUS};
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) sigaction(all[i], &a, NULL);
}
