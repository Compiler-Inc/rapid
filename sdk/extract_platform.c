/* extract_platform.c: modules that belong to a platform and not to its SDK. The frameworks for tests lie beside the
 * SDKs, in <platform>/Developer. The stock compiler finds them only when -F and -I name their folders, and they come
 * without text stubs: the stubs are made here from the libraries. */
#include "sdk_build.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *cat(Arena *a, const char *x, const char *y, const char *z) {
    const size_t n = strlen(x), m = strlen(y), k = strlen(z);
    char *s = arena_alloc(a, n + m + k + 1, 1);
    memcpy(s, x, n);
    memcpy(s + n, y, m);
    memcpy(s + n + m, z, k + 1);
    return s;
}

/* "<platform>/Developer" of "<platform>/Developer/SDKs/X.sdk"; NULL: the SDK lies somewhere else. */
static const char *developer(Arena *a, const SdkExtract *x) {
    const char *end = NULL;
    for (const char *p = x->sdk; (p = strstr(p, "/SDKs/")); p++) end = p;
    return end ? arena_copy_bytes(a, x->sdk, (size_t)(end - x->sdk)) : NULL;
}

/* 0: the frameworks; 1: modules and libraries outside of frameworks. NULL: there is none. */
const char *sdk_platform_folder(Arena *a, const SdkExtract *x, int which) {
    const char *dir = developer(a, x);
    if (dir) dir = cat(a, dir, which ? "/usr/lib" : "/Library/Frameworks", "");
    return dir && access(dir, R_OK) == 0 ? dir : NULL;
}

bool sdk_platform_has(const SdkExtract *x, const char *module) {
    Arena a;
    arena_init(&a, 1u << 12);
    const char *fw = sdk_platform_folder(&a, x, 0), *lib = sdk_platform_folder(&a, x, 1);
    const bool has = (fw && access(cat(&a, fw, "/", cat(&a, module, ".framework/Modules", "")), R_OK) == 0) ||
                     (lib && access(cat(&a, lib, "/", cat(&a, module, ".swiftmodule", "")), R_OK) == 0);
    arena_free(&a);
    return has;
}

/* A stock tool that is asked about `module`, or about all modules if it is NULL. Behind the SDK in `argv` it gets the
 * folders of the platform, but only for modules that lie there: the others are read as every program reads them. */
FILE *sdk_run_about(const SdkExtract *x, const char *module, char *const argv[], int *pid) {
    if (module && !sdk_platform_has(x, module)) return sdk_run(argv, pid);
    Arena a;
    arena_init(&a, 1u << 12);
    size_t count = 0, n = 0;
    while (argv[count]) count++;
    char **all = ARENA_ALLOC_N(&a, char *, count + 5);
    const char *fw = sdk_platform_folder(&a, x, 0), *lib = sdk_platform_folder(&a, x, 1);
    for (size_t i = 0; i < count; i++) {
        all[n++] = argv[i];
        if (!i || strcmp(argv[i - 1], "-sdk") != 0) continue;
        if (fw) all[n++] = (char *)(uintptr_t)"-F", all[n++] = (char *)(uintptr_t)fw;
        if (lib) all[n++] = (char *)(uintptr_t)"-I", all[n++] = (char *)(uintptr_t)lib;
    }
    all[n] = NULL;
    FILE *f = sdk_run(all, pid);
    arena_free(&a);
    return f;
}

/* ---- Stubs ---- */

/* The library of a framework, or a library outside of one. Private frameworks are only reached through public ones. */
static const char *binary(Arena *a, const SdkExtract *x, const char *name, bool framework) {
    const char *lib = sdk_platform_folder(a, x, 1), *dir = developer(a, x);
    if (!framework) return lib ? cat(a, lib, "/lib", cat(a, name, ".dylib", "")) : NULL;
    static const char *const folders[] = { "/Library/Frameworks/", "/Library/PrivateFrameworks/" };
    for (int i = 0; dir && i < 2; i++) {
        const char *path = cat(a, dir, folders[i], cat(a, name, ".framework/", name));
        if (access(path, R_OK) == 0) return path;
    }
    return NULL;
}

/* A stub of the library with this name, made once. NULL: the platform has no such library, or no stub can be made. */
const char *sdk_platform_stub(Arena *a, const SdkExtract *x, const char *name, bool framework) {
    const char *from = binary(a, x, name, framework);
    if (!from || access(from, R_OK) != 0) return NULL;
    const char *made = cat(a, cat(a, x->out, "/", name), framework ? ".framework" : ".library", ".tbd");
    if (access(made, R_OK) == 0) return made;
    char part[32];
    snprintf(part, sizeof(part), ".%d", (int)getpid());                 /* several processes can want the same one */
    const char *tmp = cat(a, made, part, "");
    char *argv[] = { (char *)(uintptr_t)cat(a, x->toolchain_bin, "/tapi", ""), "stubify", "-o", (char *)(uintptr_t)tmp,
                     (char *)(uintptr_t)from, NULL };
    int pid;
    FILE *f = sdk_run(argv, &pid);
    if (!f) return NULL;
    char text[512];
    while (fread(text, 1, sizeof(text), f) == sizeof(text)) {}
    if (sdk_run_end(f, pid) && rename(tmp, made) == 0) return made;
    unlink(tmp);
    return NULL;
}

/* The stub of a library that another one passes on: "@rpath/X.framework/Versions/A/X", "@rpath/libX.dylib". */
const char *sdk_platform_stub_at(Arena *a, const SdkExtract *x, StrView install) {
    static const char start[] = "@rpath/";
    if (!sv_starts_with_cstr(install, start)) return NULL;
    const char *path = arena_copy_bytes(a, install.ptr + sizeof(start) - 1, install.len - (sizeof(start) - 1));
    const char *end = strstr(path, ".framework/");
    if (end) return sdk_platform_stub(a, x, arena_copy_bytes(a, path, (size_t)(end - path)), true);
    const size_t n = strlen(path);
    if (strchr(path, '/') || strncmp(path, "lib", 3) != 0 || n <= 9 || strcmp(path + n - 6, ".dylib") != 0) return NULL;
    return sdk_platform_stub(a, x, arena_copy_bytes(a, path + 3, n - 9), false);
}
