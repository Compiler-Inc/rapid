/* Stands between the program and swift_task_create: writes down what a probe passes, then goes on to the runtime or, in
 * a dry run, takes the place of it. Counts the calls for continuations, some of which the runtime does not tell apart. A record for an owned executor that is nil counts as none (em_builtin_task.c). */
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct Made { void *task, *context; } Made;
typedef struct Option { uintptr_t kind; const struct Option *next; uintptr_t payload[2]; } Option;
typedef Made Create(uintptr_t flags, const Option *options, const void *type, const void *function, void *context);
extern void swift_unknownObjectRelease(uintptr_t object);

static _Thread_local char text[1024];
static _Thread_local int state;            /* 0 pass on, 1 write down, 2 and do not pass on */
static struct { uintptr_t bits; char name[24]; } names[64];
static unsigned name_count;

void record_name(uintptr_t bits, const char *name) {
    for (unsigned i = 0; i < name_count; ++i)
        if (names[i].bits == bits) return;
    names[name_count].bits = bits;
    snprintf(names[name_count++].name, sizeof(names[0].name), "%s", name);
}
void record_forget(void) { name_count = 0; }
void record_start(int how) { state = how; text[0] = 0; }
const char *record_text(void) { return text; }

static void put(uintptr_t bits) {
    size_t n = strlen(text);
    for (unsigned i = 0; i < name_count; ++i) {
        if (names[i].bits != bits) continue;
        snprintf(text + n, sizeof(text) - n, " %s", names[i].name);
        return;
    }
    snprintf(text + n, sizeof(text) - n, bits < 0x100000 ? " %lx" : " ?", (unsigned long)bits);
}

static void *library(const char *name) {
    return dlsym(dlopen("/usr/lib/swift/libswift_Concurrency.dylib", RTLD_LAZY), name);
}

Made swift_task_create(uintptr_t flags, const Option *options, const void *type, const void *function, void *context) {
    static Create *real;
    if (!real) real = (Create *)library("swift_task_create");
    int how = state;
    state = 0;
    if (!how) return real(flags, options, type, function, context);
    put(flags);
    for (const Option *o = options; o; o = o->next) {
        if (o->kind == 6 && !o->payload[0]) continue;
        size_t n = strlen(text);
        snprintf(text + n, sizeof(text) - n, " [%lu", (unsigned long)o->kind);
        put(o->payload[0]);
        if (o->kind != 1 && o->kind != 7) put(o->payload[1]);
        strcat(text, "]");
        if ((uintptr_t)o & 7) strcat(text, " unaligned");
    }
    put((uintptr_t)type);
    put((uintptr_t)function);
    put((uintptr_t)context);
    if (how == 1) return real(flags, options, type, function, context);
    for (const Option *o = options; o; o = o->next)
        if (o->kind == 6 && o->payload[0]) swift_unknownObjectRelease(o->payload[0]);
    return (Made){context, (void *)0x1234};           /* the closure is ours now, and goes on as the task */
}

static atomic_long calls[5];
long record_calls(int which) { return calls[which]; }

void *swift_continuation_init(void *context, uintptr_t flags) {
    ++calls[flags < 2 ? flags : 2];
    return ((void *(*)(void *, uintptr_t))library("swift_continuation_init"))(context, flags);
}
void swift_continuation_resume(void *task) {
    ++calls[3];
    ((void (*)(void *))library("swift_continuation_resume"))(task);
}
void swift_continuation_throwingResume(void *task) {
    ++calls[4];
    ((void (*)(void *))library("swift_continuation_throwingResume"))(task);
}
