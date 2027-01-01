/*
 * check.h: the few lines that a unit test needs. A test is a program tests/one/<package>/test_*.c with its own main:
 *
 *     int main(void) {
 *         OneCx *cx = one_test_cx("M");
 *         CHECK(ty_void(cx) != NULL);
 *         CHECK_STR(ty_str(cx, t), "Swift.Int");
 *         one_test_cx_free(cx);
 *         return check_done("types");
 *     }
 *
 * `make one_test` builds it, `one_test unit <package>` runs it. With a main.c in the folder all its .c files are one
 * program instead. Other .c files are not built; a test may include them.
 */
#ifndef RAPIDC_ONE_CHECK_H
#define RAPIDC_ONE_CHECK_H

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static unsigned checks_run, checks_failed;

static inline bool check_that(bool ok, const char *file, int line, const char *what) {
    checks_run++;
    if (!ok && ++checks_failed <= 20) fprintf(stderr, "%s:%d: failed: %s\n", file, line, what);
    return ok;
}
#define CHECK(condition) check_that((condition) ? true : false, __FILE__, __LINE__, #condition)

static inline bool check_text(const char *got, const char *want, const char *file, int line) {
    bool ok = got && want ? !strcmp(got, want) : got == want;
    check_that(ok, file, line, "the texts are equal");
    if (!ok && checks_failed <= 20) fprintf(stderr, "    got  %s\n    want %s\n", got ? got : "NULL", want ? want : "NULL");
    return ok;
}
#define CHECK_STR(got, want) check_text((got), (want), __FILE__, __LINE__)

/* The exit status of main. */
static inline int check_done(const char *name) {
    printf("%s %s: %u checks, %u failed\n", checks_failed || !checks_run ? "FAIL" : "PASS", name, checks_run,
           checks_failed);
    return checks_failed || !checks_run;
}

#endif /* RAPIDC_ONE_CHECK_H */
