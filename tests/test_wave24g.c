/*
 * test_wave24g.c — Wave-24G verification harness for codegen_pareto.{h,c}.
 *
 * Verifies:
 *   1. Exact Swift 6.4.4 SmWordTable-substituted mangling for Mc/WP/Wl/TW/assoc.
 *   2. Standard protocol witness-table emission for all 9 protocols:
 *        Equatable, Hashable, Comparable, CustomStringConvertible,
 *        CustomDebugStringConvertible, Error, LocalizedError,
 *        Identifiable, CaseIterable.
 *   3. Custom protocol inheritance (protocol SubP: BaseP embedding base WP),
 *      associated types (__swift5_assocty + WP symbolic ref | 1),
 *      protocol composition (any BaseP & ExtraP, 40B + N*8 witness ptrs),
 *      both inline and heap-boxed nontrivial structs.
 *   4. Protocol extension default implementations called BOTH statically and
 *      dynamically through witness tables.
 *   5. Emits `w24g_mod.o` (arm64 Mach-O) to be linked live against Swift 6.4.4
 *      (`-Onone` and `-O`) on Mini 1 with zero mismatches and `leaks -atExit` 0B.
 */
#include "codegen_pareto.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void check_streq(const char *label, const char *got, const char *want) {
    g_checks++;
    if (!got || strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL [%s]: got='%s' want='%s'\n",
                label, got ? got : "(null)", want);
        exit(1);
    }
}

static void check_true(const char *label, bool cond) {
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL [%s]\n", label);
        exit(1);
    }
}

static void test_word_table_mangling(void) {
    char buf[CG_SYM_CAP];

    /* Ground truth captured verbatim from xcrun swiftc 6.4.4 wt_probe.s */
    check_true("mangle AlphaBetaAlpha SQ",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_EQUATABLE, "AAMc"));
    check_streq("AlphaBetaAlpha SQAAMc", buf, "_$s03ModA009AlphaBetaB0VSQAAMc");

    check_true("mangle AlphaBetaAlpha SH",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_HASHABLE, "AAMc"));
    check_streq("AlphaBetaAlpha SHAAMc", buf, "_$s03ModA009AlphaBetaB0VSHAAMc");

    check_true("mangle AlphaBetaAlpha SH Wl",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_HASHABLE, "AAWl"));
    check_streq("AlphaBetaAlpha ACSHAAWl", buf, "_$s03ModA009AlphaBetaB0VACSHAAWl");

    check_true("mangle AlphaBetaAlpha SL",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_COMPARABLE, "AAMc"));
    check_streq("AlphaBetaAlpha SLAAMc", buf, "_$s03ModA009AlphaBetaB0VSLAAMc");

    check_true("mangle AlphaBetaAlpha CS",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_CUSTOM_STRING, "AAMc"));
    check_streq("AlphaBetaAlpha CS Mc", buf, "_$s03ModA009AlphaBetaB0Vs23CustomStringConvertibleAAMc");

    check_true("mangle AlphaBetaAlpha CDS",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_CUSTOM_DEBUG_STRING, "AAMc"));
    check_streq("AlphaBetaAlpha CDS Mc", buf, "_$s03ModA009AlphaBetaB0Vs28CustomDebugStringConvertibleAAMc");

    check_true("mangle AlphaBetaAlpha ID",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "AlphaBetaAlpha", 'V', CGP_STD_PROTO_IDENTIFIABLE, "AAMc"));
    check_streq("AlphaBetaAlpha ID Mc", buf, "_$s03ModA009AlphaBetaB0Vs12IdentifiableAAMc");

    check_true("mangle MyErrorCode Error",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "MyErrorCode", 'O', CGP_STD_PROTO_ERROR, "AAMc"));
    check_streq("MyErrorCode Error Mc", buf, "_$s03ModA011MyErrorCodeOs0C0AAMc");

    check_true("mangle MyErrorCode Error Wl",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "MyErrorCode", 'O', CGP_STD_PROTO_ERROR, "AAWl"));
    check_streq("MyErrorCode Error Wl", buf, "_$s03ModA011MyErrorCodeOACs0C0AAWl");

    check_true("mangle MyErrorCode LocalizedError",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "MyErrorCode", 'O', CGP_STD_PROTO_LOCALIZED_ERROR, "AAMc"));
    check_streq("MyErrorCode LocalizedError Mc", buf, "_$s03ModA011MyErrorCodeO10Foundation09LocalizedC0AAMc");

    check_true("mangle MyErrorCode CaseIterable",
        cgp_mangle_std_proto_sym(buf, sizeof(buf), "ModMod", "MyErrorCode", 'O', CGP_STD_PROTO_CASE_ITERABLE, "AAMc"));
    check_streq("MyErrorCode CaseIterable Mc", buf, "_$s03ModA011MyErrorCodeOs12CaseIterableAAMc");

    /* Ground truth from probe.s: W24GProbe.ProbeErr LocalizedError -> Error */
    check_true("mangle W24GProbe ProbeErr assoc",
        cgp_mangle_base_assoc_sym(buf, sizeof(buf), "W24GProbe", "ProbeErr", 'O',
                                  CGP_STD_PROTO_LOCALIZED_ERROR, CGP_STD_PROTO_ERROR));
    check_streq("W24GProbe ProbeErr assoc", buf,
                "_associated conformance 9W24GProbe8ProbeErrO10Foundation14LocalizedErrorAAs0G0");
}

static bool emit_test_module(const char *obj_path) {
    CgModule *mod_p = calloc(1, sizeof(*mod_p));
    check_true("alloc CgModule", mod_p != NULL);
    cg_mod_init(mod_p, "ModMod");
    #define mod (*mod_p)

    /* ---- 1. AlphaBetaAlpha (repeating-word direct struct, all std protocols) ---- */
    CgpStructDesc alpha;
    memset(&alpha, 0, sizeof(alpha));
    alpha.name = "AlphaBetaAlpha";
    alpha.is_public = true;
    alpha.emit_equatable = true;
    alpha.emit_hashable = true;
    alpha.emit_memberwise_init = true;
    alpha.emit_prop_accessors = true;
    alpha.fields[0] = (CgpField){ .name = "id",  .kind = CGP_TY_INT,    .is_var = false };
    alpha.fields[1] = (CgpField){ .name = "val", .kind = CGP_TY_INT,    .is_var = false };
    alpha.nfields = 2;
    check_true("emit AlphaBetaAlpha", cgp_emit_codable_struct(&mod, &alpha));

    char a_sq_mc[CG_SYM_CAP], a_sq_wl[CG_SYM_CAP];
    char a_sh_mc[CG_SYM_CAP], a_sh_wl[CG_SYM_CAP];
    char a_sl_mc[CG_SYM_CAP], a_sl_wl[CG_SYM_CAP];
    char a_cs_mc[CG_SYM_CAP], a_cs_wl[CG_SYM_CAP];
    char a_cd_mc[CG_SYM_CAP], a_cd_wl[CG_SYM_CAP];
    char a_er_mc[CG_SYM_CAP], a_er_wl[CG_SYM_CAP];
    char a_le_mc[CG_SYM_CAP], a_le_wl[CG_SYM_CAP];
    char a_id_mc[CG_SYM_CAP], a_id_wl[CG_SYM_CAP];

    check_true("alpha SQ", cgp_emit_std_equatable_struct_wt(&mod, &alpha, a_sq_mc, sizeof(a_sq_mc), a_sq_wl, sizeof(a_sq_wl)));
    check_true("alpha SH", cgp_emit_std_hashable_struct_wt(&mod, &alpha, a_sh_mc, sizeof(a_sh_mc), a_sh_wl, sizeof(a_sh_wl)));
    check_true("alpha SL", cgp_emit_std_comparable_struct(&mod, &alpha, a_sq_wl, NULL, a_sl_mc, sizeof(a_sl_mc), a_sl_wl, sizeof(a_sl_wl)));
    check_true("alpha CS", cgp_emit_std_custom_string_struct(&mod, &alpha, false, NULL, "AlphaItem", a_cs_mc, sizeof(a_cs_mc), a_cs_wl, sizeof(a_cs_wl)));
    check_true("alpha CDS", cgp_emit_std_custom_string_struct(&mod, &alpha, true, NULL, "DebugAlphaItem", a_cd_mc, sizeof(a_cd_mc), a_cd_wl, sizeof(a_cd_wl)));
    check_true("alpha Error", cgp_emit_std_error_struct(&mod, &alpha, a_er_mc, sizeof(a_er_mc), a_er_wl, sizeof(a_er_wl)));
    check_true("alpha LocalizedError", cgp_emit_std_localized_error_struct(&mod, &alpha, a_er_wl, NULL, NULL, NULL, NULL, a_le_mc, sizeof(a_le_mc), a_le_wl, sizeof(a_le_wl)));
    check_true("alpha Identifiable", cgp_emit_std_identifiable_struct(&mod, &alpha, 0, a_id_mc, sizeof(a_id_mc), a_id_wl, sizeof(a_id_wl)));

    /* Export C-callable getters returning Mc / Wl metadata pointers for Swift interop */
    MeBuilder *m = &mod.me;
    int t = mod.secs.text;

    /* Helper macro to emit `func <sym>() -> UnsafeRawPointer` returning Wl() */
    #define EMIT_WT_EXPORT(SYM, WL_FN) do { \
        cg_emit_align_text(&mod); \
        me_def_here(m, SYM, t, true, false, false); \
        me_emit_u32(m, t, 0xA9BF7BFDu); /* stp x29, x30, [sp, #-16]! */ \
        me_emit_u32(m, t, 0x910003FDu); /* mov x29, sp */ \
        me_emit_bl(m, t, WL_FN); \
        me_emit_u32(m, t, 0xA8C17BFDu); /* ldp x29, x30, [sp], #16 */ \
        me_emit_u32(m, t, 0xD65F03C0u); /* ret */ \
    } while (0)

    /* ---- 2. BigBox (indirect >24B nontrivial struct with String id) ---- */
    CgpStructDesc big;
    memset(&big, 0, sizeof(big));
    big.name = "BigBox";
    big.is_public = true;
    big.emit_equatable = true;
    big.emit_hashable = true;
    big.emit_memberwise_init = true;
    big.emit_prop_accessors = true;
    big.fields[0] = (CgpField){ .name = "key",  .kind = CGP_TY_STRING, .is_var = false };
    big.fields[1] = (CgpField){ .name = "rank", .kind = CGP_TY_INT,    .is_var = false };
    big.fields[2] = (CgpField){ .name = "flag", .kind = CGP_TY_INT,    .is_var = false };
    big.fields[3] = (CgpField){ .name = "note", .kind = CGP_TY_STRING, .is_var = false };
    big.nfields = 4;
    check_true("emit BigBox", cgp_emit_codable_struct(&mod, &big));
    check_true("BigBox is indirect", big.stride > 24);

    char b_sq_mc[CG_SYM_CAP], b_sq_wl[CG_SYM_CAP];
    char b_sl_mc[CG_SYM_CAP], b_sl_wl[CG_SYM_CAP];
    char b_cs_mc[CG_SYM_CAP], b_cs_wl[CG_SYM_CAP];
    char b_id_mc[CG_SYM_CAP], b_id_wl[CG_SYM_CAP];
    check_true("big SQ", cgp_emit_std_equatable_struct_wt(&mod, &big, b_sq_mc, sizeof(b_sq_mc), b_sq_wl, sizeof(b_sq_wl)));
    check_true("big SL", cgp_emit_std_comparable_struct(&mod, &big, b_sq_wl, NULL, b_sl_mc, sizeof(b_sl_mc), b_sl_wl, sizeof(b_sl_wl)));
    check_true("big CS", cgp_emit_std_custom_string_struct(&mod, &big, false, NULL, "BigBoxDesc", b_cs_mc, sizeof(b_cs_mc), b_cs_wl, sizeof(b_cs_wl)));
    check_true("big Identifiable (String)", cgp_emit_std_identifiable_struct(&mod, &big, 0, b_id_mc, sizeof(b_id_mc), b_id_wl, sizeof(b_id_wl)));

    /* ---- 3. MyErrorCode (raw String enum, word-substituted Error/LocalizedError) ---- */
    CgpRawEnumDesc err_en;
    memset(&err_en, 0, sizeof(err_en));
    err_en.name = "MyErrorCode";
    err_en.raw_kind = CGP_RAW_STRING;
    err_en.is_public = true;
    err_en.emit_equatable = true;
    err_en.emit_hashable = true;
    err_en.cases[0] = (CgpRawEnumCase){ .name = "badInput", .str_val = "alpha" };
    err_en.cases[1] = (CgpRawEnumCase){ .name = "timeout",  .str_val = "zeta"  };
    err_en.cases[2] = (CgpRawEnumCase){ .name = "offline",  .str_val = "beta"  };
    err_en.ncases = 3;
    check_true("emit MyErrorCode", cgp_emit_codable_raw_enum(&mod, &err_en));

    char e_sq_wl[CG_SYM_CAP];
    cgp_mangle_std_proto_sym(e_sq_wl, sizeof(e_sq_wl), "ModMod", "MyErrorCode", 'O', CGP_STD_PROTO_EQUATABLE, "AAWl");
    char e_sl_mc[CG_SYM_CAP], e_sl_wl[CG_SYM_CAP];
    char e_cs_mc[CG_SYM_CAP], e_cs_wl[CG_SYM_CAP];
    char e_cd_mc[CG_SYM_CAP], e_cd_wl[CG_SYM_CAP];
    char e_er_mc[CG_SYM_CAP], e_er_wl[CG_SYM_CAP];
    char e_le_mc[CG_SYM_CAP], e_le_wl[CG_SYM_CAP];
    char e_ci_mc[CG_SYM_CAP], e_ci_wl[CG_SYM_CAP];

    const char *e_descs[3] = { "Invalid input", NULL, "Network offline" };
    const char *e_recs[3]  = { "Check params", "Try again", "Reconnect" };
    CgpLocalizedErrorSpec le_spec = {
        .error_descriptions   = e_descs,
        .failure_reasons      = NULL, /* Foundation default => nil */
        .recovery_suggestions = e_recs,
        .help_anchors         = NULL, /* Foundation default => nil */
    };
    check_true("err SL", cgp_emit_std_comparable_raw_enum(&mod, &err_en, e_sq_wl, e_sl_mc, sizeof(e_sl_mc), e_sl_wl, sizeof(e_sl_wl)));
    check_true("err CS", cgp_emit_std_custom_string_raw_enum(&mod, &err_en, false, NULL, e_cs_mc, sizeof(e_cs_mc), e_cs_wl, sizeof(e_cs_wl)));
    check_true("err CDS", cgp_emit_std_custom_string_raw_enum(&mod, &err_en, true, NULL, e_cd_mc, sizeof(e_cd_mc), e_cd_wl, sizeof(e_cd_wl)));
    check_true("err Error", cgp_emit_std_error_raw_enum(&mod, &err_en, e_er_mc, sizeof(e_er_mc), e_er_wl, sizeof(e_er_wl)));
    check_true("err LocalizedError", cgp_emit_std_localized_error_raw_enum(&mod, &err_en, e_er_wl, &le_spec, e_le_mc, sizeof(e_le_mc), e_le_wl, sizeof(e_le_wl)));
    check_true("err CaseIterable", cgp_emit_std_case_iterable_raw_enum(&mod, &err_en, e_ci_mc, sizeof(e_ci_mc), e_ci_wl, sizeof(e_ci_wl)));

    /* ---- 4. Priority (raw Int enum with negative value) ---- */
    CgpRawEnumDesc prio;
    memset(&prio, 0, sizeof(prio));
    prio.name = "Priority";
    prio.raw_kind = CGP_RAW_INT;
    prio.is_public = true;
    prio.emit_equatable = true;
    prio.emit_hashable = true;
    prio.cases[0] = (CgpRawEnumCase){ .name = "high", .int_val = 10 };
    prio.cases[1] = (CgpRawEnumCase){ .name = "low",  .int_val = -5 };
    prio.cases[2] = (CgpRawEnumCase){ .name = "med",  .int_val = 0  };
    prio.ncases = 3;
    check_true("emit Priority", cgp_emit_codable_raw_enum(&mod, &prio));

    char p_sq_wl[CG_SYM_CAP], p_sl_mc[CG_SYM_CAP], p_sl_wl[CG_SYM_CAP], p_ci_mc[CG_SYM_CAP], p_ci_wl[CG_SYM_CAP];
    cgp_mangle_std_proto_sym(p_sq_wl, sizeof(p_sq_wl), "ModMod", "Priority", 'O', CGP_STD_PROTO_EQUATABLE, "AAWl");
    check_true("prio SL", cgp_emit_std_comparable_raw_enum(&mod, &prio, p_sq_wl, p_sl_mc, sizeof(p_sl_mc), p_sl_wl, sizeof(p_sl_wl)));
    check_true("prio CaseIterable", cgp_emit_std_case_iterable_raw_enum(&mod, &prio, p_ci_mc, sizeof(p_ci_mc), p_ci_wl, sizeof(p_ci_wl)));

    /* Export witness table getters for Swift harness */
    EMIT_WT_EXPORT("_w24g_alpha_eq_wt",  a_sq_wl);
    EMIT_WT_EXPORT("_w24g_alpha_sh_wt",  a_sh_wl);
    EMIT_WT_EXPORT("_w24g_alpha_sl_wt",  a_sl_wl);
    EMIT_WT_EXPORT("_w24g_alpha_cs_wt",  a_cs_wl);
    EMIT_WT_EXPORT("_w24g_alpha_cd_wt",  a_cd_wl);
    EMIT_WT_EXPORT("_w24g_alpha_err_wt", a_er_wl);
    EMIT_WT_EXPORT("_w24g_alpha_le_wt",  a_le_wl);
    EMIT_WT_EXPORT("_w24g_alpha_id_wt",  a_id_wl);

    EMIT_WT_EXPORT("_w24g_big_eq_wt",    b_sq_wl);
    EMIT_WT_EXPORT("_w24g_big_sl_wt",    b_sl_wl);
    EMIT_WT_EXPORT("_w24g_big_cs_wt",    b_cs_wl);
    EMIT_WT_EXPORT("_w24g_big_id_wt",    b_id_wl);

    EMIT_WT_EXPORT("_w24g_err_eq_wt",    e_sq_wl);
    EMIT_WT_EXPORT("_w24g_err_sl_wt",    e_sl_wl);
    EMIT_WT_EXPORT("_w24g_err_cs_wt",    e_cs_wl);
    EMIT_WT_EXPORT("_w24g_err_cd_wt",    e_cd_wl);
    EMIT_WT_EXPORT("_w24g_err_err_wt",   e_er_wl);
    EMIT_WT_EXPORT("_w24g_err_le_wt",    e_le_wl);
    EMIT_WT_EXPORT("_w24g_err_ci_wt",    e_ci_wl);

    EMIT_WT_EXPORT("_w24g_prio_sl_wt",   p_sl_wl);
    EMIT_WT_EXPORT("_w24g_prio_ci_wt",   p_ci_wl);
    #undef EMIT_WT_EXPORT

    /* ---- 5. Custom Protocols, Inheritance, Associated Types, Extension Defaults ---- */
    CgpProtoDesc base_p;
    memset(&base_p, 0, sizeof(base_p));
    base_p.name = "BaseP";
    base_p.is_public = true;
    base_p.reqs[0] = (CgpProtoReqDesc){
        .name = "baseVal", .kind = CGP_REQ_METHOD_INT,
        .has_default_impl = true, .default_int_val = 7,
    };
    base_p.reqs[1] = (CgpProtoReqDesc){
        .name = "label", .kind = CGP_REQ_GETTER_STRING,
        .has_default_impl = true, .default_str_val = "default-label",
    };
    base_p.nreqs = 2;
    check_true("emit BaseP", cgp_emit_protocol(&mod, &base_p));

    char base_default_ext[CG_SYM_CAP];
    check_true("emit BaseP.baseDefault",
        cgp_emit_proto_ext_combo_int(&mod, &base_p, "baseDefault", 0, 1, 1, 100,
                                     base_default_ext, sizeof(base_default_ext)));

    CgpProtoDesc sub_p;
    memset(&sub_p, 0, sizeof(sub_p));
    sub_p.name = "SubP";
    sub_p.is_public = true;
    sub_p.bases[0] = &base_p;
    sub_p.nbases = 1;
    sub_p.assoc_names[0] = "Output";
    sub_p.nassoc = 1;
    sub_p.reqs[0] = (CgpProtoReqDesc){
        .name = "subVal", .kind = CGP_REQ_METHOD_ASSOC_OUT,
        .has_default_impl = true, .default_int_val = 55,
    };
    sub_p.nreqs = 1;
    check_true("emit SubP", cgp_emit_protocol(&mod, &sub_p));

    char sub_combo_ext[CG_SYM_CAP];
    check_true("emit SubP.subCombo",
        cgp_emit_proto_ext_combo_int(&mod, &sub_p, "subCombo", 1, 1, 2, 1,
                                     sub_combo_ext, sizeof(sub_combo_ext)));

    CgpProtoDesc extra_p;
    memset(&extra_p, 0, sizeof(extra_p));
    extra_p.name = "ExtraP";
    extra_p.is_public = true;
    extra_p.reqs[0] = (CgpProtoReqDesc){
        .name = "extraVal", .kind = CGP_REQ_METHOD_INT_ARG1,
        .has_default_impl = false,
    };
    extra_p.nreqs = 1;
    check_true("emit ExtraP", cgp_emit_protocol(&mod, &extra_p));

    /* Concrete impls for AlphaBetaAlpha (overrides all) & BigBox (uses defaults!) */
    /* AlphaBetaAlpha.baseVal() -> id + val */
    cg_emit_align_text(&mod);
    me_def_here(m, "_alpha_base_val", t, false, false, false);
    me_emit_u32(m, t, 0x8B010000u); /* add x0, x0, x1 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */

    /* AlphaBetaAlpha.subVal() -> val * 10 */
    cg_emit_align_text(&mod);
    me_def_here(m, "_alpha_sub_val", t, false, false, false);
    me_emit_u32(m, t, 0xD2800149u); /* mov x9, #10 */
    me_emit_u32(m, t, 0x9B097C20u); /* mul x0, x1, x9 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */

    /* AlphaBetaAlpha.extraVal(_ k: Int) -> k + id */
    cg_emit_align_text(&mod);
    me_def_here(m, "_alpha_extra_val", t, false, false, false);
    me_emit_u32(m, t, 0x8B010000u); /* add x0, x0, x1 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */

    /* BigBox.extraVal(_ k: Int) -> k + rank (indirect self in x20, rank @ +16) */
    cg_emit_align_text(&mod);
    me_def_here(m, "_big_extra_val", t, false, false, false);
    me_emit_u32(m, t, me_ldr_x_imm(9, 20, big.fields[1].offset));
    me_emit_u32(m, t, 0x8B090000u); /* add x0, x0, x9 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */

    char a_base_mc[CG_SYM_CAP], a_base_wp[CG_SYM_CAP];
    char a_sub_mc[CG_SYM_CAP], a_sub_wp[CG_SYM_CAP];
    char a_ext_mc[CG_SYM_CAP], a_ext_wp[CG_SYM_CAP];
    const char *a_base_impls[2] = { "_alpha_base_val", NULL }; /* label => default ext! */
    const char *a_base_wps[1]   = { a_base_wp };
    CgpFieldKind a_assoc[1]     = { CGP_TY_INT };
    const char *a_sub_impls[1]  = { "_alpha_sub_val" };
    const char *a_ext_impls[1]  = { "_alpha_extra_val" };

    check_true("alpha: BaseP", cgp_emit_struct_proto_conformance(&mod, &alpha, &base_p, NULL, NULL, a_base_impls, a_base_mc, sizeof(a_base_mc), a_base_wp, sizeof(a_base_wp)));
    check_true("alpha: SubP", cgp_emit_struct_proto_conformance(&mod, &alpha, &sub_p, a_base_wps, a_assoc, a_sub_impls, a_sub_mc, sizeof(a_sub_mc), a_sub_wp, sizeof(a_sub_wp)));
    check_true("alpha: ExtraP", cgp_emit_struct_proto_conformance(&mod, &alpha, &extra_p, NULL, NULL, a_ext_impls, a_ext_mc, sizeof(a_ext_mc), a_ext_wp, sizeof(a_ext_wp)));

    /* BigBox uses BaseP & SubP extension DEFAULTS dynamically via witness table! */
    char b_base_mc[CG_SYM_CAP], b_base_wp[CG_SYM_CAP];
    char b_sub_mc[CG_SYM_CAP], b_sub_wp[CG_SYM_CAP];
    char b_ext_mc[CG_SYM_CAP], b_ext_wp[CG_SYM_CAP];
    const char *b_base_impls[2] = { NULL, NULL }; /* BOTH default! */
    const char *b_base_wps[1]   = { b_base_wp };
    const char *b_sub_impls[1]  = { NULL };       /* default Output=55! */
    const char *b_ext_impls[1]  = { "_big_extra_val" };

    check_true("big: BaseP (defaults)", cgp_emit_struct_proto_conformance(&mod, &big, &base_p, NULL, NULL, b_base_impls, b_base_mc, sizeof(b_base_mc), b_base_wp, sizeof(b_base_wp)));
    check_true("big: SubP (defaults)", cgp_emit_struct_proto_conformance(&mod, &big, &sub_p, b_base_wps, a_assoc, b_sub_impls, b_sub_mc, sizeof(b_sub_mc), b_sub_wp, sizeof(b_sub_wp)));
    check_true("big: ExtraP", cgp_emit_struct_proto_conformance(&mod, &big, &extra_p, NULL, NULL, b_ext_impls, b_ext_mc, sizeof(b_ext_mc), b_ext_wp, sizeof(b_ext_wp)));

    /* Composition existential: any BaseP & SubP & ExtraP = 24 + 8 + 3*8 = 56B! */
    const char *a_comp_wps[3] = { a_base_wp, a_sub_wp, a_ext_wp };
    const char *b_comp_wps[3] = { b_base_wp, b_sub_wp, b_ext_wp };
    check_true("alpha comp init", cgp_emit_existential_init(&mod, "_w24g_alpha_make_comp", &alpha, a_comp_wps, 3));
    check_true("big comp init",   cgp_emit_existential_init(&mod, "_w24g_big_make_comp",   &big,   b_comp_wps, 3));
    check_true("comp baseVal",    cgp_emit_existential_call_int(&mod, "_w24g_comp_base_val", 3, 0, 1, false));
    check_true("comp label",      cgp_emit_existential_call_string(&mod, "_w24g_comp_label", 3, 0, 2));
    check_true("comp baseDef",    cgp_emit_existential_call_default_int(&mod, "_w24g_comp_base_default", 3, 0, base_default_ext));
    check_true("comp inh base",   cgp_emit_existential_call_inherited_int(&mod, "_w24g_comp_sub_inherited_base", 3, 1, 1, 1));
    check_true("comp subCombo",   cgp_emit_existential_call_default_int(&mod, "_w24g_comp_sub_combo", 3, 1, sub_combo_ext));
    check_true("comp subVal",     cgp_emit_existential_call_assoc_int(&mod, "_w24g_comp_sub_val", 3, 1, 3));
    check_true("comp extraVal",   cgp_emit_existential_call_int(&mod, "_w24g_comp_extra_val", 3, 2, 1, true));
    check_true("comp destroy",    cgp_emit_existential_destroy(&mod, "_w24g_comp_destroy"));

    /* Static vs dynamic extension default calls on concrete structs */
    check_true("alpha static baseDef",  cgp_emit_static_default_call_int(&mod, "_w24g_alpha_static_base_default", &alpha, a_base_wp, base_default_ext));
    check_true("big static baseDef",    cgp_emit_static_default_call_int(&mod, "_w24g_big_static_base_default",   &big,   b_base_wp, base_default_ext));
    check_true("alpha dyn baseVal",     cgp_emit_dynamic_wt_call_int(&mod, "_w24g_alpha_dyn_base_val", &alpha, a_base_wp, 1));
    check_true("big dyn baseVal (def)", cgp_emit_dynamic_wt_call_int(&mod, "_w24g_big_dyn_base_val",   &big,   b_base_wp, 1));

    check_true("write obj", cg_mod_write_obj(&mod, obj_path, CG_PLAT_MACOS));
    cg_mod_free(&mod);
    #undef mod
    free(mod_p);
    return true;
}

int main(int argc, char **argv) {
    const char *obj_path = (argc > 1) ? argv[1] : "w24g_mod.o";
    test_word_table_mangling();
    check_true("emit_test_module", emit_test_module(obj_path));
    printf("PASS test_wave24g: %d checks, emitted %s\n", g_checks, obj_path);
    return 0;
}
