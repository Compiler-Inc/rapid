/*
 * rapid_cli.c — Unified C23 CLI entrypoint for the rapid toolchain (1.0.0).
 *
 * Subcommands:
 *   rapid compile ...        Compile Swift sources (also default for direct flags)
 *   rapid build ...          Build packages, projects, or build graphs
 *   rapid link ...           Link arm64 Mach-O images, ad-hoc sign, or emit dSYM
 *   rapid sdk init ...       Extract and build SDK image into ~/.cache/rapid/
 *   rapid --version          Print "rapid 1.0.0"
 */
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L

#include "dsym_emit.h"
#include "rapidc_build.h"
#include "../compiler/driver_ask.h"
#include "../sdk/sdk_image_format.h"
#include "../sdk/target.h"

#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define RAPID_VERSION "1.0.0"

extern int rapid_driver_main(int argc, char **argv);
extern int rapid_ld_main(int argc, char **argv);
extern int rapid_sdk_extract_main(int argc, char **argv);
extern int rapid_sdk_image_build_main(int argc, char **argv);

static void rapid_usage(FILE *out) {
    fputs("rapid " RAPID_VERSION " — Unified Swift compiler, build driver, linker, and SDK manager\n"
          "\n"
          "Usage:\n"
          "  rapid compile [options] [sources ...]   Compile Swift sources (or pass flags directly)\n"
          "  rapid build [options]                   Build packages, projects, or build graphs\n"
          "  rapid link [options] [inputs ...]       Link arm64 Mach-O binaries, sign, or emit dSYM\n"
          "  rapid sdk init [options]                Extract and build SDK image into ~/.cache/rapid/\n"
          "  rapid --version                         Print version (" RAPID_VERSION ")\n",
          out);
}

static void sdk_init_usage(FILE *out) {
    fprintf(out,
            "Usage: rapid sdk init [options]\n"
            "\n"
            "Extract SDK declarations and build a binary SDK image in ~/.cache/rapid/\n"
            "(or $XDG_CACHE_HOME/rapid/).\n"
            "\n"
            "Options:\n"
            "  --cache-dir <dir>       Cache root (default: ~/.cache/rapid)\n"
            "  --sdk-image <path>      Output SDK image path override\n"
            "  --sdk-table <path>      Output SDK table path override\n"
            "  --platform <p>          ios-simulator | ios | macos | tvos | tvos-simulator (default: ios-simulator)\n"
            "  --target <triple>       Explicit target triple (e.g. arm64-apple-ios26.0-simulator)\n"
            "  --sdk <path>            SDK root directory override (default: xcrun lookup)\n"
            "  --work-dir <dir>        Use pre-extracted work directory (skip extraction)\n"
            "  -j N | --jobs N         Parallel extraction workers (default: 2)\n"
            "  --allow-missing         Report and skip modules that fail extraction or loading\n"
            "  --dry-run               Print resolved paths and steps without executing\n"
            "  -h | --help             Show this help\n"
            "\n"
            "Default image name: sdk-<ios|iphoneos|macos|tvos|appletvos>-format%u.img\n",
            (unsigned)SDK_IMG_VERSION);
}

static bool mkdir_p(const char *path) {
    char buf[PATH_MAX];
    size_t len = strlen(path);
    if (!len || len >= sizeof(buf)) return false;
    memcpy(buf, path, len + 1);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    return mkdir(buf, 0755) == 0 || errno == EEXIST;
}

static bool run_submain(int (*fn)(int, char **), int argc, char **argv) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) _exit(fn(argc, argv));
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool read_tool_line(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return false;
    bool ok = fgets(out, (int)cap, fp) != NULL;
    int rc = pclose(fp);
    if (!ok || rc != 0) return false;
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    return n > 0;
}

typedef struct {
    char **items;
    size_t count, cap;
} ModList;

static bool mod_push(ModList *l, const char *name) {
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 64;
        char **ni = realloc(l->items, ncap * sizeof(*ni));
        if (!ni) return false;
        l->items = ni;
        l->cap = ncap;
    }
    char *copy = strdup(name);
    if (!copy) return false;
    l->items[l->count++] = copy;
    return true;
}

static void mod_free(ModList *l) {
    for (size_t i = 0; i < l->count; ++i) free(l->items[i]);
    free(l->items);
    *l = (ModList){0};
}

static bool run_extract_part(const char *sdk, const char *target, const char *tc_bin,
                             const char *cache_dir, const char *work_dir, const char *jobs,
                             const char *part, const ModList *mods, bool allow_missing) {
    if (!mods->count) return true;
    int first = allow_missing ? 9 : 8;
    int argc = first + (int)mods->count;
    char **argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (!argv) return false;
    argv[0] = (char *)"rapid-sdk-extract";
    argv[1] = (char *)sdk;
    argv[2] = (char *)target;
    argv[3] = (char *)tc_bin;
    argv[4] = (char *)cache_dir;
    argv[5] = (char *)work_dir;
    argv[6] = (char *)jobs;
    argv[7] = (char *)part;
    if (allow_missing) argv[8] = (char *)"--allow-missing";
    for (size_t i = 0; i < mods->count; ++i) argv[first + i] = mods->items[i];
    bool ok = run_submain(rapid_sdk_extract_main, argc, argv);
    free(argv);
    return ok;
}

static int run_sdk_init(int argc, char **argv) {
    const char *cache_opt = NULL, *image_opt = NULL, *table_opt = NULL;
    const char *platform = "ios-simulator", *target_opt = NULL;
    const char *sdk_opt = NULL, *work_opt = NULL;
    unsigned jobs = 2;
    bool allow_missing = false, dry_run = false;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            sdk_init_usage(stdout);
            return 0;
        } else if (!strcmp(a, "--allow-missing")) {
            allow_missing = true;
        } else if (!strcmp(a, "--dry-run")) {
            dry_run = true;
        } else if (!strcmp(a, "-j") || !strcmp(a, "--jobs")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --jobs\n", stderr); return 2; }
            long v = strtol(argv[i], NULL, 10);
            if (v < 1 || v > 32) { fputs("rapid sdk init: --jobs must be 1..32\n", stderr); return 2; }
            jobs = (unsigned)v;
        } else if (!strncmp(a, "-j", 2) && a[2]) {
            long v = strtol(a + 2, NULL, 10);
            if (v < 1 || v > 32) { fputs("rapid sdk init: --jobs must be 1..32\n", stderr); return 2; }
            jobs = (unsigned)v;
        } else if (!strcmp(a, "--cache-dir")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --cache-dir\n", stderr); return 2; }
            cache_opt = argv[i];
        } else if (!strcmp(a, "--sdk-image")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --sdk-image\n", stderr); return 2; }
            image_opt = argv[i];
        } else if (!strcmp(a, "--sdk-table")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --sdk-table\n", stderr); return 2; }
            table_opt = argv[i];
        } else if (!strcmp(a, "--platform")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --platform\n", stderr); return 2; }
            platform = argv[i];
        } else if (!strcmp(a, "--target")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --target\n", stderr); return 2; }
            target_opt = argv[i];
        } else if (!strcmp(a, "--sdk")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --sdk\n", stderr); return 2; }
            sdk_opt = argv[i];
        } else if (!strcmp(a, "--work-dir")) {
            if (++i >= argc) { fputs("rapid sdk init: missing value for --work-dir\n", stderr); return 2; }
            work_opt = argv[i];
        } else {
            fprintf(stderr, "rapid sdk init: unknown option '%s'\n", a);
            sdk_init_usage(stderr);
            return 2;
        }
    }

    const SdkPlatform *p = sdk_platform_named(platform);
    if (!p) {
        fprintf(stderr, "rapid sdk init: unknown platform '%s' (expected ios-simulator, ios, macos, tvos or tvos-simulator)\n", platform);
        return 2;
    }
    const char *plat_tag = p->tag, *xcrun_sdk = p->folder;

    char cache_dir[PATH_MAX];
    if (cache_opt && *cache_opt) {
        if (snprintf(cache_dir, sizeof(cache_dir), "%s", cache_opt) >= (int)sizeof(cache_dir)) return 2;
    } else {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        int n = 0;
        if (xdg && *xdg) n = snprintf(cache_dir, sizeof(cache_dir), "%s/rapid", xdg);
        else if (home && *home) n = snprintf(cache_dir, sizeof(cache_dir), "%s/.cache/rapid", home);
        else {
            fputs("rapid sdk init: neither XDG_CACHE_HOME nor HOME is set (pass --cache-dir)\n", stderr);
            return 2;
        }
        if (n <= 0 || (size_t)n >= sizeof(cache_dir)) return 2;
    }

    char image_path[PATH_MAX], table_path[PATH_MAX];
    if (image_opt && *image_opt) {
        if (snprintf(image_path, sizeof(image_path), "%s", image_opt) >= (int)sizeof(image_path)) return 2;
    } else if (snprintf(image_path, sizeof(image_path), "%s/sdk-%s-format%u.img",
                        cache_dir, plat_tag, (unsigned)SDK_IMG_VERSION) >= (int)sizeof(image_path)) {
        return 2;
    }
    if (table_opt && *table_opt) {
        if (snprintf(table_path, sizeof(table_path), "%s", table_opt) >= (int)sizeof(table_path)) return 2;
    } else if (snprintf(table_path, sizeof(table_path), "%s/sdk-%s-symmap.bin",
                        cache_dir, plat_tag) >= (int)sizeof(table_path)) {
        return 2;
    }

    char sdk_path[PATH_MAX], target[128], tc_bin[PATH_MAX];
    if (sdk_opt && *sdk_opt) {
        if (snprintf(sdk_path, sizeof(sdk_path), "%s", sdk_opt) >= (int)sizeof(sdk_path)) return 2;
    } else if (!work_opt) {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "xcrun --sdk %s --show-sdk-path 2>/dev/null", xcrun_sdk);
        if (!read_tool_line(cmd, sdk_path, sizeof(sdk_path))) {
            fprintf(stderr, "rapid sdk init: cannot locate %s SDK (pass --sdk <path>)\n", xcrun_sdk);
            return 1;
        }
    } else {
        sdk_path[0] = '\0';
    }

    if (target_opt && *target_opt) {
        if (snprintf(target, sizeof(target), "%s", target_opt) >= (int)sizeof(target)) return 2;
    } else {
        char sdk_ver[64] = "";
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "xcrun --sdk %s --show-sdk-version 2>/dev/null", xcrun_sdk);
        if (!read_tool_line(cmd, sdk_ver, sizeof(sdk_ver))) {
            fputs("rapid sdk init: cannot determine SDK version (pass --target <triple>)\n", stderr);
            return 1;
        }
        const char *system = sdk_platform(sdk_device_platform(p->id))->module;
        snprintf(target, sizeof(target), "%s%s%s%s", ask_target_prefix(), system, sdk_ver, p->simulator ? "-simulator" : "");
    }

    if (dry_run) {
        printf("cache_dir=%s\nplatform=%s\ntarget=%s\nsdk=%s\nsdk_image=%s\nsdk_table=%s\njobs=%u\n",
               cache_dir, platform, target, sdk_path[0] ? sdk_path : "(work-dir)", image_path, table_path, jobs);
        return 0;
    }

    if (!mkdir_p(cache_dir)) {
        fprintf(stderr, "rapid sdk init: cannot create cache directory %s: %s\n", cache_dir, strerror(errno));
        return 1;
    }
    char img_dup[PATH_MAX];
    if (snprintf(img_dup, sizeof(img_dup), "%s", image_path) < (int)sizeof(img_dup)) {
        const char *parent = dirname(img_dup);
        if (parent && !mkdir_p(parent)) {
            fprintf(stderr, "rapid sdk init: cannot create directory %s: %s\n", parent, strerror(errno));
            return 1;
        }
    }

    char work_buf[PATH_MAX];
    const char *work_dir = work_opt;
    if (!work_dir) {
        char swiftc_path[PATH_MAX];
        if (!read_tool_line("xcrun --find swiftc 2>/dev/null", swiftc_path, sizeof(swiftc_path))) {
            fputs("rapid sdk init: cannot locate toolchain bin directory via xcrun\n", stderr);
            return 1;
        }
        if (snprintf(tc_bin, sizeof(tc_bin), "%s", dirname(swiftc_path)) >= (int)sizeof(tc_bin)) return 1;
        if (snprintf(work_buf, sizeof(work_buf), "%s/.sdk-work-%s-XXXXXX", cache_dir, plat_tag) >= (int)sizeof(work_buf))
            return 1;
        if (!mkdtemp(work_buf)) {
            fprintf(stderr, "rapid sdk init: cannot create temp work directory: %s\n", strerror(errno));
            return 1;
        }
        work_dir = work_buf;

        char jobs_str[16], extract_cache[PATH_MAX];
        snprintf(jobs_str, sizeof(jobs_str), "%u", jobs);
        if (snprintf(extract_cache, sizeof(extract_cache), "%s/extract-cache", cache_dir) >= (int)sizeof(extract_cache) ||
            !mkdir_p(extract_cache)) {
            fputs("rapid sdk init: cannot create extract cache directory\n", stderr);
            return 1;
        }

        char *list_argv[] = {
            (char *)"rapid-sdk-extract", sdk_path, target, tc_bin, extract_cache, (char *)work_dir, jobs_str, (char *)"list", NULL
        };
        if (!run_submain(rapid_sdk_extract_main, 8, list_argv)) {
            fputs("rapid sdk init: module discovery failed\n", stderr);
            return 1;
        }

        char tsv_path[PATH_MAX];
        snprintf(tsv_path, sizeof(tsv_path), "%s/modules.tsv", work_dir);
        FILE *tsv = fopen(tsv_path, "r");
        if (!tsv) {
            fprintf(stderr, "rapid sdk init: cannot open %s: %s\n", tsv_path, strerror(errno));
            return 1;
        }
        ModList m_swift = {0}, m_c = {0}, m_all = {0};
        char *line = NULL;
        size_t lcap = 0;
        bool ok = true;
        while (ok && getline(&line, &lcap, tsv) >= 0) {
            if (!line[0] || line[0] == '#' || line[0] == '\n') continue;
            char *tab1 = strchr(line, '\t');
            if (!tab1) continue;
            *tab1 = '\0';
            char *tab2 = strchr(tab1 + 1, '\t');
            char *flags = tab2 ? tab2 + 1 : (char *)"";
            char *tab3 = strchr(flags, '\t');
            if (tab3) *tab3 = '\0';
            ok = mod_push(&m_all, line);
            if (ok && strstr(flags, "swift")) ok = mod_push(&m_swift, line);
            if (ok && strstr(flags, "clang")) ok = mod_push(&m_c, line);
        }
        free(line);
        fclose(tsv);

        const struct { const char *name; const ModList *modules; } parts[] = {
            { "symbols", &m_all }, { "facts", &m_c }, { "clang", &m_c }, { "swift", &m_swift }, { "opaque", &m_swift }
        };
        for (size_t i = 0; ok && i < sizeof parts / sizeof *parts; i++)
            ok = run_extract_part(sdk_path, target, tc_bin, extract_cache, work_dir, jobs_str,
                                  parts[i].name, parts[i].modules, allow_missing);
        mod_free(&m_swift);
        mod_free(&m_c);
        mod_free(&m_all);
        if (!ok) {
            fputs("rapid sdk init: SDK extraction failed\n", stderr);
            return 1;
        }
    }

    char *build_argv[6];
    int bargc = 0;
    build_argv[bargc++] = (char *)"rapid-sdk-image-build";
    if (allow_missing) build_argv[bargc++] = (char *)"--allow-missing";
    build_argv[bargc++] = (char *)work_dir;
    build_argv[bargc++] = target;
    build_argv[bargc++] = image_path;
    build_argv[bargc] = NULL;
    if (!run_submain(rapid_sdk_image_build_main, bargc, build_argv)) {
        fputs("rapid sdk init: SDK image build failed\n", stderr);
        return 1;
    }

    printf("sdk_image=%s\nsdk_table=%s\n", image_path, table_path);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        rapid_usage(stderr);
        return 2;
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "--version") || !strcmp(cmd, "-V") || !strcmp(cmd, "version")) {
        fputs("rapid " RAPID_VERSION "\n", stdout);
        return 0;
    }
    if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h")) {
        rapid_usage(stdout);
        return 0;
    }
    if (!strcmp(cmd, "compile")) {
        argv[1] = argv[0];
        return rapid_driver_main(argc - 1, argv + 1);
    }
    if (!strcmp(cmd, "build")) {
        argv[1] = argv[0];
        return rb_cli(argc - 1, (const char *const *)(argv + 1));
    }
    if (!strcmp(cmd, "link")) {
        argv[1] = argv[0];
        if (argc >= 3 && !strcmp(argv[2], "--dsym")) {
            const char *image = NULL, *out = NULL;
            for (int i = 3; i < argc; ++i) {
                if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
                    fputs("Usage: rapid link --dsym <binary> [-o <out.dSYM>]\n", stdout);
                    return 0;
                } else if (!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output")) {
                    if (++i >= argc) { fputs("rapid link --dsym: missing value for -o\n", stderr); return 2; }
                    out = argv[i];
                } else if (!image) {
                    image = argv[i];
                } else if (!out) {
                    out = argv[i];
                } else {
                    fprintf(stderr, "rapid link --dsym: unexpected argument '%s'\n", argv[i]);
                    return 2;
                }
            }
            if (!image) {
                fputs("Usage: rapid link --dsym <binary> [-o <out.dSYM>]\n", stderr);
                return 2;
            }
            DsStatus st = dsym_emit(image, out);
            if (st != DS_OK) {
                fprintf(stderr, "rapid link --dsym: %s\n", dsym_status_string(st));
                return 1;
            }
            return 0;
        }
        if (argc >= 3 && (!strcmp(argv[2], "--help") || !strcmp(argv[2], "-h")))
            fputs("Usage: rapid link --dsym <binary> [-o <out.dSYM>]\n"
                  "   or: rapid link [linker options] [inputs ...]\n\n", stdout);
        return rapid_ld_main(argc - 1, argv + 1);
    }
    if (!strcmp(cmd, "sdk")) {
        if (argc < 3 || !strcmp(argv[2], "--help") || !strcmp(argv[2], "-h")) {
            fputs("Usage: rapid sdk init [options]\n", argc < 3 ? stderr : stdout);
            return argc < 3 ? 2 : 0;
        }
        if (!strcmp(argv[2], "init")) {
            argv[2] = argv[0];
            return run_sdk_init(argc - 2, argv + 2);
        }
        fprintf(stderr, "rapid sdk: unknown subcommand '%s' (expected 'init')\n", argv[2]);
        return 2;
    }
    /* Direct compiler-flag dispatch for swiftc-compatible invocation. */
    return rapid_driver_main(argc, argv);
}
