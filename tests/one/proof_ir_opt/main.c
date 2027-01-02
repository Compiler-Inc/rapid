/*
 * main.c: pure-C23 Alive2-style IR Translation Validator harness for one/ir_opt.c.
 *
 * Auto-discovered by Makefile as ONE_WHOLE -> build/{obj,san}/tests/one/proof_ir_opt/test_all.
 * Runs in one-units with zero Python and zero external solver dependencies:
 *   1. Hand-crafted IR suite covering -Onone (IR_OPT_ALL_NONE) and -O/-Osize (IR_OPT_ALL_OPT).
 *   2. 14 baseline + 10 -O planted-bug negative tests proving unsound transforms are rejected.
 *   3. 250 randomized valid IR programs run through -Onone, -O, and -Osize.
 *   4. P08 random_function canonical IR suite run through -Onone, -O, and -Osize.
 */
#include "tv.h"

#include <stdio.h>

static bool check_default_masks(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_NONE);
    bool ok0 = ir_opt_default_mask(w->m) == IR_OPT_ALL_NONE;
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    bool ok1 = ir_opt_default_mask(w->m) == IR_OPT_ALL_OPT;
    tv_set_opt_level(w, ONE_LEVEL_SIZE);
    bool ok2 = ir_opt_default_mask(w->m) == IR_OPT_ALL_OPT;
    bool ok3 = ir_opt_pass_name(IR_OPT_CONST_FOLD)[0] != '\0' &&
               ir_opt_pass_name(IR_OPT_CFG_FOLD)[0] != '\0' &&
               ir_opt_pass_name(IR_OPT_STACK_FWD_DSE)[0] != '\0' &&
               ir_opt_pass_name(IR_OPT_COPY_THREAD)[0] != '\0' &&
               ir_opt_pass_name(IR_OPT_STDLIB_INTRIN)[0] != '\0' &&
               ir_opt_pass_name(IR_OPT_INLINE)[0] != '\0';
    world_free(w);
    if (!(ok0 && ok1 && ok2 && ok3)) {
        fprintf(stderr, "FAIL default masks / pass names (%d %d %d %d)\n", ok0, ok1, ok2, ok3);
        return false;
    }
    return true;
}

static void print_stats(const char *label, const TvSuiteStats *s, bool show_idem) {
    if (show_idem) {
        printf("%-18s %3u/%3u verified (%u transformed, %u->%u insts, %u idempotent, sym=%u bv=%u exec=%u)\n",
               label, s->passed, s->total, s->transformed, s->insts_before, s->insts_after,
               s->idempotent_ok, s->sym_proofs, s->bv_checks, s->exec_runs);
    } else {
        printf("%-18s %3u/%3u verified (%u transformed, %u->%u insts, sym=%u bv=%u exec=%u)\n",
               label, s->passed, s->total, s->transformed, s->insts_before, s->insts_after,
               s->sym_proofs, s->bv_checks, s->exec_runs);
    }
}

int main(void) {
    printf("=== proof_ir_opt: Alive2-style IR translation validator for one/ir_opt.c ===\n");

    bool ok_mask = check_default_masks();

    TvSuiteStats hand = {0}, hand_o = {0}, hand_os = {0};
    bool ok_hand = tv_run_handcrafted(&hand);
    print_stats("hand -Onone", &hand, true);
    bool ok_hand_o = tv_run_opt_handcrafted(ONE_LEVEL_SPEED, &hand_o);
    print_stats("hand -O", &hand_o, true);
    bool ok_hand_os = tv_run_opt_handcrafted(ONE_LEVEL_SIZE, &hand_os);
    print_stats("hand -Osize", &hand_os, true);

    uint32_t pb_rejected = 0, pb_total = 0;
    bool ok_pb = tv_run_planted_bugs(&pb_rejected, &pb_total);
    printf("planted (-Onone)   %3u/%3u rejected\n", pb_rejected, pb_total);

    uint32_t opb_rejected = 0, opb_total = 0;
    bool ok_opb = tv_run_opt_planted_bugs(&opb_rejected, &opb_total);
    printf("planted (-O)       %3u/%3u rejected\n", opb_rejected, opb_total);

    TvAliasRaStats ar = {0};
    bool ok_ar = tv_run_alias_and_ra_suite(&ar);
    printf("alias stores       %3u/%3u verified (%u/%u planted rejected)\n",
           ar.alias_passed, ar.alias_total, ar.alias_planted_rejected, ar.alias_planted_total);
    printf("regalloc callee    %3u/%3u verified (%u with homes, %u/%u planted rejected)\n",
           ar.ra_passed, ar.ra_total, ar.ra_with_homes, ar.ra_planted_rejected, ar.ra_planted_total);

    TvArrayOptStats ao = {0};
    bool ok_ao = tv_run_array_opt_suite(&ao);
    printf("array fast-path    %3u/%3u verified (%u/%u planted rejected)\n",
           ao.hand_passed, ao.hand_total, ao.planted_rejected, ao.planted_total);

    TvArrayOptStats lfp = {0};
    bool ok_lfp = tv_run_loop_fp_opt_suite(&lfp);
    printf("loop fp opt        %3u/%3u verified (%u/%u negative refused)\n",
           lfp.hand_passed, lfp.hand_total, lfp.planted_rejected, lfp.planted_total);

    TvArrayOptStats uo = {0};
    bool ok_uo = tv_run_utf8_opt_suite(&uo);
    printf("utf8/loop opt      %3u/%3u verified (%u/%u planted rejected)\n",
           uo.hand_passed, uo.hand_total, uo.planted_rejected, uo.planted_total);

    TvArcOptStats arc = {0};
    bool ok_arc = tv_run_arc_opt_suite(&arc);
    printf("arc opt            %3u/%3u verified (%u/%u planted rejected)\n",
           arc.hand_passed, arc.hand_total, arc.planted_rejected, arc.planted_total);

    TvSpecOptStats so = {0};
    bool ok_so = tv_run_spec_opt_suite(&so);
    printf("spec/loop-fold     %3u/%3u verified (%u/%u planted rejected)\n",
           so.hand_passed, so.hand_total, so.planted_rejected, so.planted_total);

    uint32_t an_passed = 0, an_total = 0;
    bool ok_an = tv_run_analyses_suite(&an_passed, &an_total);
    printf("ir analyses (T1)   %3u/%3u verified\n", an_passed, an_total);
    bool ok_payload = tv_check_payloads();
    printf("boxed payloads     %s\n", ok_payload ? "ok" : "FAILED");
    bool ok_joins = tv_check_joins();
    printf("state joins        %s\n", ok_joins ? "ok" : "FAILED");
    bool ok_cursors = tv_check_cursors();
    printf("cursor guards      %s\n", ok_cursors ? "ok" : "FAILED");
    bool ok_fills = tv_check_fills();
    printf("array fills        %s\n", ok_fills ? "ok" : "FAILED");
    bool ok_windows = tv_check_windows();
    printf("sequence limits    %s\n", ok_windows ? "ok" : "FAILED");
    bool ok_bytes = tv_check_byte_bounds();
    printf("byte view bounds   %s\n", ok_bytes ? "ok" : "FAILED");

    TvArrayOptStats mo = {0};
    bool ok_mo = tv_run_mem_opt_suite(&mo);
    printf("mem2reg/sroa       %3u/%3u verified (%u/%u planted rejected)\n",
           mo.hand_passed, mo.hand_total, mo.planted_rejected, mo.planted_total);

    TvScalarOptStats sco = {0};
    bool ok_sco = tv_run_scalar_opt_suite(&sco);
    printf("scalar ssa opt     %3u/%3u verified (%u/%u planted rejected)\n",
           sco.hand_passed, sco.hand_total, sco.planted_rejected, sco.planted_total);

    TvCfgOptStats co = {0};
    bool ok_co = tv_run_cfg_opt_suite(&co);
    printf("cfg/mem opt        %3u/%3u verified (%u/%u planted rejected)\n",
           co.hand_passed, co.hand_total, co.planted_rejected, co.planted_total);

    TvArrayOptStats lo = {0};
    bool ok_lo = tv_run_loop_opt_suite(&lo);
    printf("loop pipeline      %3u/%3u verified (%u/%u negative refused)\n",
           lo.hand_passed, lo.hand_total, lo.planted_rejected, lo.planted_total);

    TvIpoOptStats ipo = {0};
    bool ok_ipo = tv_run_ipo_opt_suite(&ipo);
    printf("ipo opt            %3u/%3u verified (%u/%u planted rejected)\n",
           ipo.hand_passed, ipo.hand_total, ipo.planted_rejected, ipo.planted_total);

    TvSuiteStats rnd = {0}, rnd_o = {0}, rnd_os = {0};
    bool ok_rnd = tv_run_random_suite(250, UINT64_C(0x5eed2026cafe1234), &rnd);
    print_stats("random -Onone", &rnd, false);
    bool ok_rnd_o = tv_run_random_suite_opt(250, UINT64_C(0x5eed2026cafe5678), ONE_LEVEL_SPEED, &rnd_o);
    print_stats("random -O", &rnd_o, false);
    bool ok_rnd_os = tv_run_random_suite_opt(250, UINT64_C(0x5eed2026cafe5678), ONE_LEVEL_SIZE, &rnd_os);
    print_stats("random -Osize", &rnd_os, false);

    TvSuiteStats p08 = {0}, p08_o = {0}, p08_os = {0};
    bool ok_p08 = tv_run_p08_random_suite(400, UINT64_C(0x1), &p08);
    print_stats("p08 -Onone", &p08, false);
    bool ok_p08_o = tv_run_p08_random_suite_opt(400, UINT64_C(0x1), ONE_LEVEL_SPEED, &p08_o);
    print_stats("p08 -O", &p08_o, false);
    bool ok_p08_os = tv_run_p08_random_suite_opt(400, UINT64_C(0x1), ONE_LEVEL_SIZE, &p08_os);
    print_stats("p08 -Osize", &p08_os, false);

    bool non_vacuous = hand.transformed > 0 && hand_o.transformed > 0 && hand_os.transformed > 0 &&
                       rnd.transformed > 0 && rnd_o.transformed > 0 && rnd_os.transformed > 0 &&
                       p08.total > 0 && p08_o.total > 0 && p08_os.total > 0;
    bool ok = ok_mask && ok_payload && ok_joins && ok_cursors && ok_fills && ok_windows && ok_bytes &&
              ok_hand && ok_hand_o && ok_hand_os &&
              ok_pb && ok_opb && ok_ar && ok_ao && ok_lfp && ok_uo && ok_arc && ok_so && ok_an &&
              ok_mo && ok_sco && ok_co && ok_lo && ok_ipo &&
              ok_rnd && ok_rnd_o && ok_rnd_os &&
              ok_p08 && ok_p08_o && ok_p08_os && non_vacuous;
    printf("proof_ir_opt: %s (hand=%u/%u opt_hand=%u/%u osize_hand=%u/%u planted=%u/%u opt_planted=%u/%u alias=%u/%u alias_p=%u/%u ra=%u/%u ra_p=%u/%u arr=%u/%u arr_p=%u/%u lfp=%u/%u lfp_p=%u/%u utf8=%u/%u utf8_p=%u/%u arc=%u/%u arc_p=%u/%u spec=%u/%u spec_p=%u/%u an=%u/%u mem=%u/%u mem_p=%u/%u sc=%u/%u sc_p=%u/%u cfg=%u/%u cfg_p=%u/%u lp=%u/%u lp_p=%u/%u ipo=%u/%u ipo_p=%u/%u rnd=%u/%u rnd_o=%u/%u rnd_os=%u/%u p08=%u/%u p08_o=%u/%u p08_os=%u/%u)\n",
           ok ? "PASS" : "FAIL",
           hand.passed, hand.total, hand_o.passed, hand_o.total, hand_os.passed, hand_os.total,
           pb_rejected, pb_total, opb_rejected, opb_total,
           ar.alias_passed, ar.alias_total, ar.alias_planted_rejected, ar.alias_planted_total,
           ar.ra_passed, ar.ra_total, ar.ra_planted_rejected, ar.ra_planted_total,
           ao.hand_passed, ao.hand_total, ao.planted_rejected, ao.planted_total,
           lfp.hand_passed, lfp.hand_total, lfp.planted_rejected, lfp.planted_total,
           uo.hand_passed, uo.hand_total, uo.planted_rejected, uo.planted_total,
           arc.hand_passed, arc.hand_total, arc.planted_rejected, arc.planted_total,
           so.hand_passed, so.hand_total, so.planted_rejected, so.planted_total,
           an_passed, an_total,
           mo.hand_passed, mo.hand_total, mo.planted_rejected, mo.planted_total,
           sco.hand_passed, sco.hand_total, sco.planted_rejected, sco.planted_total,
           co.hand_passed, co.hand_total, co.planted_rejected, co.planted_total,
           lo.hand_passed, lo.hand_total, lo.planted_rejected, lo.planted_total,
           ipo.hand_passed, ipo.hand_total, ipo.planted_rejected, ipo.planted_total,
           rnd.passed, rnd.total, rnd_o.passed, rnd_o.total, rnd_os.passed, rnd_os.total,
           p08.passed, p08.total, p08_o.passed, p08_o.total, p08_os.passed, p08_os.total);
    return ok ? 0 : 1;
}
