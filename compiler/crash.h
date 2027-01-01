/*
 * crash.h: how the compiler ends before its time. A signal from outside ends its worker processes, removes the files
 * that are not finished, and then ends the process as the signal does. A fault of the compiler itself does the same and
 * says first in which step it was, and with which file.
 */
#ifndef RAPIDC_CRASH_H
#define RAPIDC_CRASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* What the compiler is doing now. Written all the time, read only by a handler, so writing has to cost nothing: the
 * texts have to live until the next one takes their place. */
typedef struct CrashNow {
    const char *volatile file, *volatile stage, *volatile symbol;
    volatile uint32_t line, col;       /* the statement or declaration; 0 if not known */
} CrashNow;
extern CrashNow crash_now;

static inline void crash_file(const char *path) {
    crash_now.file = path;
    crash_now.stage = crash_now.symbol = NULL;
    crash_now.line = crash_now.col = 0;
}
static inline void crash_stage(const char *stage) {
    crash_now.stage = stage;
    crash_now.symbol = NULL;
    crash_now.line = crash_now.col = 0;
}
static inline void crash_at(uint32_t line, uint32_t col) {
    crash_now.line = line;
    crash_now.col = col;
}

/* Calls `run` on a stack of LIMIT_STACK_BYTES (input_limits.h), with the handlers in place, and gives back what it
 * returns. Once per process. */
int crash_guarded(int (*run)(void *), void *arg);

/* From now on a fault writes its text there, for the parent to report, and not to standard error. */
void crash_report_to(char *text, size_t size);
/* A line per error in the form of --diagnostics-format json. */
void crash_report_json(bool json);

/* fork, for a worker that has to end when this process ends. */
pid_t crash_fork_worker(void);
/* Waits for a worker. False with errno set if there is no such process. */
bool crash_wait_worker(pid_t worker, int *status);
/* In a worker: the process it works for is gone, and nobody waits for its files. */
bool crash_is_orphan(void);

#endif
