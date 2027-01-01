/* driver_ask.c: see driver_ask.h. What each system has was asked of the stock compiler 6.4.4, tests/ask_diff.sh asks again. */
#include "driver_ask.h"

#include "../one/one.h"

#include <limits.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

/* A tool takes the version of the language from here. The name in brackets is ours: we are not the stock compiler. */
#define ASK_COMPILER "Swift version 6.4.4 (rapidc)"

/* The first systems that have each runtime. */
static const struct { uint16_t runtime; uint8_t macos[2], ios[2]; } k_runtimes[] = {
    {604, {27, 0}, {27, 0}}, {603, {26, 4}, {26, 4}}, {602, {26, 0}, {26, 0}}, {601, {15, 4}, {18, 4}}, {600, {15, 0}, {18, 0}},
    {510, {14, 4}, {17, 4}}, {509, {14, 0}, {17, 0}}, {508, {13, 3}, {16, 4}}, {507, {13, 0}, {16, 0}}, {506, {12, 3}, {15, 4}},
    {505, {12, 0}, {15, 0}}, {503, {11, 0}, {14, 0}}, {502, {10, 153}, {13, 4}}, {501, {10, 15}, {13, 0}},
};

/* Libraries that give an older system what the language needs, and the last runtime that wants each. */
static const struct { const char *name; uint16_t last; bool programs, not_forced; } k_older[] = {
    {"swiftCompatibility50", 500, false, false}, {"swiftCompatibility51", 501, false, false},
    {"swiftCompatibilityDynamicReplacements", 500, true, false}, {"swiftCompatibilityConcurrency", 503, false, false},
    {"swiftCompatibility56", 506, false, false}, {"swiftCompatibilityPacks", 508, false, true},
};

uint32_t ask_this_mac(void) {
    char text[64] = {0};
    size_t size = sizeof text - 1;
    unsigned v[3] = {0};
    if (sysctlbyname("kern.osproductversion", text, &size, NULL, 0) || sscanf(text, "%u.%u.%u", &v[0], &v[1], &v[2]) < 1) return 0;
    return v[0] << 16 | (v[1] & 0xff) << 8 | (v[2] & 0xff);
}

unsigned ask_runtime(AskSystem system, uint32_t min_os) {
    /* No Mac with this processor has an older system than 11.0, and the stock compiler answers for that one. */
    if (system == ASK_MACOS && min_os < 0x0b0000) min_os = 0x0b0000;
    for (size_t i = 0; i < sizeof k_runtimes / sizeof *k_runtimes; i++) {
        const uint8_t *first = system == ASK_MACOS ? k_runtimes[i].macos : k_runtimes[i].ios;
        if (min_os >> 8 >= ((uint32_t)first[0] << 8 | first[1])) return k_runtimes[i].runtime;
    }
    return 500;
}

/* The triple of this Mac is made here; one that was given stays as it is. */
static void print_triple(FILE *out, const AskTarget *t) {
    if (t->triple) fputs(t->triple, out);
    else fprintf(out, "arm64-apple-macosx%u.%u.%u", t->min_os >> 16, t->min_os >> 8 & 0xff, t->min_os & 0xff);
}

void ask_version(FILE *out) {
    fputs(ASK_COMPILER "\nTarget: ", out);
    print_triple(out, &(AskTarget){.min_os = ask_this_mac()});
    putc('\n', out);
}

static void print_text(FILE *out, const char *s) {
    putc('"', out);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fprintf(out, "\\%c", *s);
        else if ((unsigned char)*s < 0x20) fprintf(out, "\\u%04x", (unsigned)*s);
        else putc(*s, out);
    }
    putc('"', out);
}

/* The folder of the runtime lies beside that of the compiler, as in every toolchain. */
static const char *runtime_folder(Arena *arena) {
    char exe[PATH_MAX], real[PATH_MAX];
    uint32_t size = sizeof exe;
    if (_NSGetExecutablePath(exe, &size) || !realpath(exe, real)) return NULL;
    for (int up = 0; up < 2; up++) {
        char *slash = strrchr(real, '/');
        if (!slash) return NULL;
        *slash = 0;
    }
    return one_printf(arena, "%s/lib/swift", real);
}

const char *ask_target_prefix(void) {
    static const char start[] = "arm64-apple-";
    return start;
}

bool ask_target_info(Arena *arena, FILE *out, const AskTarget *t) {
    const SdkPlatform *platform = sdk_platform(t->system);
    if (!platform) return false;
    const char *start = ask_target_prefix();
    const char *system = t->triple ? sdk_target_system(t->triple) : "macosx", *resources = runtime_folder(arena);
    if ((t->triple && strncmp(t->triple, start, strlen(start))) || !t->min_os || !resources) return false;
    const unsigned runtime = ask_runtime(t->system, t->min_os);
    fputs("{\n  \"compilerVersion\": \"" ASK_COMPILER "\",\n  \"target\": {\n    \"triple\": \"", out);
    print_triple(out, t);
    fprintf(out, "\",\n    \"unversionedTriple\": \"%s%.*s%s\",\n    \"moduleTriple\": \"%s%s\",\n    \"platform\": \"%s\",\n", start,
            (int)strcspn(system, "0123456789"), system, platform->simulator ? "-simulator" : "", start, platform->module,
            platform->folder);
    fprintf(out, "    \"arch\": \"arm64\",\n    \"pointerWidthInBits\": 64,\n    \"pointerWidthInBytes\": 8,\n"
            "    \"swiftRuntimeCompatibilityVersion\": \"%u.%u\",\n    \"compatibilityLibraries\": [", runtime / 100, runtime % 100);
    const char *comma = "";
    for (size_t i = 0; i < sizeof k_older / sizeof *k_older; i++) {
        if (runtime > k_older[i].last) continue;
        fprintf(out, "%s\n      {\n        \"libraryName\": \"%s\",\n        \"filter\": \"%s\"%s\n      }", comma, k_older[i].name,
                k_older[i].programs ? "executable" : "all",
                k_older[i].not_forced ? ",\n        \"forceLoad\": false" : "");
        comma = ",";
    }
    /* The stock compiler says so of every system before 26.0. */
    fprintf(out, "%s],\n    \"openbsdBTCFIEnabled\": false,\n    \"librariesRequireRPath\": %s\n  },\n  \"paths\": {\n", *comma ? "\n    " : " ",
            t->min_os < 0x1a0000 ? "true" : "false");
    if (t->sdk) {
        fputs("    \"sdkPath\": ", out);
        print_text(out, t->sdk);
        fputs(",\n", out);
    }
    const char *own = one_printf(arena, "%s/%s", resources, platform->folder);
    fputs("    \"runtimeLibraryPaths\": [\n      ", out);
    print_text(out, own);
    fputs(",\n      \"/usr/lib/swift\"\n    ],\n    \"runtimeLibraryImportPaths\": [\n      ", out);
    print_text(out, own);
    if (t->sdk) {
        fputs(",\n      ", out);
        print_text(out, one_printf(arena, "%s/usr/lib/swift", t->sdk));
    }
    fputs("\n    ],\n    \"runtimeResourcePath\": ", out);
    print_text(out, resources);
    fputs("\n  }\n}\n", out);
    return true;
}
