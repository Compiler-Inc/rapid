/*
 * test_ends.c: the compiler ends before its time (crash.h, out_file.h). Each trial is a process of its own that starts
 * files and workers and is then stopped, or faults; looked at is what it leaves behind, what it says and how it ended.
 */
#include "crash.h"
#include "out_file.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const int endings[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGXCPU};
enum { ENDINGS = sizeof(endings) / sizeof(endings[0]) };
static int failures;
static char folder[512];

static void expect(bool ok, const char *what, const char *more) {
    if (ok) return;
    failures++;
    fprintf(stderr, "FAIL %s: %s\n", what, more);
}

static const char *in_folder(const char *name) {
    static char text[4][PATH_MAX];
    static unsigned turn;
    char *to = text[turn++ % 4u];
    snprintf(to, PATH_MAX, "%s/%s", folder, name);
    return to;
}

static uint32_t files_left(void) {
    uint32_t count = 0;
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));) count += e->d_name[0] != '.';
    if (d) closedir(d);
    return count;
}

static void clean(void) {
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));) if (e->d_name[0] != '.') unlink(in_folder(e->d_name));
    if (d) closedir(d);
}

static void read_text(const char *path, char *to, size_t size) {
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? 0 : read(fd, to, size - 1);
    to[n > 0 ? n : 0] = '\0';
    if (fd >= 0) close(fd);
}

/* ---- What a trial does ---- */

typedef struct Shared {
    volatile pid_t workers[3];
    volatile int ready;                /* files that are open */
    char crash[512];
} Shared;
static Shared *shared;

static void start_file(const char *name) {
    OutFile f;
    char why[600];
    if (!out_open(&f, in_folder(name), why, sizeof(why)) || !out_write(&f, "half", 4, why, sizeof(why))) _exit(91);
    __sync_fetch_and_add(&shared->ready, 1);
}

static void sleep_ms(long ms) {
    struct timespec t = {ms / 1000, ms % 1000 * 1000000};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

static int wait_for_signal(void *arg) {
    (void)arg;
    start_file("parent.o");
    for (int i = 0; i < 3; i++) {
        pid_t child = crash_fork_worker();
        if (!child) {
            char name[20];
            snprintf(name, sizeof(name), "worker%d.o", i);
            start_file(name);
            for (;;) sleep_ms(1000);
        }
        shared->workers[i] = child;
    }
    for (int i = 0, status; i < 3; i++) crash_wait_worker(shared->workers[i], &status);
    return 0;
}

static int finish(void *arg) {
    (void)arg;
    OutFile kept, dropped;
    char why[600] = "";
    if (!out_open(&kept, in_folder("new/folders/kept.o"), why, sizeof(why)) || !out_write(&kept, "ab", 2, why, sizeof(why)) ||
        !out_write(&kept, "cd", 2, why, sizeof(why)) || !out_commit(&kept, why, sizeof(why))) return 1;
    if (!out_open(&dropped, in_folder("dropped.o"), why, sizeof(why))) return 2;
    out_drop(&dropped);
    out_remove_unfinished();
    return 7;
}

static int deep(int n, volatile char *above) {
    volatile char here[4096];
    here[0] = above[0];
    return n ? deep(n - 1, here) + here[0] : here[0];
}

static int overflow(void *arg) {
    (void)arg;
    volatile char start[1] = {0};
    crash_file("some/where.swift");
    crash_stage("check");
    crash_at(12, 3);
    start_file("half.o");
    return deep(1 << 30, start);
}

static int fault_in_worker(void *arg) {
    (void)arg;
    int status = 0;
    pid_t child = crash_fork_worker();
    if (!child) {
        crash_report_to(shared->crash, sizeof(shared->crash));
        crash_file("a.swift");
        crash_stage("emit");
        crash_now.symbol = "$s1M1fyyF";
        start_file("half.o");
        abort();
    }
    if (!crash_wait_worker(child, &status)) return 1;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT ? 8 : 2;
}

/* A worker that is killed cannot remove its file, so its parent does, and leaves those of others alone. */
static int killed_worker(void *arg) {
    (void)arg;
    int status = 0;
    pid_t child = crash_fork_worker();
    if (!child) {
        start_file("half.o");
        kill(getpid(), SIGKILL);
    }
    if (!crash_wait_worker(child, &status)) return 1;
    start_file("half.o");
    out_remove_left(in_folder("half.o"), child);
    return files_left() == 1 ? 9 : 3;
}

static int fault_as_json(void *arg) {
    (void)arg;
    crash_report_json(true);
    crash_file("odd\"name.swift");
    crash_stage("lower");
    abort();
}

static int look_for_parent(void *arg) {
    (void)arg;
    pid_t child = crash_fork_worker();
    if (child) {
        while (!shared->ready) sleep_ms(1);
        kill(getpid(), SIGKILL);
    }
    if (crash_is_orphan()) _exit(1);
    shared->ready = 1;
    for (int i = 0; i < 2000 && !crash_is_orphan(); i++) sleep_ms(1);
    if (crash_is_orphan()) shared->ready = 2;
    _exit(0);
}

/* ---- Running one ---- */

static pid_t start(int (*run)(void *), const char *errors) {
    fflush(NULL);
    memset(shared, 0, sizeof(*shared));
    pid_t child = fork();
    if (child) return child;
    /* A runner may ignore some of them, and an ignored one stays ignored. */
    for (size_t i = 0; i < ENDINGS; i++) signal(endings[i], SIG_DFL);
    int fd = open(errors, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    dup2(fd, STDERR_FILENO);
    alarm(60);
    exit(crash_guarded(run, NULL));
}

static bool gone(pid_t pid) {
    for (int i = 0; i < 3000; i++) {
        if (kill(pid, 0) && errno == ESRCH) return true;
        sleep_ms(1);
    }
    return false;
}

static void test_signals(const char *errors) {
    for (size_t i = 0; i < ENDINGS; i++) {
        clean();
        pid_t child = start(wait_for_signal, errors);
        for (int k = 0; k < 20000 && shared->ready < 4; k++) sleep_ms(1);
        expect(files_left() == 4, "before the signal", "the files are not there");
        int status = 0;
        kill(child, endings[i]);
        waitpid(child, &status, 0);
        expect(WIFSIGNALED(status) && WTERMSIG(status) == endings[i], "signal", "the process does not end by it");
        expect(!files_left(), "signal", "a file that is not finished is left");
        for (int w = 0; w < 3; w++) expect(gone(shared->workers[w]), "signal", "a worker runs on");
    }
}

static int status_of(int (*run)(void *), const char *errors) {
    int status = 0;
    clean();
    waitpid(start(run, errors), &status, 0);
    return status;
}

static void test_files(const char *errors) {
    char text[64];
    int status = status_of(finish, errors);
    expect(WIFEXITED(status) && WEXITSTATUS(status) == 7, "files", "the result of the run is lost");
    read_text(in_folder("new/folders/kept.o"), text, sizeof(text));
    expect(!strcmp(text, "abcd"), "files", text);
    unlink(in_folder("new/folders/kept.o"));
    expect(!rmdir(in_folder("new/folders")) && !rmdir(in_folder("new")), "files", "more than the finished file is there");
    expect(!files_left(), "files", "a dropped file is left");
}

static void test_reasons(void) {
    OutFile f;
    char why[600] = "";
    expect(!out_open(&f, folder, why, sizeof(why)) && strstr(why, "Is a directory"), "a folder as output", why);
    int fd = open(in_folder("plain"), O_WRONLY | O_CREAT, 0644);
    close(fd);
    expect(!out_open(&f, in_folder("plain/a.o"), why, sizeof(why)) && strstr(why, "Not a directory"), "a file as folder", why);
    unlink(in_folder("plain"));
    expect(out_open(&f, "/dev/null", why, sizeof(why)) && f.device && out_write(&f, "x", 1, why, sizeof(why)) &&
           out_commit(&f, why, sizeof(why)) && access(f.temporary, F_OK), "/dev/null", why);
    struct stat st;
    expect(!stat("/dev/null", &st) && !S_ISREG(st.st_mode), "/dev/null", "is a file now");
}

static void test_faults(const char *errors) {
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
    (void)errors;
    return;                            /* the sanitizer reports faults itself */
#endif
#endif
    char text[1200];
    int status = status_of(overflow, errors);
    read_text(errors, text, sizeof(text));
    expect(WIFSIGNALED(status), "stack", "does not end by a signal");
    expect(!strncmp(text, "some/where.swift:12:3: error: internal error: the compiler crashed (signal ", 75) &&
           strstr(text, ", no stack left) in stage check\n"), "stack", text);
    expect(!files_left(), "stack", "a file is left");
    status = status_of(fault_in_worker, errors);
    expect(WIFEXITED(status) && WEXITSTATUS(status) == 8, "worker", "the parent does not learn how it ended");
    expect(!strcmp(shared->crash, "internal error: the compiler crashed (signal 6) in stage emit at $s1M1fyyF"), "worker",
           shared->crash);
    expect(!files_left(), "worker", "a file is left");
    status = status_of(fault_as_json, errors);
    read_text(errors, text, sizeof(text));
    expect(!strcmp(text, "{\"file\":\"odd\\\"name.swift\",\"line\":1,\"column\":1,\"severity\":\"error\",\"message\":"
                         "\"internal error: the compiler crashed (signal 6) in stage lower\"}\n"), "json", text);
}

static void test_orphan(const char *errors) {
    const int status = status_of(killed_worker, errors);
    expect(WIFEXITED(status) && WEXITSTATUS(status) == 9, "killed worker", "its file is left, or that of another is gone");
    (void)status_of(look_for_parent, errors);
    for (int i = 0; i < 5000 && shared->ready != 2; i++) sleep_ms(1);
    expect(shared->ready == 2, "orphan", "a worker does not notice that its parent is gone");
}

int main(void) {
    const char *base = getenv("TMPDIR");
    char errors[600];
    snprintf(folder, sizeof(folder), "%s/rapidc-ends-XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(folder)) return 2;
    snprintf(errors, sizeof(errors), "%s.txt", folder);
    shared = mmap(NULL, sizeof(*shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (shared == MAP_FAILED) return 2;
    test_reasons();
    test_files(errors);
    test_signals(errors);
    test_faults(errors);
    test_orphan(errors);
    clean();
    rmdir(folder);
    unlink(errors);
    if (!failures) printf("ends: ok\n");
    return failures != 0;
}
