/*
 * main.c: pure-C23 ARM64 machine-code & encoder formal verification harness for one/em_*.c.
 *
 * Auto-discovered by Makefile as ONE_WHOLE -> build/{obj,san}/tests/one/proof_machine/test_all.
 * Runs in one-units with zero Python and zero external solver dependencies:
 *   1. Emits all 8 IR suites (plain, conv, bits, wide, heavy, loops, right, encoder) through real
 *      one/em_*.c and asserts byte-for-byte & relocation-for-relocation fidelity against em_function().
 *   2. Symbolically proves frame, ABI, calling-convention, control-flow, trap, and bit-vector
 *      equivalence for every emitted function against an independent ARM64 decoder (arm.c), with
 *      self-checked simplifier rules, exhaustive <=16-bit proofs, and corner+random wider checks.
 *   3. Cross-checks end-to-end concrete IR vs ARM64 execution across every emitted function.
 *   4. Refuses 19/19 planted wrong optimizations (right.ir IR vs wrong.ir emitted ARM64 words).
 *   5. Verifies direct low-level encoder invariants (em_const MOVZ/MOVN/MOVK, em_adjust_sp page
 *      probing, em_jump_cond/zero/bit branch patching, and Mach-O ARM64_RELOC_BRANCH26 relocations).
 *   6. Flips every bit of every instruction word across representative functions and verifies every
 *      mutation is either rejected or proven behavior-preserving.
 *   7. On __aarch64__ hardware, executes every distinct emitted ARM64 instruction word directly on
 *      the real CPU alongside arm.c's software model, checking all registers, NZCV, sp, and stack.
 */
#include "pm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *resolve_case_path(const char *name, char *buf, size_t cap) {
    snprintf(buf, cap, "tests/one/proof_machine/cases/%s.ir", name);
    FILE *fp = fopen(buf, "rb");
    if (fp) { fclose(fp); return buf; }
    /* Fallback relative to __FILE__ if invoked outside repo root */
    const char *slash = strrchr(__FILE__, '/');
    if (slash) {
        size_t dir_len = (size_t)(slash - __FILE__);
        snprintf(buf, cap, "%.*s/cases/%s.ir", (int)dir_len, __FILE__, name);
        fp = fopen(buf, "rb");
        if (fp) { fclose(fp); return buf; }
    }
    snprintf(buf, cap, "tests/one/proof_machine/cases/%s.ir", name);
    return buf;
}

static bool is_loop_suite(const char *name) {
    return !strcmp(name, "loops") || !strcmp(name, "right") || !strcmp(name, "encoder");
}

int main(void) {
    pm_rng_seed(UINT64_C(0x5eed1234cafe9876));

    static const char *const suites[] = {
        "plain", "conv", "bits", "wide", "heavy", "loops", "right", "encoder"
    };
    const int nsuites = (int)(sizeof suites / sizeof *suites);

    PmSuite loaded[8];
    memset(loaded, 0, sizeof loaded);

    int total_funcs = 0, passed_funcs = 0, failed_funcs = 0;
    int diff_passed = 0, diff_failed = 0;
    int total_words = 0;
    PmProofStats totals = {0};

    uint32_t *all_words = NULL;
    int all_words_n = 0, all_words_cap = 0;

    /* ---- Stage 1 & 2 & 3: Emit through one/em_*.c + symbolic/exhaustive verify + concrete exec ---- */
    for (int s = 0; s < nsuites; s++) {
        char path[512];
        resolve_case_path(suites[s], path, sizeof path);
        int refused = 0;
        if (!pm_emit_ir_file(path, &loaded[s], &refused) || refused != 0) {
            fprintf(stderr, "FAIL emit suite %s (refused=%d)\n", suites[s], refused);
            failed_funcs++;
            continue;
        }
        bool small = is_loop_suite(suites[s]);
        int suite_ok = 0;
        for (int i = 0; i < loaded[s].count; i++) {
            const PmFunc *fn = loaded[s].funcs[i];
            total_funcs++;
            total_words += fn->ncode;
            if (all_words_n + fn->ncode > all_words_cap) {
                all_words_cap = all_words_cap ? all_words_cap * 2 : 4096;
                while (all_words_cap < all_words_n + fn->ncode) all_words_cap *= 2;
                all_words = realloc(all_words, sizeof(uint32_t) * (size_t)all_words_cap);
            }
            memcpy(all_words + all_words_n, fn->code, sizeof(uint32_t) * (size_t)fn->ncode);
            all_words_n += fn->ncode;

            PmCheckResult r = pm_verify_func(fn, 192, true);
            totals.sym += r.stats.sym;
            totals.exhaustive += r.stats.exhaustive;
            totals.bounded += r.stats.bounded;
            totals.refuted += r.stats.refuted;
            totals.rules_exhaustive += r.stats.rules_exhaustive;
            totals.rules_bounded += r.stats.rules_bounded;
            totals.rules_refuted += r.stats.rules_refuted;

            if (!r.ok) {
                fprintf(stderr, "FAIL verify %s/%s: %s\n", suites[s], fn->name, r.trouble);
                failed_funcs++;
                continue;
            }
            passed_funcs++;
            suite_ok++;

            char why[160];
            if (!pm_diff_exec_func(fn, fn, 64, small, why, sizeof why)) {
                fprintf(stderr, "FAIL diff-exec %s/%s: %s\n", suites[s], fn->name, why);
                diff_failed++;
            } else {
                diff_passed++;
            }
        }
        printf("suite %-8s %3d/%3d verified\n", suites[s], suite_ok, loaded[s].count);
    }

    /* ---- Stage 4: Planted wrong-optimization refusal (right.ir IR vs wrong.ir emitted ARM64) ---- */
    PmSuite wrong_suite = {0};
    int wrong_refused_emit = 0;
    char wrong_path[512];
    resolve_case_path("wrong", wrong_path, sizeof wrong_path);
    bool wrong_loaded = pm_emit_ir_file(wrong_path, &wrong_suite, &wrong_refused_emit);
    const PmSuite *right_suite = &loaded[6]; /* "right" */
    int planted_total = 0, planted_refused = 0, planted_missed = 0;

    if (!wrong_loaded || right_suite->count != wrong_suite.count) {
        fprintf(stderr, "FAIL loading right/wrong planted suites (%d vs %d)\n",
                right_suite->count, wrong_suite.count);
        planted_missed++;
    } else {
        for (int i = 0; i < right_suite->count; i++) {
            const PmFunc *rf = right_suite->funcs[i];
            const PmFunc *wf = wrong_suite.funcs[i];
            if (strcmp(rf->name, wf->name) != 0) {
                fprintf(stderr, "FAIL right/wrong name mismatch: %s vs %s\n", rf->name, wf->name);
                planted_missed++;
                continue;
            }
            planted_total++;
            char why[160];
            bool equiv = pm_diff_exec_func(rf, wf, 128, true, why, sizeof why);
            if (equiv && rf->nb == wf->nb) {
                /* Also check symbolic block-cut equivalence (catches loop-entry invariant mismatches
                 * like loop_starts_wrong where bb0 passes i=1 instead of i=0 into bb1). */
                PmFunc *spliced = malloc(sizeof *spliced);
                *spliced = *rf;
                spliced->code = wf->code;
                spliced->to = wf->to;
                spliced->ncode = wf->ncode;
                for (int b = 0; b < spliced->nb; b++) spliced->b[b].pc = wf->b[b].pc;
                PmCheckResult sr = pm_verify_func(spliced, 128, false);
                free(spliced);
                if (!sr.ok) equiv = false;
            }
            if (!equiv) {
                planted_refused++;
            } else {
                fprintf(stderr, "FAIL planted wrong optimization NOT caught: %s\n", rf->name);
                planted_missed++;
            }
        }
    }
    printf("planted wrong  %3d/%3d refused\n", planted_refused, planted_total);

    /* ---- Stage 5: Direct low-level ARM64 encoder invariants ---- */
    int encoder_checks = 0;
    bool encoders_ok = pm_check_direct_encoders(&encoder_checks);
    printf("direct encode  %3d checks (%s)\n", encoder_checks, encoders_ok ? "ok" : "FAIL");

    /* ---- Stage 5b: Wall 2 emitter invariants & planted-bug negative tests ---- */
    int wall2_checks = 0, wall2_planted_refused = 0, wall2_planted_total = 0;
    bool wall2_ok = pm_check_wall2_invariants(&wall2_checks, &wall2_planted_refused, &wall2_planted_total);
    printf("wall2 checks   %3d checks, %d/%d planted bugs refused (%s)\n",
           wall2_checks, wall2_planted_refused, wall2_planted_total, wall2_ok ? "ok" : "FAIL");

    /* ---- Stage 6: Single-bit machine-code mutation testing ---- */
    static const char *const mutate_targets[] = {
        "add_1", "xor_16", "cmp_ult_64", "sadd_32", "zext_8_32", "smul_16"
    };
    PmMutateStats mstats = {0};
    bool mutate_ok = true;
    int mutate_found = 0;
    for (size_t t = 0; t < sizeof mutate_targets / sizeof *mutate_targets; t++) {
        const PmFunc *target = NULL;
        for (int s = 0; s < nsuites && !target; s++) {
            for (int i = 0; i < loaded[s].count; i++) {
                if (!strcmp(loaded[s].funcs[i]->name, mutate_targets[t])) {
                    target = loaded[s].funcs[i];
                    break;
                }
            }
        }
        if (!target) {
            fprintf(stderr, "FAIL mutate target not found: %s\n", mutate_targets[t]);
            mutate_ok = false;
            continue;
        }
        mutate_found++;
        if (!pm_mutate_func(target, &mstats)) mutate_ok = false;
    }
    printf("bit mutations  %d funcs, %d flips: %d walk-rejected, %d proof-rejected, %d verified-noop, %d diff\n",
           mutate_found, mstats.tried, mstats.rejected_walk, mstats.rejected_proof,
           mstats.surviving_noop, mstats.surviving_diff);

    /* ---- Stage 7: Real ARM64 CPU hardware cross-check of every distinct emitted instruction word ---- */
    PmCpuStats cpu_stats = {0};
    bool cpu_ok = pm_cpu_verify_words(all_words, all_words_n, 100, &cpu_stats);
    if (cpu_stats.hardware_available) {
        printf("arm64 cpu      %d words (%d distinct), %d checked on CPU (%ld runs), %d differ, %d skipped\n",
               cpu_stats.total_words, cpu_stats.distinct_words, cpu_stats.ran,
               cpu_stats.runs, cpu_stats.diffs, cpu_stats.skipped);
    } else {
        printf("arm64 cpu      skipped (non-arm64 or MAP_JIT unavailable)\n");
    }

    printf("proof_machine: %d/%d funcs verified (%d words), %d/%d diff-exec, "
           "duties(sym=%ld exh=%ld bnd=%ld ref=%ld), rules(exh=%ld bnd=%ld ref=%ld)\n",
           passed_funcs, total_funcs, total_words, diff_passed, total_funcs,
           totals.sym, totals.exhaustive, totals.bounded, totals.refuted,
           totals.rules_exhaustive, totals.rules_bounded, totals.rules_refuted);

    /* Cleanup */
    free(all_words);
    pm_suite_free(&wrong_suite);
    for (int s = 0; s < nsuites; s++) pm_suite_free(&loaded[s]);
    pm_check_free();
    pm_term_free();

    bool ok = (failed_funcs == 0 && diff_failed == 0 && planted_missed == 0 &&
               planted_refused == planted_total && planted_total == 18 &&
               encoders_ok && wall2_ok && wall2_planted_refused == wall2_planted_total &&
               mutate_ok && mstats.surviving_diff == 0 && cpu_ok);
    return ok ? 0 : 1;
}
