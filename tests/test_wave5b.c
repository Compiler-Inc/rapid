/*
 * test_wave5b.c — Standalone emitter driver for Wave-5B Pareto Core Pack.
 * Emits a Wave5B Mach-O .o directly using codegen_pareto.{h,c} + codegen_abi.c.
 */
#include "../src/codegen_pareto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool emit_wave5b(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "Wave5B");

    /* 1. Native Codable + Equatable structs */
    CgpStructDesc rec;
    memset(&rec, 0, sizeof(rec));
    rec.name = "Record";
    rec.is_public = true;
    rec.emit_codable = true;
    rec.emit_equatable = true;
    rec.emit_memberwise_init = true;
    rec.emit_prop_accessors = true;
    rec.fields[rec.nfields++] = (CgpField){ "id",     NULL, CGP_TY_INT,        false, 0, 0, 0 };
    rec.fields[rec.nfields++] = (CgpField){ "score",  NULL, CGP_TY_DOUBLE,     true,  0, 0, 0 };
    rec.fields[rec.nfields++] = (CgpField){ "active", NULL, CGP_TY_BOOL,       true,  0, 0, 0 };
    rec.fields[rec.nfields++] = (CgpField){ "name",   NULL, CGP_TY_STRING,     true,  0, 0, 0 };
    rec.fields[rec.nfields++] = (CgpField){ "note",   NULL, CGP_TY_OPT_STRING, true,  0, 0, 0 };
    if (!cgp_emit_codable_struct(&mod, &rec)) { cg_mod_free(&mod); return false; }

    CgpStructDesc optbag;
    memset(&optbag, 0, sizeof(optbag));
    optbag.name = "OptBag";
    optbag.is_public = true;
    optbag.emit_codable = true;
    optbag.emit_equatable = true;
    optbag.emit_memberwise_init = true;
    optbag.emit_prop_accessors = true;
    optbag.fields[optbag.nfields++] = (CgpField){ "oi", "opt_int",    CGP_TY_OPT_INT,    true, 0, 0, 0 };
    optbag.fields[optbag.nfields++] = (CgpField){ "od", "opt_double", CGP_TY_OPT_DOUBLE, true, 0, 0, 0 };
    optbag.fields[optbag.nfields++] = (CgpField){ "ob", "opt_bool",   CGP_TY_OPT_BOOL,   true, 0, 0, 0 };
    optbag.fields[optbag.nfields++] = (CgpField){ "os", "opt_str",    CGP_TY_OPT_STRING, true, 0, 0, 0 };
    if (!cgp_emit_codable_struct(&mod, &optbag)) { cg_mod_free(&mod); return false; }

    /* 2. KeyPath / WritableKeyPath descriptors & helpers */
    bool ok = true;
    ok = ok && cgp_emit_keypath_getter(&mod, "_$s6Wave5B4kpIds7KeyPathCyAA6RecordVSiGyF", &rec, 0, false);
    ok = ok && cgp_emit_keypath_getter(&mod, "_$s6Wave5B6kpNames7KeyPathCyAA6RecordVSSGyF", &rec, 3, false);
    ok = ok && cgp_emit_keypath_getter(&mod, "_$s6Wave5B7kpScores15WritableKeyPathCyAA6RecordVSdGyF", &rec, 1, true);
    ok = ok && cgp_emit_keypath_read(&mod, "_$s6Wave5B8kpReadIdySiAA6RecordV_s7KeyPathCyADSiGtF", &rec, CGP_TY_INT);
    ok = ok && cgp_emit_keypath_read(&mod, "_$s6Wave5B10kpReadNameySSAA6RecordV_s7KeyPathCyADSSGtF", &rec, CGP_TY_STRING);
    ok = ok && cgp_emit_keypath_write(&mod, "_$s6Wave5B12kpWriteScoreyyAA6RecordVz_s15WritableKeyPathCyADSdGSdtF", &rec, CGP_TY_DOUBLE);
    ok = ok && cgp_emit_array_map_string_kp(&mod, "_$s6Wave5B8mapNamesySaySSGSayAA6RecordVGF", &rec, 3);

    /* 3. Array & Dictionary literal init + subscript get/set/remove */
    ok = ok && cgp_emit_array_int_literal3(&mod, "_$s6Wave5B9arrIntLitySaySiGSi_S2itF");
    ok = ok && cgp_emit_array_int_get(&mod, "_$s6Wave5B9arrIntGetySiSaySiG_SitF");
    ok = ok && cgp_emit_array_int_set(&mod, "_$s6Wave5B9arrIntSetyySaySiGz_S2itF");
    ok = ok && cgp_emit_array_str_set(&mod, "_$s6Wave5B9arrStrSetyySaySSGz_SiSStF");
    ok = ok && cgp_emit_dict_str_int_literal2(&mod, "_$s6Wave5B9dictSILitySDySSSiGSS_SiSSSitF");
    ok = ok && cgp_emit_dict_str_int_get(&mod, "_$s6Wave5B9dictSIGetySiSgSDySSSiG_SStF");
    ok = ok && cgp_emit_dict_str_int_set(&mod, "_$s6Wave5B9dictSISetyySDySSSiGz_SSSiSgtF");
    ok = ok && cgp_emit_dict_str_int_count(&mod, "_$s6Wave5B11dictSICountySiSDySSSiGF");
    ok = ok && cgp_emit_dict_str_int_is_empty(&mod, "_$s6Wave5B11dictSIEmptyySbSDySSSiGF");
    ok = ok && cgp_emit_dict_str_str_literal2(&mod, "_$s6Wave5B9dictSSLitySDyS2SGSS_S3StF");
    ok = ok && cgp_emit_dict_str_str_get(&mod, "_$s6Wave5B9dictSSGetySSSgSDyS2SG_SStF");
    ok = ok && cgp_emit_dict_str_str_set(&mod, "_$s6Wave5B9dictSSSetyySDyS2SGz_S2SSgtF");

    /* 4. inout parameters */
    ok = ok && cgp_emit_inout_bump_int(&mod, "_$s6Wave5B7bumpIntyySiz_SitF");
    ok = ok && cgp_emit_inout_swap_int(&mod, "_$s6Wave5B7swapIntyySiz_SiztF");
    ok = ok && cgp_emit_inout_append_str(&mod, "_$s6Wave5B9appendStryySSz_SStF");
    ok = ok && cgp_emit_inout_set_struct_double(&mod, "_$s6Wave5B14setRecordScoreyyAA0C0Vz_SdtF", &rec, 1);
    ok = ok && cgp_emit_inout_set_struct_string(&mod, "_$s6Wave5B13setRecordNameyyAA0C0Vz_SStF", &rec, 3);
    ok = ok && cgp_emit_inout_caller_roundtrip(&mod, "_$s6Wave5B14inoutRoundtripyS2i_SitF", "_$s6Wave5B7bumpIntyySiz_SitF");

    /* 5. Dynamic casts (as?, as!, is) */
    CgpCastTarget t_int = { CGP_CAST_INT, NULL };
    CgpCastTarget t_str = { CGP_CAST_STRING, NULL };
    CgpCastTarget t_rec = { CGP_CAST_STRUCT, &rec };
    ok = ok && cgp_emit_cast_opt(&mod, "_$s6Wave5B10castOptIntySiSgypF", t_int);
    ok = ok && cgp_emit_cast_force(&mod, "_$s6Wave5B12castForceIntySiypF", t_int);
    ok = ok && cgp_emit_cast_opt(&mod, "_$s6Wave5B10castOptStrySSSgypF", t_str);
    ok = ok && cgp_emit_cast_force(&mod, "_$s6Wave5B12castForceStrySSypF", t_str);
    ok = ok && cgp_emit_cast_is(&mod, "_$s6Wave5B9castIsStrySbypF", t_str);
    ok = ok && cgp_emit_cast_opt(&mod, "_$s6Wave5B13castOptRecordyAA0D0VSgypF", t_rec);
    ok = ok && cgp_emit_cast_is(&mod, "_$s6Wave5B12castIsRecordySbypF", t_rec);

    /* 6. Value-producing if and switch expressions */
    ok = ok && cgp_emit_if_expr_int(&mod, "_$s6Wave5B11chooseIfIntySiSb_S2itF");
    ok = ok && cgp_emit_if_expr_string(&mod, "_$s6Wave5B11chooseIfStrySSSb_S2StF");
    static const CgpIntSwitchArm num_arms[] = {
        { 0, 0, "zero" },
        { 1, 2, "small" },
        { 3, 9, "medium-range-label" },
    };
    ok = ok && cgp_emit_switch_expr_int_to_str(&mod, "_$s6Wave5B11classifyNumySSSiF", num_arms, 3, "large");
    static const CgpStrSwitchArm word_arms[] = {
        { "zero", 0 },
        { "alpha", 10 },
        { "long-keyword-over-15-bytes", 99 },
    };
    ok = ok && cgp_emit_switch_expr_str_to_int(&mod, "_$s6Wave5B9scoreWordySiSSF", word_arms, 3, -1);

    if (ok) ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    const char *out_path = "wave5b.o";
    CgPlatform plat = CG_PLAT_MACOS;
    int repeat = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) repeat = atoi(argv[++i]);
        else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else plat = CG_PLAT_MACOS;
        }
    }
    if (repeat < 1) repeat = 1;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int r = 0; r < repeat; r++) {
        if (!emit_wave5b(out_path, plat)) {
            fprintf(stderr, "emit_wave5b failed\n");
            return 1;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = ((double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6) / (double)repeat;
    printf("emitted %s (%d iters) in %.3f ms/iter\n", out_path, repeat, ms);
    return 0;
}
