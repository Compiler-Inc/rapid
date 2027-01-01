/* driver_diff.c: every line of compiler/driver_options.def against the stock compiler.
 *
 *   clang -std=c11 -O1 -Icompiler tests/driver_diff.c compiler/driver_options.c -o driver_diff
 *   driver_diff <our compiler> [<jobs>]
 *
 * For the driver and for the frontend (-Xfrontend) it asks both compilers:
 *   form     the option as the last word: stock misses a value exactly where the line says that it has one
 *   REFUSE   ours ends with 1, names the option and writes nothing
 *   IDLE     stock's object is the same with it and without it, and ours too
 *   TAKE     ours does not call it unknown
 * One line is printed for each that differs, then the counts. The exit status is 1 if any differs. */
#define _DARWIN_C_SOURCE
#include "driver_options.h"

#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static char ours[PATH_MAX], stock[PATH_MAX], said[1 << 14];
static const char *sdk;
typedef struct { unsigned asked, forms, refused, idle, taken, wrong; } Counts;

static int run(const char *const *argv) {
    posix_spawn_file_actions_t io;
    posix_spawn_file_actions_init(&io);
    posix_spawn_file_actions_addopen(&io, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&io, 1, "said", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&io, 1, 2);
    pid_t pid;
    int status = -1;
    if (posix_spawn(&pid, argv[0], &io, NULL, (char *const *)(uintptr_t)argv, environ)) exit(3);
    posix_spawn_file_actions_destroy(&io);
    waitpid(pid, &status, 0);
    FILE *f = fopen("said", "rb");
    size_t n = f ? fread(said, 1, sizeof said - 1, f) : 0;
    said[n] = 0;
    if (f) fclose(f);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* A hash of the object, 0 if there is none. */
static unsigned long long object(void) {
    unsigned long long h = 14695981039346656037ull;
    FILE *f = fopen("p.o", "rb");
    if (!f) return 0;
    for (int c; (c = getc(f)) != EOF;) h = (h ^ (unsigned)c) * 1099511628211ull;
    fclose(f);
    unlink("p.o");
    return h;
}

/* What a line gets as its values; a number where one is wanted. */
static const char *value_of(const OptionRow *r) {
    if (strstr(r->name, "path") || strstr(r->name, "file") || strstr(r->name, "dir")) return "/tmp/none";
    return "1";
}

static int compile(const char *compiler, const OptionRow *r, bool frontend) {
    static char joined[PATH_MAX];
    const char *argv[24], **a = argv;
    *a++ = compiler;
    if (compiler == stock) *a++ = "-sdk", *a++ = sdk;
    *a++ = "-target", *a++ = "arm64-apple-macosx14.0";
    *a++ = "-parse-as-library", *a++ = "-module-name", *a++ = "P";
    if (r) {
        snprintf(joined, sizeof joined, "%s%s", r->name, r->form == OPTION_JOINED ? value_of(r) : "");
        if (frontend) *a++ = "-Xfrontend";
        *a++ = joined;
        const int values = r->form == OPTION_PAIR ? 2 : r->form == OPTION_SEPARATE || r->form == OPTION_EITHER;
        for (int i = 0; i < values; i++) {
            if (frontend) *a++ = "-Xfrontend";
            *a++ = value_of(r);
        }
    }
    *a++ = "-c", *a++ = "p.swift", *a = NULL;
    return run(argv);
}

static void differs(Counts *n, const OptionRow *r, bool frontend, const char *what) {
    char line[1024];
    snprintf(line, sizeof line, "%s %s: %s: %.300s", frontend ? "frontend" : "driver", r->name, what, said);
    for (char *p = line; *p; p++) if (*p == '\n') *p = ' ';
    puts(line);
    n->wrong++;
}

/* Of the driver: a flag that ends the run by itself, or that waits for input. */
static bool asks(const OptionRow *r) {
    static const char *const k_asks[] = {"-repl", "-deprecated-integrated-repl", "-interpret", "-e", "-frontend"};
    for (size_t i = 0; i < sizeof k_asks / sizeof *k_asks; i++) if (!strcmp(r->name, k_asks[i])) return true;
    return false;
}

static void check(Counts *n, const OptionRow *r, bool frontend, const unsigned long long plain[2]) {
    n->asked++;
    if (r->form != OPTION_JOINED && !asks(r)) {
        const char *last[] = {stock, frontend ? "-Xfrontend" : r->name, frontend ? r->name : NULL, NULL};
        const char *typed[] = {stock, "-frontend", r->name, NULL};
        (void)run(frontend ? typed : last);
        const bool wants = strstr(said, "missing argument value for") != NULL;
        n->forms++;
        if (strstr(said, "unknown argument: ")) differs(n, r, frontend, "stock does not know it");
        else if (wants != (r->form != OPTION_FLAG)) differs(n, r, frontend, "the form is another one");
    }
    const int status = compile(ours, r, frontend);
    const unsigned long long made = object();
    if (r->action == OPTION_REFUSE) {
        n->refused++;
        char text[512];
        snprintf(text, sizeof text, "option '%s' is not supported yet", r->name);
        if (status != 1 || made || !strstr(said, text)) differs(n, r, frontend, "not refused by name");
    } else if (r->action == OPTION_IDLE) {
        n->idle++;
        if (status || made != plain[0]) differs(n, r, frontend, "ours changes");
        if (!strcmp(r->name, "-validate-clang-modules-once")) return; /* stock wants another option beside it */
        if (compile(stock, r, frontend) || object() != plain[1]) differs(n, r, frontend, "stock changes");
    } else {
        n->taken++;
        if (strstr(said, "unknown argument") || strstr(said, "driver_take")) differs(n, r, frontend, "taken and not known");
    }
}

int main(int argc, char **argv) {
    static char root[] = "/tmp/rapidc-driver-diff.XXXXXX", sdk_path[PATH_MAX];
    if (argc < 2 || !realpath(argv[1], ours) || !mkdtemp(root) || chdir(root)) return puts("driver_diff <compiler> [<jobs>]"), 2;
    if (run((const char *[]){"/usr/bin/xcrun", "--find", "swiftc", NULL})) return puts("no stock compiler"), 2;
    snprintf(stock, sizeof stock, "%.*s", (int)strcspn(said, "\n"), said);
    if (run((const char *[]){"/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path", NULL})) return 2;
    snprintf(sdk_path, sizeof sdk_path, "%.*s", (int)strcspn(said, "\n"), said);
    sdk = sdk_path;
    const int jobs = argc > 2 ? atoi(argv[2]) : 4;
    Counts *counts = mmap(NULL, sizeof(Counts) * (size_t)jobs, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0), all = {0};
    size_t rows;
    const OptionRow *row = option_rows(&rows);
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int job = 0; job < jobs; job++) {
        if (fork()) continue;
        char folder[32];
        snprintf(folder, sizeof folder, "%d", job);
        if (mkdir(folder, 0755) || chdir(folder)) _exit(3);
        FILE *f = fopen("p.swift", "w");
        if (!f || fputs("public func f(_ n: Int) -> Int { return n + 1 }\npublic func g() -> Int { return f(41) }\n", f) < 0 ||
            fclose(f)) _exit(3);
        unsigned long long plain[2];
        if (compile(ours, NULL, false) || !(plain[0] = object()) || compile(stock, NULL, false) || !(plain[1] = object()))
            printf("the plain program: %s\n", said), counts[job].wrong++, _exit(1);
        for (size_t i = (size_t)job; i < rows; i += (size_t)jobs) {
            if (row[i].where & OPTION_DRIVER) check(&counts[job], &row[i], false, plain);
            if (row[i].where & OPTION_FRONTEND) check(&counts[job], &row[i], true, plain);
        }
        _exit(0);
    }
    for (int status; wait(&status) > 0;) if (status) all.wrong++;
    for (int job = 0; job < jobs; job++) {
        all.asked += counts[job].asked; all.forms += counts[job].forms; all.refused += counts[job].refused;
        all.idle += counts[job].idle; all.taken += counts[job].taken; all.wrong += counts[job].wrong;
    }
    printf("DRIVER options=%u forms=%u taken=%u idle=%u refused=%u wrong=%u\n", all.asked, all.forms, all.taken, all.idle,
           all.refused, all.wrong);
    char command[PATH_MAX];
    snprintf(command, sizeof command, "rm -rf %s", root);
    return system(command) || all.wrong;
}
