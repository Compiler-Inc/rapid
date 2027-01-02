/* sdk_image_build: turns a work directory of extracted SDK files into one SDK image.
 * usage: sdk_image_build [--allow-missing] <work directory> <target> <output> [module ...]
 * --allow-missing: a module that cannot be loaded is left out, with a line in the report. */
#include "../sdk/build_exports.h"

#include <stdlib.h>
#include <time.h>

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static bool wanted(int argc, char **argv, const char *name) {
    for (int i = 4; i < argc; i++)
        if (strcmp(argv[i], name) == 0) return true;
    return argc <= 4;
}

static const char *failed = "start";   /* the phase that returned false */

static bool phase(const char *name, bool ok, double *t) {
    double n = now_ms();
    if (ok) printf("%-10s %8.1f ms\n", name, n - *t);
    else failed = name;
    *t = n;
    return ok;
}

static bool all_known(SdkBuild *b, int argc, char **argv) {
    for (int i = 4; i < argc; i++)
        if (!sdk_build_find_module(b, sv_from_cstr(argv[i])))
            return sdk_build_fail(b, "there is no module %s in modules.tsv", argv[i]);
    return true;
}

static uint32_t left_out, broken;

static void cut_ids(const uint32_t *ids, uint32_t *count, uint32_t end) {
    while (*count && ids[*count - 1] >= end) (*count)--;
}

/* Takes back what a module that failed has added: declarations from `end` on. */
static void take_back(SdkBuild *b, uint32_t end, uint32_t conformances) {
    b->decl_count = end;
    b->conformance_count = conformances;
    for (uint32_t i = 1; i < end; i++) cut_ids(b->decls[i].members, &b->decls[i].member_count, end);
    for (uint32_t m = 1; m < b->module_count; m++) cut_ids(b->modules[m].decls, &b->modules[m].decl_count, end);
}

/* A module that fails is named with its error, and the others are still loaded, so that one run
 * shows all errors. */
static void load_one(SdkBuild *b, SdkModuleId m, uint32_t kind, bool (*one)(SdkBuild *, SdkModuleId)) {
    uint32_t end = b->decl_count, conformances = b->conformance_count;
    const char *name = b->modules[m].info.name;
    if (one(b, m)) return;
    take_back(b, end, conformances);
    const char *why = b->error[0] ? b->error : "no reason given";
    if (b->allow_missing) {
        b->modules[m].info.flags &= ~kind;
        fprintf(stderr, "left out (%s): %s: %s\n", kind == SDK_MOD_SWIFT ? "swift" : "clang", name, why);
        sdk_build_report(b, m, kind == SDK_MOD_SWIFT ? "left out: swift" : "left out: clang", name, why);
        left_out++;
    } else {
        fprintf(stderr, "%s: %s\n", name, why);
        broken++;
    }
    b->error[0] = 0;
}

/* The first module that has a type keeps it, and a program sees rather a framework than a part of one. */
static bool is_part(const SdkBuild *b, SdkModuleId m) {
    const char *path = b->modules[m].info.install_name;
    return path && strstr(path, "/SubFrameworks/") != NULL;
}

static bool load(SdkBuild *b, int argc, char **argv, uint32_t kind, bool (*one)(SdkBuild *, SdkModuleId)) {
    uint32_t before = broken;
    for (int part = 0; part < 2; part++)
        for (uint32_t m = 1; m < b->module_count; m++)
            if ((b->modules[m].info.flags & kind) && is_part(b, m) == part &&
                wanted(argc, argv, b->modules[m].info.name)) load_one(b, m, kind, one);
    return broken == before;
}

static bool build(SdkBuild *b, int argc, char **argv) {
    double t = now_ms();
    if (!phase("modules", sdk_load_modules(b) && all_known(b, argc, argv), &t)) return false;
    bool swift = phase("swift", load(b, argc, argv, SDK_MOD_SWIFT, sdk_load_swift), &t);
    bool clang = phase("clang", load(b, argc, argv, SDK_MOD_CLANG, sdk_load_clang), &t);
    if (!swift || !clang) return sdk_build_fail(b, "%u interfaces or headers could not be loaded, see above", broken);
    if (!phase("generics", sdk_bind_generics(b), &t)) return false;
    if (!phase("resolve", sdk_resolve(b), &t)) return false;
    if (!phase("inherit", sdk_inherit_inits(b), &t)) return false;
    if (!phase("symbols", sdk_bind_symbols(b), &t)) return false;
    if (!phase("exports", sdk_load_exports(b), &t)) return false;
    return phase("write", sdk_image_write(b, argv[3]), &t);
}

int main(int argc, char **argv) {
    bool allow_missing = argc > 1 && strcmp(argv[1], "--allow-missing") == 0;
    if (allow_missing) { argv[1] = argv[0]; argv++; argc--; }
    if (argc < 4) {
        fprintf(stderr, "usage: %s [--allow-missing] <work directory> <target> <output> [module ...]\n", argv[0]);
        return 2;
    }
    size_t n = strlen(argv[3]) + sizeof(".report.tsv");
    char *path = malloc(n);
    if (!path) { perror("sdk_image_build"); return 2; }
    snprintf(path, n, "%s.report.tsv", argv[3]);
    FILE *report = fopen(path, "w");
    free(path);
    if (!report) { perror("report"); return 2; }
    fputs("#module\twhat\tname\twhy\n", report);
    SdkBuild b;
    bool ok = sdk_build_init(&b, argv[1], argv[2], report);
    b.allow_missing = allow_missing;
    ok = ok && build(&b, argc, argv);
    if (ok) printf("%u modules, %u declarations, %u conformances, %u interfaces or headers left out\n",
                   b.module_count - 1, b.decl_count - 1, b.conformance_count, left_out);
    if (fflush(stdout) != 0) { perror("output"); ok = false; }   /* also keeps the reason on a line of its own */
    if (!ok) fprintf(stderr, "sdk_image_build: %s: %s\n", failed, b.error[0] ? b.error : "no reason given");
    sdk_build_free(&b);
    if (fclose(report) != 0) { perror("report"); ok = false; }
    return ok ? 0 : 1;
}
