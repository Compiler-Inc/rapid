/*
 * test_wave4c.c — Driver emitting Wave4CMod.o via codegen_expr.{h,c}
 *                 for macOS arm64 and iOS Simulator verification + benchmarking.
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_expr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool emit_wave4c_module(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "Wave4CMod");
    cg_mod_ensure_header(&mod);

    bool ok = true;
    /* 1. Closures */
    ok = ok && cgx_emit_apply1(&mod, "_$s9Wave4CMod6apply1yS2i_S2iXEtF");
    ok = ok && cgx_emit_apply2(&mod, "_$s9Wave4CMod6apply2yS2i_S3i_SitXEtF");
    ok = ok && cgx_emit_make_escaping_adder(&mod, "_$s9Wave4CMod17makeEscapingAdderyS2icSi_SdSStF");
    ok = ok && cgx_emit_call_escaping(&mod, "_$s9Wave4CMod12callEscapingyS3ic_SitF");

    /* 2. Optionals */
    ok = ok && cgx_emit_make_int_opt(&mod, "_$s9Wave4CMod10makeIntOptySiSgSb_SitF");
    ok = ok && cgx_emit_make_double_opt(&mod, "_$s9Wave4CMod13makeDoubleOptySdSgSb_SdtF");
    ok = ok && cgx_emit_make_bool_opt(&mod, "_$s9Wave4CMod11makeBoolOptySbSgSb_SbtF");
    ok = ok && cgx_emit_make_string_opt(&mod, "_$s9Wave4CMod13makeStringOptySSSgSb_SStF");
    ok = ok && cgx_emit_opt_coalesce_int(&mod, "_$s9Wave4CMod14optCoalesceIntyS2iSg_SitF");
    ok = ok && cgx_emit_opt_force_int(&mod, "_$s9Wave4CMod11optForceIntyS2iSgF");
    ok = ok && cgx_emit_opt_if_let_string(&mod, "_$s9Wave4CMod14optIfLetStringySiSSSgF");
    ok = ok && cgx_emit_opt_guard_let_int(&mod, "_$s9Wave4CMod14optGuardLetIntyS2iSg_SitF");
    ok = ok && cgx_emit_opt_chain_count(&mod, "_$s9Wave4CMod13optChainCountySiSgSSSgF");
    ok = ok && cgx_emit_opt_chain_is_empty(&mod, "_$s9Wave4CMod15optChainIsEmptyySbSgSSSgF");

    /* 3. String interpolation & ops */
    ok = ok && cgx_emit_str_interp(&mod, "_$s9Wave4CMod9strInterpySSSi_SbSStF");
    ok = ok && cgx_emit_str_ops(&mod, "_$s9Wave4CMod6strOpsySb_S2bSiSStSS_SStF");

    /* 4. Array<T> basics + ARC stress */
    ok = ok && cgx_emit_arr_int_ops(&mod, "_$s9Wave4CMod9arrIntOpsySi_SbS2itSi_S2itF");
    ok = ok && cgx_emit_arr_str_ops(&mod, "_$s9Wave4CMod9arrStrOpsySi_SbSSSitSS_SSSitF");
    ok = ok && cgx_emit_closure_and_array_stress(
        &mod,
        "_$s9Wave4CMod21closureAndArrayStressyS2i_SStF",
        "_$s9Wave4CMod17makeEscapingAdderyS2icSi_SdSStF",
        "_$s9Wave4CMod12callEscapingyS3ic_SitF");

    /* 5. Basic generics */
    ok = ok && cgx_emit_generic_identity(&mod, "_$s9Wave4CMod8identityyxxlF");
    ok = ok && cgx_emit_generic_swap_pair(&mod, "_$s9Wave4CMod8swapPairyyxz_xztlF");
    ok = ok && cgx_emit_generic_box(&mod, "Box", "value");

    if (ok) ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    CgPlatform plat = CG_PLAT_MACOS;
    const char *out_path = NULL;
    int repeat = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "macos") == 0) plat = CG_PLAT_MACOS;
            else if (strcmp(p, "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else {
                fprintf(stderr, "Unknown platform: %s\n", p);
                return 2;
            }
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeat = atoi(argv[++i]);
            if (repeat < 1) repeat = 1;
        } else {
            fprintf(stderr, "Usage: %s --platform <macos|ios-simulator> --out <file.o> [--repeat N]\n", argv[0]);
            return 2;
        }
    }

    if (!out_path) {
        fprintf(stderr, "Missing --out <file.o>\n");
        return 2;
    }

    double t0 = now_ms();
    for (int i = 0; i < repeat; i++) {
        if (!emit_wave4c_module(out_path, plat)) {
            fprintf(stderr, "Failed to emit %s\n", out_path);
            return 1;
        }
    }
    double dt = now_ms() - t0;
    printf("emitted %s (%s) %d iter(s) in %.4f ms/iter\n",
           out_path,
           plat == CG_PLAT_IOS_SIM ? "ios-simulator" : "macos",
           repeat,
           dt / (double)repeat);
    return 0;
}
