/*
 * test_wave6c.c — Driver & unit tests for Wave-6C SwiftUI DSL compiler (swiftui_dsl.{h,c}).
 *
 * Usage:
 *   ./test_wave6c --compile-dir <out_dir> [--module <name>] <file1.swift> [file2.swift ...]
 *   ./test_wave6c --unit
 */
#define _DARWIN_C_SOURCE
#include "../swiftui/swiftui_dsl.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void test_mangling(void) {
    char buf[256];
    assert(sd_mangle_struct_base(buf, sizeof(buf), "Demo", "DashboardView"));
    assert(strcmp(buf, "4Demo13DashboardViewV") == 0);
    assert(sd_mangle_struct_base(buf, sizeof(buf), "Counter", "CounterApp"));
    assert(strcmp(buf, "7Counter0A3AppV") == 0);
    printf("[PASS] sd_mangle_struct_base\n");
}

static void test_error_handling(void) {
    char err[512];
    SdOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "BadMod";
    bool ok = sd_compile_file_to_obj("/nonexistent/path/DoesNotExist.swift", "/tmp/w6c_bad.o", &opts, err, sizeof(err));
    assert(!ok && err[0] != '\0');
    printf("[PASS] error handling on missing input: %s\n", err);
}

static int run_unit(void) {
    printf("=== Wave-6C Unit Tests ===\n");
    printf("%s\n", sd_supported_constructs());
    test_mangling();
    test_error_handling();
    printf("[PASS] All unit tests passed\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--unit") == 0) {
        return run_unit();
    }
    const char *out_obj = NULL;
    const char *module_name = "DslDemo";
    const char *inputs[SD_MAX_INPUTS];
    int ninputs = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out_obj = argv[++i];
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            module_name = argv[++i];
        } else if (ninputs < SD_MAX_INPUTS) {
            inputs[ninputs++] = argv[i];
        }
    }
    if (!out_obj || ninputs == 0) {
        fprintf(stderr, "usage: %s -o <out.o> -m <ModuleName> <file1.swift> [...]\n", argv[0]);
        return 2;
    }

    SdOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = module_name;
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.emit_views = true;
    opts.emit_app = true;

    SdCompileResult res;
    char err[1024];
    err[0] = '\0';
    double t0 = now_ms();
    bool ok = sd_compile_module_to_obj(inputs, ninputs, out_obj, &opts, &res, err, sizeof(err));
    double dt = now_ms() - t0;
    if (!ok) {
        fprintf(stderr, "[FAIL] compile failed (%.2f ms): %s\n", dt, err);
        return 1;
    }
    printf("[OK] compiled %d file(s) -> %s (module=%s, views=%d, apps=%d, %.2f ms)\n",
           ninputs, out_obj, module_name, res.num_views_emitted, res.num_apps_emitted, dt);
    return 0;
}
