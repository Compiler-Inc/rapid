/*
 * test_report.c: what tools/one_report.c adds up from a report whose numbers are known, and what it says to lines that
 * are none.
 */
#define main one_report_main
int one_report_main(int argc, char **argv);
#include "../../../tools/one_report.c"
#undef main

#include "check.h"

#include <time.h>
#include <unistd.h>

static char place[] = "/tmp/test_report.XXXXXX";

static const char *write_report(const char *name, const char *text) {
    static char paths[4][256];
    static uint32_t next;
    char *path = paths[next++ % 4];
    snprintf(path, sizeof(paths[0]), "%s/%s", place, name);
    FILE *f = fopen(path, "w");
    if (!f) abort();
    fputs(text, f);
    fclose(f);
    return path;
}

static const Obstacle *find(Obstacles *o, const char *name) {
    static const Obstacle none;
    uint32_t number = 0;
    for (uint32_t i = 1; i <= o->names.count; i++)
        if (!strcmp(o->names.items[i], name)) number = i;
    return number ? &o->items[number] : &none;
}

#define FILE_LINE(n, result, caps) n "\tfile\t" result "\t" caps "\t10\t0\t-\tcheck=5\n"

static void test_numbers(void) {
    const char *path = write_report("a", "-\tmodule\t4\t-\t40\t0\t-\tparse=7 decls=3\n"
        FILE_LINE("0", "refused", "base,enums")
        "0\tcheck\ttodo\tenums\t1\t1\ta.c:1\tone\n"
        "0\tcheck\ttodo\tenums\t2\t1\ta.c:1\tone\n"
        "0\tcheck\ttodo\tenums\t3\t1\ta.c:2\ttwo\n"
        FILE_LINE("1", "refused", "base,enums")
        "1\tcheck\ttodo\tenums\t1\t1\ta.c:1\tone\n"
        "1\tcheck\tbug\tbase\t1\t1\tb.c:9\tbroken\n"
        FILE_LINE("2", "refused", "base,enums")
        "2\tcheck\ttodo\tenums\t1\t1\ta.c:1\tone\n"
        "2\tdecls\tunknown\tbase\t0\t0\tpipe.c:1\t" OTHER_FILE "\n"
        FILE_LINE("3", "written", "base,tuples"));
    Report r = {0};
    CHECK(read_report(&r, path, false));
    CHECK(r.shown_files == 4 && r.modules == 1 && r.lines == 40 && r.waiting == 1);
    const Obstacle *enums = find(&r.by_cap, "enums"), *one = find(&r.by_reason, "check, todo, enums: one");
    CHECK(enums->files == 3 && enums->alone == 2 && enums->places == 5);
    CHECK(one->files == 3 && one->alone == 1 && one->places == 4);
    CHECK(find(&r.by_cap, "base")->alone == 0 && find(&r.by_cap, "base")->files == 1);
    CHECK(r.mistakes.names.count == 1 && r.mistakes.items[1].places == 1);
    free_report(&r);
}

static void test_wrong_lines(void) {
    static const char *const wrong[] = {
        "\n", "0\tfile\trefused\n", "0\tcheck\ttodo\tenums\t1\t1\ta.c:1\tone\n",
        "0\tfile\trefused\tbase\t1\t0\t-\ta=1\tmore\n", "no tabs at all",
    };
    int kept = dup(2);
    if (!freopen("/dev/null", "w", stderr)) abort();
    for (size_t i = 0; i < sizeof(wrong) / sizeof(*wrong); i++) {
        Report r = {0};
        CHECK(!read_report(&r, write_report("w", wrong[i]), false));
        free_report(&r);
    }
    Report r = {0};
    CHECK(!read_report(&r, "/nonexistent/report", false));
    CHECK(read_report(&r, write_report("e", ""), false) && !r.shown_files);
    free_report(&r);
    fflush(stderr);
    dup2(kept, 2);
    close(kept);
}

/* Many files, and many different reasons in one file: twice as much may take about twice as long. */
static double seconds_for(uint32_t reasons) {
    char path[256];
    snprintf(path, sizeof(path), "%s/big", place);
    FILE *f = fopen(path, "w");
    if (!f) abort();
    fputs(FILE_LINE("0", "refused", "base"), f);
    for (uint32_t i = 0; i < reasons; i++) fprintf(f, "0\tcheck\ttodo\tbase\t1\t1\ta.c:1\treason %u\n", i);
    fclose(f);
    clock_t start = clock();
    Report r = {0};
    CHECK(read_report(&r, path, false) && r.by_reason.names.count == reasons);
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    free_report(&r);
    unlink(path);
    return seconds;
}

/* The pairs that a tested file covers are not listed. */
static void test_output(void) {
    char shown[256], text[4096] = "";
    const char *tested = write_report("t", FILE_LINE("0", "written", "base,enums") FILE_LINE("1", "refused", "base,tuples")
                                           "1\tcheck\ttodo\tenums\t1\t1\ta.c:1\tone\n");
    const char *real = write_report("r", FILE_LINE("0", "refused", "base,enums,tuples")
                                         "0\tcheck\tclosed\tenums\t1\t1\ta.c:1\tenums is not open yet\n");
    snprintf(shown, sizeof(shown), "%s/out", place);
    char *args[] = {(char *)(uintptr_t)"one_report", (char *)(uintptr_t)"--not-closed", (char *)(uintptr_t)"--tested",
                    (char *)(uintptr_t)tested, (char *)(uintptr_t)real, NULL};
    fflush(stdout);
    int kept = dup(1);
    if (!freopen(shown, "w", stdout)) abort();
    int status = one_report_main(5, args);
    fflush(stdout);
    dup2(kept, 1);
    close(kept);
    FILE *f = fopen(shown, "r");
    size_t size = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
    text[size] = '\0';
    if (f) fclose(f);
    CHECK(!status && strstr(text, "1 files, 10 lines, 0 modules"));
    CHECK(strstr(text, "3 used together, 2 of them in no tested file") != NULL);
    CHECK(!strstr(text, "obstacles by"));
    unlink(shown);
}

int main(void) {
    if (!mkdtemp(place)) return 1;
    test_numbers();
    test_wrong_lines();
    double once = seconds_for(20000), twice = seconds_for(80000);
    if (!check_that(twice < 12 * once + 0.05, __FILE__, __LINE__, "time grows with the size only")) printf("%f %f\n", once, twice);
    test_output();
    char clean[300];
    snprintf(clean, sizeof(clean), "rm -rf %s", place);
    int left = system(clean);
    CHECK(!left);
    return check_done("report");
}
