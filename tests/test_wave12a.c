/*
 * test_wave12a.c — Direct arm64 Mach-O emitter test driver for Wave-12A:
 *   1. Dictionary<K, V>:
 *        [String: Int], [String: String], [String: Bool], [String: Double],
 *        [Int: Int], [Int: String]
 *   2. Set<T>:
 *        Set<Int>, Set<String>
 *   3. Result<Success, Failure>:
 *        Result<Int, MyError>, Result<String, MyError>
 *        (exact Swift 6.4.4 layout, runtime metadata, .success/.failure,
 *         switch extraction, and .get() throwing via x21 swifterror ABI!)
 *   4. Multi-parameter generic monomorphizer:
 *        struct Pair<A, B>   (Pair_IS, Pair_DB, Pair_SS)
 *        enum Either<L, R>   (Either_IS, Either_ID, Either_BI)
 *        transform<A, B>     (Int->String, String->Int, Double->Bool)
 *        maxOf<T: Comparable> (Int, Double w/ NaN, String)
 *        isEqual<T: Equatable> (Int, Double w/ NaN, Bool, String)
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"
#include "../src/codegen_generics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Emit a Swift 6.4.4 Error conformance descriptor + witness table + lazy accessor
 * for a module nominal enum/struct `type_name` using stdlib default Error witnesses. */
static void emit_error_conformance(CgModule *mod, const char *type_name, char kind_ch,
                                   const char *out_wt_acc_sym, size_t acc_cap,
                                   const char *out_mc_sym, size_t mc_cap,
                                   char *acc_buf, char *mc_buf) {
    (void)out_wt_acc_sym; (void)out_mc_sym;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;

    char mn_sym[CG_SYM_CAP], n_sym[CG_SYM_CAP];
    char wt_dom[CG_SYM_CAP], wt_code[CG_SYM_CAP], wt_ui[CG_SYM_CAP], wt_emb[CG_SYM_CAP];
    char wl_sym[CG_SYM_CAP], wp_sym[CG_SYM_CAP], wl_cache[CG_SYM_CAP];

    cg_mangle_type_nominal(mn_sym, sizeof(mn_sym), mod->module_name, type_name, kind_ch, "Mn");
    cg_mangle_type_nominal(n_sym,  sizeof(n_sym),  mod->module_name, type_name, kind_ch, "N");
    snprintf(mc_buf, mc_cap, "_$s%zu%s%zu%s%c_ErrorMc",
             strlen(mod->module_name), mod->module_name, strlen(type_name), type_name, kind_ch);
    snprintf(acc_buf, acc_cap, "_$s%zu%s%zu%s%c_ErrorWl",
             strlen(mod->module_name), mod->module_name, strlen(type_name), type_name, kind_ch);
    snprintf(wl_cache, sizeof(wl_cache), "_$s%zu%s%zu%s%c_ErrorWL",
             strlen(mod->module_name), mod->module_name, strlen(type_name), type_name, kind_ch);
    snprintf(wp_sym, sizeof(wp_sym), "_$s%zu%s%zu%s%c_ErrorWP",
             strlen(mod->module_name), mod->module_name, strlen(type_name), type_name, kind_ch);
    snprintf(wt_dom,  sizeof(wt_dom),  "_$s%s_err_domain", type_name);
    snprintf(wt_code, sizeof(wt_code), "_$s%s_err_code", type_name);
    snprintf(wt_ui,   sizeof(wt_ui),   "_$s%s_err_userInfo", type_name);
    snprintf(wt_emb,  sizeof(wt_emb),  "_$s%s_err_embedded", type_name);

    /* Default Error witness thunks: each forwards (x0=meta, x1=wt, x20=self) to stdlib extension. */
    const char *thunks[4] = { wt_dom, wt_code, wt_ui, wt_emb };
    const char *targets[4] = {
        "_$ss5ErrorPsE7_domainSSvg",
        "_$ss5ErrorPsE5_codeSivg",
        "_$ss5ErrorPsE9_userInfoyXlSgvg",
        "_$ss5ErrorPsE19_getEmbeddedNSErroryXlSgyF",
    };
    for (int i = 0; i < 4; i++) {
        cg_emit_align_text(mod);
        me_def_here(m, thunks[i], tx, false, false, false);
        me_emit_b(m, tx, targets[i]);
    }

    /* GOT slots for Error protocol descriptor and requirement descriptors */
    char got_mp[CG_SYM_CAP], got_dom[CG_SYM_CAP], got_code[CG_SYM_CAP], got_ui[CG_SYM_CAP], got_emb[CG_SYM_CAP];
    cg_emit_got_slot(mod, "_$ss5ErrorMp", got_mp, sizeof(got_mp));
    cg_emit_got_slot(mod, "_$ss5ErrorP7_domainSSvgTq", got_dom, sizeof(got_dom));
    cg_emit_got_slot(mod, "_$ss5ErrorP5_codeSivgTq", got_code, sizeof(got_code));
    cg_emit_got_slot(mod, "_$ss5ErrorP9_userInfoyXlSgvgTq", got_ui, sizeof(got_ui));
    cg_emit_got_slot(mod, "_$ss5ErrorP19_getEmbeddedNSErroryXlSgyFTq", got_emb, sizeof(got_emb));

    /* Protocol conformance descriptor (flags=0x00000000: static/non-resilient, direct witness table?
     * Even simpler: flags=0x00030000 matching swift-frontend with 4 witness entries + direct witness table!). */
    me_align(m, mod->secs.constg_swiftt, 2);
    me_def_here(m, mc_buf, mod->secs.constg_swiftt, true, false, false);
    me_emit_rel32(m, mod->secs.constg_swiftt, got_mp, mc_buf, 1); /* indirect protocol descriptor */
    me_emit_rel32(m, mod->secs.constg_swiftt, mn_sym, mc_buf, -4);
    me_emit_u32(m, mod->secs.constg_swiftt, 0); /* witness table pointer (0 = generic/instantiated via table below) */
    me_emit_u32(m, mod->secs.constg_swiftt, 0x00000000u); /* non-generic flags */
    /* Replace witness table slot at offset +8 with direct WP symbol below: */
    me_align(m, mod->secs.data_const, 3);
    me_def_here(m, wp_sym, mod->secs.data_const, true, false, false);
    me_emit_ptr(m, mod->secs.data_const, mc_buf);
    me_emit_ptr(m, mod->secs.data_const, wt_dom);
    me_emit_ptr(m, mod->secs.data_const, wt_code);
    me_emit_ptr(m, mod->secs.data_const, wt_ui);
    me_emit_ptr(m, mod->secs.data_const, wt_emb);

    /* Patch conformance descriptor flags/entries cleanly into a separate clean section record */
    /* Actually, rewrite the last 16 bytes directly: */
    MeSec *cs = &m->secs[mod->secs.constg_swiftt];
    size_t mc_off = m->syms[me_find_sym(m, mc_buf)].sec_off;
    /* Re-emit clean static conformance descriptor with direct WP rel32 at +8 */
    cs->len = mc_off;
    /* Drop the last 3 relocs we just pushed at mc_off+0..15 */
    while (cs->nrels > 0 && cs->rels[cs->nrels - 1].r_address >= (int32_t)mc_off) {
        cs->nrels--;
    }
    me_def(m, mc_buf, mod->secs.constg_swiftt, mc_off, true, false, false);
    me_emit_rel32(m, mod->secs.constg_swiftt, got_mp, mc_buf, 1);  /* +0: Error protocol descriptor (indirect) */
    me_emit_rel32(m, mod->secs.constg_swiftt, mn_sym, mc_buf, -4); /* +4: MyError nominal descriptor */
    me_emit_rel32(m, mod->secs.constg_swiftt, wp_sym, mc_buf, -8); /* +8: direct witness table */
    me_emit_u32(m, mod->secs.constg_swiftt, 0);                    /* +12: flags = 0 (static, direct WP) */

    /* Register in __swift5_proto so Swift `as? MyError` / `catch` finds the conformance dynamically! */
    char proto_sym[CG_SYM_CAP];
    snprintf(proto_sym, sizeof(proto_sym), "l_proto_%s_Error", type_name);
    me_align(m, mod->secs.proto, 2);
    me_def_here(m, proto_sym, mod->secs.proto, false, false, false);
    me_emit_rel32(m, mod->secs.proto, mc_buf, proto_sym, 0);

    /* Lazy witness table cache & accessor returning wp_sym */
    (void)wl_sym; (void)wl_cache; (void)n_sym; (void)got_dom; (void)got_code; (void)got_ui; (void)got_emb;
    cg_emit_align_text(mod);
    me_def_here(m, acc_buf, tx, true, false, false);
    me_emit_adr_sym(m, tx, 0, wp_sym);
    me_emit_u32(m, tx, 0xD65F03C0u); /* ret */
}

static bool build_module(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "Wave12AMod");

    /* ----------------------------------------------------------------
     * 1. Dictionary<K, V> (6 specializations)
     * ---------------------------------------------------------------- */
    CgGenType t_i = cg_gty_int();
    CgGenType t_d = cg_gty_double();
    CgGenType t_b = cg_gty_bool();
    CgGenType t_s = cg_gty_string();

    if (!cg_emit_dict_bundle(&mod, "_w12a_dsi", &t_s, &t_i)) return false;
    if (!cg_emit_dict_bundle(&mod, "_w12a_dss", &t_s, &t_s)) return false;
    if (!cg_emit_dict_bundle(&mod, "_w12a_dsb", &t_s, &t_b)) return false;
    if (!cg_emit_dict_bundle(&mod, "_w12a_dsd", &t_s, &t_d)) return false;
    if (!cg_emit_dict_bundle(&mod, "_w12a_dii", &t_i, &t_i)) return false;
    if (!cg_emit_dict_bundle(&mod, "_w12a_dis", &t_i, &t_s)) return false;

    /* ----------------------------------------------------------------
     * 2. Set<T> (2 specializations)
     * ---------------------------------------------------------------- */
    if (!cg_emit_set_bundle(&mod, "_w12a_si", &t_i)) return false;
    if (!cg_emit_set_bundle(&mod, "_w12a_ss", &t_s)) return false;

    /* ----------------------------------------------------------------
     * 3. MyError + Result<Int, MyError> + Result<String, MyError>
     * ---------------------------------------------------------------- */
    CgEnumDesc my_err = {0};
    my_err.name = "MyError";
    my_err.is_equatable = true;
    my_err.is_hashable = true;
    my_err.is_public = true;
    my_err.ncases = 3;
    my_err.cases[0].name = "notFound"; my_err.cases[0].has_payload = false;
    my_err.cases[1].name = "badValue"; my_err.cases[1].has_payload = true; my_err.cases[1].payload_ty = cg_ty_int();
    my_err.cases[2].name = "msg";      my_err.cases[2].has_payload = true; my_err.cases[2].payload_ty = cg_ty_string();
    int err_idx = cg_mod_add_enum(&mod, &my_err);
    if (err_idx < 0 || !cg_emit_enum(&mod, err_idx)) return false;

    char err_acc[CG_SYM_CAP], err_mc[CG_SYM_CAP];
    emit_error_conformance(&mod, "MyError", 'O', err_acc, sizeof(err_acc), err_mc, sizeof(err_mc), err_acc, err_mc);

    char err_n_sym[CG_SYM_CAP];
    cg_mangle_type_nominal(err_n_sym, sizeof(err_n_sym), mod.module_name, "MyError", 'O', "N");

    CgGenType t_err = cg_gty_value("10Wave12AMod7MyErrorO",
                                   mod.enums[err_idx].size,
                                   mod.enums[err_idx].align,
                                   !mod.enums[err_idx].is_nontrivial,
                                   err_n_sym,
                                   NULL);
    t_err.error_wt_acc_sym = err_acc;
    t_err.error_mc_sym = err_mc;

    if (!cg_emit_result_bundle(&mod, "_w12a_res_i", &t_i, &t_err)) return false;
    if (!cg_emit_result_bundle(&mod, "_w12a_res_s", &t_s, &t_err)) return false;

    /* Helper: emit C-ABI wrapper to construct MyError values (notFound=2, badValue=0, msg=1)
     * and destroy MyError, plus call Result.get() throws via real x21 swifterror! */
    {
        MeBuilder *m = &mod.me;
        int tx = mod.secs.text;

        /* uint32_t w12a_err_tag(const void *e) */
        cg_emit_align_text(&mod);
        me_def_here(m, "_w12a_err_tag", tx, true, false, false);
        me_emit_u32(m, tx, 0xA9BF7BFDu); /* stp x29, x30, [sp, #-16]! */
        me_emit_u32(m, tx, 0x910003FDu);
        me_emit_adr_sym(m, tx, 8, err_n_sym);
        me_emit_u32(m, tx, 0xF85F8108u); /* ldur x8, [x8, #-8] */
        me_emit_u32(m, tx, me_ldr_x_imm(8, 8, 88));
        me_emit_u32(m, tx, 0xD63F0100u); /* blr x8 */
        me_emit_u32(m, tx, 0xA8C17BFDu); /* ldp x29, x30, [sp], #16 */
        me_emit_u32(m, tx, 0xD65F03C0u);

        /* void w12a_err_destroy(void *e) */
        cg_emit_align_text(&mod);
        me_def_here(m, "_w12a_err_destroy", tx, true, false, false);
        me_emit_u32(m, tx, 0xA9BF7BFDu);
        me_emit_u32(m, tx, 0x910003FDu);
        me_emit_adr_sym(m, tx, 1, err_n_sym);
        me_emit_u32(m, tx, 0xF85F8028u); /* ldur x8, [x1, #-8] */
        me_emit_u32(m, tx, me_ldr_x_imm(8, 8, 8));
        me_emit_u32(m, tx, 0xD63F0100u);
        me_emit_u32(m, tx, 0xA8C17BFDu);
        me_emit_u32(m, tx, 0xD65F03C0u);

        /* void w12a_res_destroy_i(void *r) — destroys Result<Int, MyError> via runtime VWT */
        const char *res_d_syms[2] = { "_w12a_res_i_destroy", "_w12a_res_s_destroy" };
        const char *res_m_syms[2] = { "_w12a_res_i_meta",    "_w12a_res_s_meta" };
        for (int i = 0; i < 2; i++) {
            cg_emit_align_text(&mod);
            me_def_here(m, res_d_syms[i], tx, true, false, false);
            me_emit_u32(m, tx, 0xD10083FFu); /* sub sp, sp, #32 */
            me_emit_u32(m, tx, 0xF90003F3u); /* str x19, [sp] */
            me_emit_u32(m, tx, 0xA9017BFDu); /* stp x29, x30, [sp, #16] */
            me_emit_u32(m, tx, 0x910043FDu);
            me_emit_u32(m, tx, me_mov_x(19, 0));
            me_emit_bl(m, tx, res_m_syms[i]);
            me_emit_u32(m, tx, me_mov_x(1, 0));
            me_emit_u32(m, tx, me_mov_x(0, 19));
            me_emit_u32(m, tx, 0xF85F8028u); /* ldur x8, [x1, #-8] */
            me_emit_u32(m, tx, me_ldr_x_imm(8, 8, 8));
            me_emit_u32(m, tx, 0xD63F0100u);
            me_emit_u32(m, tx, 0xA9417BFDu);
            me_emit_u32(m, tx, 0xF94003F3u); /* ldr x19, [sp] */
            me_emit_u32(m, tx, 0x910083FFu);
            me_emit_u32(m, tx, 0xD65F03C0u);
        }

        /* void w12a_res_i_get_c(const void *r, int64_t *out_val, void **out_err)
         * Calls Swift-ABI throwing `_w12a_res_i_get_throws` with x21 swifterror! */
        const char *get_c[2] = { "_w12a_res_i_get_c", "_w12a_res_s_get_c" };
        const char *get_t[2] = { "_w12a_res_i_get_throws", "_w12a_res_s_get_throws" };
        for (int i = 0; i < 2; i++) {
            cg_emit_align_text(&mod);
            me_def_here(m, get_c[i], tx, true, false, false);
            me_emit_u32(m, tx, 0xD10103FFu); /* sub sp, sp, #64 */
            me_emit_u32(m, tx, 0xA90057F4u); /* stp x20, x21, [sp, #0] */
            me_emit_u32(m, tx, 0xF9000BF3u); /* str x19, [sp, #16] */
            me_emit_u32(m, tx, 0xA9037BFDu); /* stp x29, x30, [sp, #48] */
            me_emit_u32(m, tx, 0x9100C3FDu);
            me_emit_u32(m, tx, me_mov_x(8, 1));   /* out_val */
            me_emit_u32(m, tx, me_mov_x(19, 2));  /* out_err */
            me_emit_u32(m, tx, me_movz_x(21, 0)); /* swifterror = NULL on entry */
            me_emit_bl(m, tx, get_t[i]);
            me_emit_u32(m, tx, me_str_x_imm(21, 19, 0)); /* store thrown Error (or NULL) */
            me_emit_u32(m, tx, 0xA9437BFDu);
            me_emit_u32(m, tx, 0xF9400BF3u);
            me_emit_u32(m, tx, 0xA94057F4u);
            me_emit_u32(m, tx, 0x910103FFu);
            me_emit_u32(m, tx, 0xD65F03C0u);
        }

        /* void w12a_error_release(void *err_obj) — releases Error existential box via swift_errorRelease */
        cg_emit_align_text(&mod);
        me_def_here(m, "_w12a_error_release", tx, true, false, false);
        me_emit_b(m, tx, "_swift_errorRelease");

        /* uint32_t w12a_get_tag(const void *n_sym, const void *p) -> generic tag helper for Pair/Either */
        (void)0;
    }

    /* ----------------------------------------------------------------
     * 4. Multi-parameter generic monomorphizer
     * ---------------------------------------------------------------- */
    if (!cg_emit_generic_pair_spec(&mod, "Pair_IS", &t_i, &t_s, true, true)) return false;
    if (!cg_emit_generic_pair_spec(&mod, "Pair_DB", &t_d, &t_b, true, true)) return false;
    if (!cg_emit_generic_pair_spec(&mod, "Pair_SS", &t_s, &t_s, true, true)) return false;

    if (!cg_emit_generic_either_spec(&mod, "Either_IS", &t_i, &t_s, true, true)) return false;
    if (!cg_emit_generic_either_spec(&mod, "Either_ID", &t_i, &t_d, true, true)) return false;
    if (!cg_emit_generic_either_spec(&mod, "Either_BI", &t_b, &t_i, true, true)) return false;

    if (!cg_emit_generic_transform_fn(&mod, "_w12a_transform_is", &t_i, &t_s)) return false;
    if (!cg_emit_generic_transform_fn(&mod, "_w12a_transform_si", &t_s, &t_i)) return false;
    if (!cg_emit_generic_transform_fn(&mod, "_w12a_transform_db", &t_d, &t_b)) return false;

    if (!cg_emit_generic_max_of_fn(&mod, "_w12a_max_i", &t_i)) return false;
    if (!cg_emit_generic_max_of_fn(&mod, "_w12a_max_d", &t_d)) return false;
    if (!cg_emit_generic_max_of_fn(&mod, "_w12a_max_s", &t_s)) return false;

    if (!cg_emit_generic_is_equal_fn(&mod, "_w12a_eq_i", &t_i)) return false;
    if (!cg_emit_generic_is_equal_fn(&mod, "_w12a_eq_d", &t_d)) return false;
    if (!cg_emit_generic_is_equal_fn(&mod, "_w12a_eq_b", &t_b)) return false;
    if (!cg_emit_generic_is_equal_fn(&mod, "_w12a_eq_s", &t_s)) return false;

    /* Helper: emit w12a_res_i_get_throws_swift / w12a_res_s_get_throws_swift is already
     * exported cleanly as _w12a_res_i_get_throws & _w12a_res_s_get_throws! */

    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    CgPlatform plat = CG_PLAT_MACOS;
    const char *out_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            i++;
            if (strcmp(argv[i], "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else if (strcmp(argv[i], "macos") == 0) plat = CG_PLAT_MACOS;
            else { fprintf(stderr, "unknown platform: %s\n", argv[i]); return 2; }
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        }
    }
    if (!out_path) { fprintf(stderr, "usage: %s --platform macos|ios-simulator --out FILE\n", argv[0]); return 2; }
    if (!build_module(out_path, plat)) { fprintf(stderr, "build_module failed\n"); return 1; }
    printf("emitted %s (platform=%d)\n", out_path, (int)plat);
    return 0;
}
