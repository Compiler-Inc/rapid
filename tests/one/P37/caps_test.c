/*
 * caps_test.c: while a capability is closed, its file in caps/ is refused for that one and for no other. Where
 * one_caps.def says OPEN, nobody can close it from outside, and only the second question is asked.
 *
 *   caps_test <compiler> <caps folder> <empty folder> [<SDK image>]
 *
 * Each file is compiled with every capability open but its own, and then with all of them open: then nothing may be
 * called closed any more. As long as stages in front of the scan are missing, the first question has no answer; such
 * files are counted as `open question`, not as passed. `optimize` is an option, so its file is the one of `base`, with -O.
 */
#include "one.h"

#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static const char *const names[ONE_CAP_COUNT] = {
#define ONE_CAP(id, name, state) name,
#include "one_caps.def"
#undef ONE_CAP
};

static const bool always_open[ONE_CAP_COUNT] = {
#define OPEN true
#define CLOSED false
#define ONE_CAP(id, name, state) state,
#include "one_caps.def"
#undef ONE_CAP
#undef CLOSED
#undef OPEN
};

typedef struct Closed {
    int own, other;                    /* refusals as closed: for the file's own capability, for another one */
    bool stopped;                      /* some stage refused for another reason */
    bool reported;
    char first[256];
} Closed;

static bool compile(const char *compiler, const char *file, const char *open, const char *report, const char *object,
                    const char *image, const char *level) {
    char open_flag[2048], report_flag[1100];
    snprintf(open_flag, sizeof(open_flag), "--one-open=%s", open);
    snprintf(report_flag, sizeof(report_flag), "--one-report=%s", report);
    const char *args[] = {compiler, "--one=only", open_flag, report_flag, "-parse-as-library", "-module-name", "M", level, "-c",
                          file, "-o", object, image ? "--sdk-image" : NULL, image, NULL};
    posix_spawn_file_actions_t quiet;
    posix_spawn_file_actions_init(&quiet);
    posix_spawn_file_actions_addopen(&quiet, 1, "/dev/null", 1, 0);
    posix_spawn_file_actions_addopen(&quiet, 2, "/dev/null", 1, 0);
    pid_t child;
    int status = -1;
    int error = posix_spawn(&child, compiler, &quiet, NULL, (char *const *)(uintptr_t)args, environ);
    posix_spawn_file_actions_destroy(&quiet);
    return !error && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static Closed read_report(const char *report, const char *own) {
    Closed c = {0};
    FILE *f = fopen(report, "r");
    char line[4096];
    while (f && fgets(line, sizeof(line), f)) {
        char *field[8] = {0}, *rest = line;
        for (int i = 0; i < 8; i++) field[i] = strsep(&rest, "\t");
        if (!field[7] || !strcmp(field[1], "module")) continue;
        c.reported = true;
        if (!strcmp(field[1], "file")) continue;
        if (!c.first[0]) snprintf(c.first, sizeof(c.first), "%s, %s, %s", field[1], field[2], field[3]);
        if (strcmp(field[2], "closed")) c.stopped = true;
        else if (!strcmp(field[3], own)) c.own++;
        else c.other++;
    }
    if (f) fclose(f);
    return c;
}

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5) return 2;
    const char *image = argv[4];       /* NULL without one */
    int passed = 0, failed = 0, unanswered = 0, opened = 0;
    char report[1024], object[1024], file[1024], open[2048];
    snprintf(report, sizeof(report), "%s/report", argv[3]);
    snprintf(object, sizeof(object), "%s/caps.o", argv[3]);
    for (int c = 0; c < ONE_CAP_COUNT; c++) {
        size_t used = 0;
        for (int other = 0; other < ONE_CAP_COUNT; other++)
            if (other != c) used += (size_t)snprintf(open + used, sizeof(open) - used, "%s%s", used ? "," : "", names[other]);
        const bool option = c == ONE_CAP_OPTIMIZE;
        const char *level = option ? "-O" : "-Onone";
        snprintf(file, sizeof(file), "%s/%s.swift", argv[2], names[option ? ONE_CAP_BASE : c]);
        unlink(report);
        unlink(object);
        bool written = compile(argv[1], file, open, report, object, image, level);
        Closed shut = read_report(report, names[c]);
        unlink(report);
        (void)compile(argv[1], file, "all", report, object, image, level);
        Closed all = read_report(report, names[c]);
        if (always_open[c]) {
            const char *fault = !all.reported ? "no report" : all.own || all.other ? "closed although open" : NULL;
            if (fault) printf("FAIL %s: %s (%s)\n", names[c], fault, all.first);
            failed += fault != NULL;
            opened += !fault;
            continue;
        }
        const char *wrong = !shut.reported || !all.reported ? "no report" : written ? "written although closed"
                          : shut.other ? "closed for another capability" : all.own || all.other ? "closed although open"
                          : !shut.own && !shut.stopped ? "refused without a reason" : NULL;
        if (wrong) printf("FAIL %s: %s (%s)\n", names[c], wrong, shut.first);
        failed += wrong != NULL;
        if (!wrong && shut.own) passed++;
        if (!wrong && !shut.own) {
            unanswered++;
            printf("open %s: %s\n", names[c], shut.first);
        }
    }
    unlink(report);
    unlink(object);
    printf("caps_test: %d refused for exactly their own, %d open, %d failed, %d open question\n", passed, opened, failed, unanswered);
    return failed != 0;
}
