/* sdk_extract: writes the work directory for sdk_image_build, several modules at a time.
 * usage: sdk_extract <sdk> <target> <toolchain bin> <cache> <out> <jobs> list
 *        sdk_extract <sdk> <target> <toolchain bin> <cache> <out> <jobs> <part> [--allow-missing] <module> ...
 * part: swift, clang, facts, symbols, opaque (after swift). Every module runs in its own process, so that one that
 * fails does not take others with it. Partial results require --allow-missing. */
#include "../sdk/sdk_build.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

typedef bool (*Part)(const SdkExtract *, const char *, char *, size_t);

static int one(const SdkExtract *x, Part part, const char *module) {
    char err[1024] = "";
    if (part(x, module, err, sizeof(err))) return 0;
    fprintf(stderr, "%s: %s\n", module, err[0] ? err : "failed");
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 8) {
        fprintf(stderr, "usage: %s <sdk> <target> <toolchain bin> <cache> <out> <jobs> list|<part> [module ...]\n", argv[0]);
        return 2;
    }
    SdkExtract x = { argv[1], argv[2], argv[3], argv[4], argv[5] };
    long jobs = strtol(argv[6], NULL, 10);
    if (jobs < 1) jobs = 1;
    if (strcmp(argv[7], "list") == 0) {
        char err[1024] = "";
        if (sdk_extract_module_list(&x, err, sizeof(err))) return 0;
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    static const struct { const char *name; Part part; } parts[] = {
        { "swift", sdk_extract_swift }, { "clang", sdk_extract_clang },
        { "facts", sdk_extract_facts }, { "symbols", sdk_extract_symbols },
        { "opaque", sdk_extract_opaque },
    };
    Part part = NULL;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
        if (strcmp(argv[7], parts[i].name) == 0) part = parts[i].part;
    if (!part) { fprintf(stderr, "unknown part '%s'\n", argv[7]); return 2; }
    const bool allow_missing = argc > 8 && !strcmp(argv[8], "--allow-missing");
    const int first = allow_missing ? 9 : 8;
    int next = first, running = 0, failed = 0;
    bool fatal = false;
    while (next < argc || running) {
        if (next < argc && running < jobs) {
            pid_t p = fork();
            if (p == 0) _exit(one(&x, part, argv[next]));
            if (p < 0) { perror("fork"); failed++; fatal = true; }
            else running++;
            next++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) {
            if (errno == EINTR) continue;
            perror("wait");
            return 1;
        }
        running--;
        if (!WIFEXITED(status) || WEXITSTATUS(status) > 1) fatal = true;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) failed++;
    }
    if (failed) fprintf(stderr, "%d of %d modules failed\n", failed, argc - first);
    return fatal || (failed && (!allow_missing || failed == argc - first)) ? 1 : 0;
}
