/*
 * The tests of the inline C functions. Without arguments: cases.m, lowered and run in an interpreter of the IR, does what it
 * does when the C compiler has compiled it. For the headers of an SDK, preprocessed: the commands in reader_test.c
 * (`read`), lower_test.c and stress_test.c.
 */
#include "check.h"
#include "programs.h"

#include <stdlib.h>
#include <unistd.h>

#define CASES "tests/one/P41/cases.m"
#define CLANG "xcrun clang -std=gnu11 -fblocks -fobjc-arc -w -target arm64-apple-macosx14.0 "

static bool shell(const char *folder, const char *command) {
    char all[2048];
    int n = snprintf(all, sizeof all, "D='%s'; %s", folder, command);
    return n > 0 && (size_t)n < sizeof all && system(all) == 0;
}

static bool lower(const char *command, const char *folder, const char *in, const char *second) {
    char paths[2][1024], name[] = "test_all", what[16];
    snprintf(what, sizeof what, "%s", command);
    snprintf(paths[0], sizeof paths[0], "%s/%s", folder, in);
    if (second) snprintf(paths[1], sizeof paths[1], "%s/%s", folder, second);
    char *argv[] = {name, what, paths[0], second ? paths[1] : NULL, NULL};
    return lower_main(second ? 4 : 3, argv) == 0;
}

static int unit(void) {
    char folder[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(folder, sizeof folder, "%s/p41.XXXXXX", tmp ? tmp : "/tmp");
    if (!CHECK(mkdtemp(folder) != NULL)) return check_done("inline C functions");
    bool ready = CHECK(shell(folder, CLANG "-x objective-c -E " CASES " -o $D/cases.i")) &&
                 CHECK(shell(folder, CLANG "-x objective-c -DP41_UNKNOWN_NAME -E " CASES " -o $D/bad.i"));
    if (ready) {
        CHECK(lower("refused", folder, "bad.i", NULL));
        ready = CHECK(lower("gen", folder, "cases.i", "wrap.inc")) &&
                CHECK(shell(folder, "cat $D/cases.i $D/wrap.inc > $D/w.mi && " CLANG "-x objective-c-cpp-output -dynamiclib "
                                    "-Wl,-undefined,dynamic_lookup $D/w.mi -lobjc -o $D/cases.dylib"));
    }
    if (ready) CHECK(lower("run", folder, "cases.i", "cases.dylib"));
    char cases[1024];
    snprintf(cases, sizeof cases, "%s/cases.i", folder);
    if (ready) CHECK(stress_main(cases, 400) == 0);
    CHECK(shell(folder, "rm -f $D/cases.i $D/bad.i $D/wrap.inc $D/w.mi $D/cases.dylib; rmdir $D"));
    return check_done("inline C functions");
}

int main(int argc, char **argv) {
    if (argc < 2) return unit();
    if (argc > 2 && strcmp(argv[1], "stress") == 0) return stress_main(argv[2], argc > 3 ? (uint32_t)atoi(argv[3]) : 20000);
    return strcmp(argv[1], "read") == 0 ? reader_main(argc - 1, argv + 1) : lower_main(argc, argv);
}
