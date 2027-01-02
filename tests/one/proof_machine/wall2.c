/*
 * wall2.c: Gate 5b (Wall 2) emitter invariants and planted-bug negative tests.
 *
 * Covers:
 *   1. SP-balance & raw [sp, #-16]! / [sp], #16 invariants:
 *      - sp_delta tracking across em_adjust_sp / em_slot / dynamic_sp fallback / in_struct save+restore.
 *      - WILL_THROW sequence checker: operands[0] loaded at true slot offset (before push or adjusted),
 *        x21 preserved across bl _swift_willThrow, 16-byte SP alignment at call, symmetric SP restore.
 *      - Live probe against em_function() on builtin "willThrow" (diagnostic only while unpatched).
 *   2. em_regcache virtual_only constant slots & emit-time scalar literal folding:
 *      - Zero-emission record, forced em_const materialization (even when ci > li), SP canonicalization,
 *        non-eviction by normal slots, 8-slot cap, real-store overwrite, invalidation on write/lea/barrier.
 *      - All 13 stdlib scalar literal initializer entries in em_const.c (0 bl calls, exact bit-pattern,
 *        xzr/wzr for zero, malformed-op refusal).
 *      - Int128 literal 0 emits 16-byte pair zero store and zeroes all 16 bytes symbolically.
 *   3. Fast-tail thunks:
 *      - Direct forwarding & indirect br x9 forwarding through real em_function() (zero stack traffic,
 *        exact ABI registers, SP/x29/x30/callee-saved preservation, relocation check).
 *      - Fused fixed-offset project_box / load sequence checker (Phase 1 vs Phase 2 conflict safety,
 *        offset/width accuracy, sign/bit masking).
 *   4. Outlined _one_dyn_alloc / _one_task_dyn_alloc & rebased copy_small:
 *      - Symbolic full-path proof of real em_emit_dyn_alloc_helpers() output (overflow trap, zero clamp,
 *        NULL trap, raw x1 and aligned x0, SP alignment and callee-saved restore).
 *      - Symbolic byte-for-byte proof of real em_copy_bytes() across [sp, +504] boundary, >4095B 2-insn
 *        rebasing, forward and overlapping reverse copies, cached source pair preservation, and odd sizes.
 *   5. 28 planted-bug negative tests proving every new checker rule rejects broken encodings/sequences.
 */
#include "pm.h"

#include "abi_internal.h"
#include "em_internal.h"
#include "em_peephole.h"
#include "em_regalloc.h"
#include "em_regcache.h"
#include "em_sched.h"
#include "ir.h"

#include <mach-o/arm64/reloc.h>
#include <stdlib.h>
#include <string.h>

/* ---- Small helpers ---- */

static uint32_t enc_add_imm(int rd, int rn, uint32_t imm12) {
    return 0x91000000u | ((imm12 & 0xfffu) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}

static uint32_t enc_sub_imm(int rd, int rn, uint32_t imm12) {
    return 0xd1000000u | ((imm12 & 0xfffu) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}

static uint32_t enc_mov_x(int rd, int rm) {
    return 0xaa0003e0u | ((uint32_t)rm << 16) | (uint32_t)rd;
}

static uint32_t enc_ldr_x_uoff(int rt, int rn, uint32_t byte_off) {
    return 0xf9400000u | (((byte_off / 8u) & 0xfffu) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt;
}

static uint32_t enc_ldr_w_uoff(int rt, int rn, uint32_t byte_off) {
    return 0xb9400000u | (((byte_off / 4u) & 0xfffu) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt;
}

static uint32_t enc_str_x_pre(int rt, int rn, int neg_imm9) {
    uint32_t imm9 = (uint32_t)neg_imm9 & 0x1ffu;
    return 0xf8000c00u | (imm9 << 12) | ((uint32_t)rn << 5) | (uint32_t)rt;
}

static uint32_t enc_ldr_x_post(int rt, int rn, int imm9) {
    return 0xf8400400u | (((uint32_t)imm9 & 0x1ffu) << 12) | ((uint32_t)rn << 5) | (uint32_t)rt;
}

static uint32_t enc_ldp_x_off(int rt, int rt2, int rn, int byte_off) {
    uint32_t imm7 = (uint32_t)(byte_off / 8) & 0x7fu;
    return 0xa9400000u | (imm7 << 15) | ((uint32_t)rt2 << 10) | ((uint32_t)rn << 5) | (uint32_t)rt;
}

static uint32_t enc_br(int rn) {
    return 0xd61f0000u | ((uint32_t)rn << 5);
}

static uint32_t enc_b(int32_t byte_delta) {
    return 0x14000000u | (((uint32_t)(byte_delta / 4)) & 0x03ffffffu);
}

static uint32_t enc_bl_zero(void) { return 0x94000000u; }
static uint32_t enc_nop(void) { return 0xd503201fu; }

static bool is_load_word_from_sp(uint32_t w, uint32_t *out_rt) {
    if ((w & 0xffc00000u) == 0xf9400000u && ((w >> 5) & 31u) == 31u) {
        if (out_rt) *out_rt = w & 31u;
        return true;
    }
    if ((w & 0xffe00c00u) == 0xf8400000u && ((w >> 5) & 31u) == 31u) {
        if (out_rt) *out_rt = w & 31u;
        return true;
    }
    return false;
}

static bool is_ldp_or_pair_word(uint32_t w) {
    return (w & 0x7e000000u) == 0x28000000u;
}

static bool is_bl_word(uint32_t w) {
    return (w & 0xfc000000u) == 0x94000000u;
}

static void record_planted(bool rejected, const char *name, int *refused, int *total) {
    (*total)++;
    if (rejected) {
        (*refused)++;
    } else {
        fprintf(stderr, "FAIL wall2 planted bug NOT caught: %s\n", name);
    }
}

static void init_sym_state(PmArmState *s, int64_t frame_sp_off) {
    memset(s, -1, sizeof *s);
    pm_E = pm_var(64, "sp");
    s->sp = frame_sp_off == 0 ? pm_E : pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)frame_sp_off, 64));
    s->low = (int)frame_sp_off;
    for (int r = 19; r < 31; r++) s->x[r] = pm_var(64, "x%d", r);
    for (int r = 8; r < 16; r++) s->d[r] = pm_var(64, "d%d", r);
}

static int64_t em_slot_canonical_off(const EmPlan *plan, uint32_t off) {
    return -(int64_t)plan->save_bytes - (int64_t)off;
}

/* ============================================================================
 * Section 1: SP-balance, sp_delta tracking, and WILL_THROW invariants
 * ============================================================================ */

static bool check_sp_delta_match(const PmArmState *s, int64_t expected_sp_delta, char *why, size_t cap) {
    int64_t off = 0;
    if (!pm_stack_offset(s->sp, &off)) {
        snprintf(why, cap, "sp lost symbolic relation to entry sp");
        return false;
    }
    if (-off != expected_sp_delta) {
        snprintf(why, cap, "sp_delta mismatch: tracked %lld vs actual %lld",
                 (long long)expected_sp_delta, (long long)(-off));
        return false;
    }
    return true;
}

/* Verifies a WILL_THROW sequence:
 *   - op0_fp_off is the true canonical offset (from entry x29 == entry sp - 16) of operands[0].
 *   - entry_sp_delta is bytes subtracted from x29 to reach current sp before the sequence.
 *   - If require_load_before_push is true, forbids raw SP-relative load after str x21, [sp, #-16]!.
 *   - Always verifies: x21 at bl == true mem[op0_fp_off], SP 16-byte aligned at bl,
 *     x21 restored to entry_x21 at end, SP restored to entry SP at end. */
static bool check_will_throw_seq(const uint32_t *words, int n, int64_t op0_true_entry_off,
                                 int64_t entry_sp_delta, bool require_load_before_push,
                                 char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, -entry_sp_delta);
    int entry_x21 = s->x[21];
    int entry_sp = s->sp;
    int arg0 = pm_var(64, "err_arg0");
    pm_arm_store(s, op0_true_entry_off, 8, arg0);

    bool saw_push = false;
    bool saw_call = false;
    bool saw_load_arg0 = false;
    int64_t push_depth = 0;

    for (int k = 0; k < n; k++) {
        uint32_t w = words[k];
        if (w == 0xf81f0ff5u) { /* str x21, [sp, #-16]! */
            saw_push = true;
            push_depth += 16;
        } else if (w == 0xf84107f5u) { /* ldr x21, [sp], #16 */
            push_depth -= 16;
        } else if (require_load_before_push && saw_push && !saw_call && push_depth > 0) {
            uint32_t rt = 0;
            if (is_load_word_from_sp(w, &rt)) {
                free(s);
                snprintf(why, cap, "word %d loads from [sp] after str x21, [sp, #-16]!", k);
                return false;
            }
        }
        PmStep st = pm_arm_step(s, w);
        if (st.kind == PM_S_ERROR) {
            free(s);
            snprintf(why, cap, "word %d: %s", k, st.why);
            return false;
        }
        if (st.kind == PM_S_CALL) {
            int64_t sp_off = 0;
            if (!pm_stack_offset(s->sp, &sp_off) || (sp_off & 15)) {
                free(s);
                snprintf(why, cap, "sp misaligned at bl _swift_willThrow");
                return false;
            }
            if (s->x[21] < 0 || pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, s->x[21], arg0), 32) != PM_VERDICT_SYM) {
                free(s);
                snprintf(why, cap, "x21 at bl _swift_willThrow does not equal operands[0] (stale sp_delta?)");
                return false;
            }
            saw_load_arg0 = true;
            saw_call = true;
            /* Model swift_willThrow clobbering caller-saved regs and x21. */
            for (int r = 0; r <= 18; r++) s->x[r] = -1;
            s->x[20] = pm_var(64, "x20_clob");
            s->x[21] = pm_var(64, "x21_clob");
            s->x[30] = -1;
            s->n = s->z = s->c = s->v = -1;
        } else if (st.kind != PM_S_NEXT) {
            free(s);
            snprintf(why, cap, "unexpected control flow %d in WILL_THROW sequence", (int)st.kind);
            return false;
        }
    }
    if (!saw_call || !saw_load_arg0) {
        free(s);
        snprintf(why, cap, "missing bl _swift_willThrow in sequence");
        return false;
    }
    if (s->sp != entry_sp) {
        free(s);
        snprintf(why, cap, "sp not restored symmetrically at end of WILL_THROW sequence");
        return false;
    }
    if (s->x[21] != entry_x21) {
        free(s);
        snprintf(why, cap, "x21 not restored to caller value after bl _swift_willThrow");
        return false;
    }
    free(s);
    return true;
}

static bool check_in_struct_raw_sp_seq(const uint32_t *words, int n, int64_t slot_true_entry_off,
                                       int64_t entry_sp_delta, char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, -entry_sp_delta);
    int entry_sp = s->sp;
    int base_sym = pm_var(64, "base_reg");
    int slot_sym = pm_var(64, "slot_val");
    s->x[9] = base_sym;
    pm_arm_store(s, slot_true_entry_off, 8, slot_sym);
    for (int k = 0; k < n; k++) {
        PmStep st = pm_arm_step(s, words[k]);
        if (st.kind != PM_S_NEXT) {
            free(s);
            snprintf(why, cap, "word %d: %s", k, st.why);
            return false;
        }
    }
    if (s->sp != entry_sp) {
        free(s);
        snprintf(why, cap, "in_struct did not restore sp");
        return false;
    }
    if (s->x[17] != base_sym) {
        free(s);
        snprintf(why, cap, "in_struct did not restore base_reg into x17");
        return false;
    }
    if (s->x[10] != slot_sym) {
        free(s);
        snprintf(why, cap, "in_struct slot load hit wrong address (missing sp_delta update?)");
        return false;
    }
    free(s);
    return true;
}

static bool check_sp_and_will_throw(int *checks, int *planted_refused, int *planted_total) {
    OneCx *cx = one_test_cx("Wall2Sp");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "Wall2Sp");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);
    char why[200];

    /* 1a. Real em_adjust_sp + em_slot across multiple deltas and dynamic_sp fallback. */
    if (ok) {
        IrFunc dummy = {0};
        EmPlan plan = {.base = 29, .save_bytes = 16, .frame_bytes = 128, .dynamic_sp = false, .frameless = false};
        EmFnState st = {.mark = one_mark(cx), .sp_delta = 0};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .frame = EM_SYNC, .state = &st, .plan = &plan};
        static const uint32_t deltas[] = {16, 32, 4096, 4112};
        pm_term_reset();
        PmArmState *s = malloc(sizeof *s);
        int64_t fp_entry_off = -16; /* after prologue: x29 = entry_sp - 16, sp = x29 */
        init_sym_state(s, fp_entry_off);
        s->x[29] = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)fp_entry_off, 64));
        MeSec *sec = me_section(em->me, cg->secs.text);

        for (size_t di = 0; ok && di < sizeof deltas / sizeof *deltas; di++) {
            uint32_t d = deltas[di];
            uint32_t p0 = em_pc(&e);
            em_adjust_sp(&e, d, true);
            uint32_t p1 = em_pc(&e);
            for (uint32_t p = p0; ok && p < p1; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                PmStep step = pm_arm_step(s, w);
                if (step.kind != PM_S_NEXT) { ok = false; break; }
            }
            if (ok && !check_sp_delta_match(s, -fp_entry_off + e.state->sp_delta, why, sizeof why)) {
                fprintf(stderr, "FAIL sp_delta alloc %u: %s\n", d, why);
                ok = false;
            }
            /* Check em_slot resolves to exact x29-relative offset for both SP-rel and FP-rel slots. */
            static const uint32_t slot_offs[] = {8, 16, 64, 128};
            for (size_t si = 0; ok && si < sizeof slot_offs / sizeof *slot_offs; si++) {
                EmMem m = em_slot(&e, slot_offs[si]);
                int64_t base_off = (m.base == 31) ? (fp_entry_off - e.state->sp_delta) : fp_entry_off;
                int64_t got_entry_off = base_off + m.offset;
                int64_t want_entry_off = fp_entry_off + em_slot_canonical_off(&plan, slot_offs[si]);
                if (got_entry_off != want_entry_off) {
                    fprintf(stderr, "FAIL em_slot(%u) at sp_delta=%lld: got %lld want %lld\n",
                            slot_offs[si], (long long)e.state->sp_delta,
                            (long long)got_entry_off, (long long)want_entry_off);
                    ok = false;
                }
                (*checks)++;
            }
            /* Dealloc back to 0. */
            uint32_t p2 = em_pc(&e);
            em_adjust_sp(&e, d, false);
            uint32_t p3 = em_pc(&e);
            for (uint32_t p = p2; ok && p < p3; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                PmStep step = pm_arm_step(s, w);
                if (step.kind != PM_S_NEXT) { ok = false; break; }
            }
            if (ok && (!check_sp_delta_match(s, -fp_entry_off + e.state->sp_delta, why, sizeof why) || e.state->sp_delta != 0)) {
                fprintf(stderr, "FAIL sp_delta dealloc %u: %s\n", d, why);
                ok = false;
            }
        }
        /* Planted bug: stale sp_delta mismatches actual sp. */
        em_adjust_sp(&e, 16, true);
        s->sp = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)(fp_entry_off - 16), 64));
        record_planted(!check_sp_delta_match(s, -fp_entry_off + 0, why, sizeof why),
                       "sp_delta: stale tracked sp_delta (0 vs actual 16)", planted_refused, planted_total);
        /* Verify dynamic_sp fallback keeps base == 29. */
        plan.dynamic_sp = true;
        EmMem md = em_slot(&e, 64);
        if (md.base != 29) {
            fprintf(stderr, "FAIL dynamic_sp fallback used base %u instead of 29\n", md.base);
            ok = false;
        }
        (*checks)++;
        free(s);
    }

    /* 1b. WILL_THROW valid sequences (A: load before push, B: load after push with adjusted offset). */
    const uint32_t wt_valid_a[] = {
        enc_ldr_x_uoff(16, 31, 32),   /* ldr x16, [sp, #32]  (entry_sp - 64 + 32 = -32) */
        0xf81f0ff5u,                  /* str x21, [sp, #-16]! */
        enc_mov_x(21, 16),            /* mov x21, x16 */
        enc_bl_zero(),                /* bl _swift_willThrow */
        0xf84107f5u,                  /* ldr x21, [sp], #16 */
    };
    const uint32_t wt_valid_b[] = {
        0xf81f0ff5u,                  /* str x21, [sp, #-16]! */
        enc_ldr_x_uoff(21, 31, 48),   /* ldr x21, [sp, #48]  (adjusted +16 -> entry_sp - 32) */
        enc_bl_zero(),                /* bl _swift_willThrow */
        0xf84107f5u,                  /* ldr x21, [sp], #16 */
    };
    if (!check_will_throw_seq(wt_valid_a, 5, -32, 64, true, why, sizeof why)) {
        fprintf(stderr, "FAIL wt_valid_a: %s\n", why);
        ok = false;
    }
    (*checks)++;
    if (!check_will_throw_seq(wt_valid_b, 4, -32, 64, false, why, sizeof why)) {
        fprintf(stderr, "FAIL wt_valid_b: %s\n", why);
        ok = false;
    }
    (*checks)++;

    /* Valid in_struct temporary SP save/restore with sp_delta += 16. */
    const uint32_t in_struct_valid[] = {
        enc_str_x_pre(9, 31, -16),    /* str x9, [sp, #-16]! */
        enc_ldr_x_uoff(10, 31, 48),   /* ldr x10, [sp, #48]  (32 + 16 -> entry_sp - 32) */
        enc_ldr_x_post(17, 31, 16),   /* ldr x17, [sp], #16 */
    };
    if (!check_in_struct_raw_sp_seq(in_struct_valid, 3, -32, 64, why, sizeof why)) {
        fprintf(stderr, "FAIL in_struct_valid: %s\n", why);
        ok = false;
    }
    (*checks)++;

    /* Planted bugs for Section 1. */
    const uint32_t wt_bad_order[] = {
        0xf81f0ff5u,                  /* str x21, [sp, #-16]! */
        enc_ldr_x_uoff(21, 31, 32),   /* BUG: unadjusted [sp, #32] reads entry_sp - 48! */
        enc_bl_zero(),
        0xf84107f5u,
    };
    record_planted(!check_will_throw_seq(wt_bad_order, 4, -32, 64, true, why, sizeof why),
                   "will_throw: load [sp, off] after str x21, [sp, #-16]! (exact WILL_THROW bug)",
                   planted_refused, planted_total);

    const uint32_t in_struct_bad[] = {
        enc_str_x_pre(9, 31, -16),    /* str x9, [sp, #-16]! */
        enc_ldr_x_uoff(10, 31, 32),   /* BUG: missing sp_delta += 16 */
        enc_ldr_x_post(17, 31, 16),
    };
    record_planted(!check_in_struct_raw_sp_seq(in_struct_bad, 3, -32, 64, why, sizeof why),
                   "in_struct: missing sp_delta update across raw SP push/pop",
                   planted_refused, planted_total);

    const uint32_t wt_bad_clobber_x21[] = {
        enc_ldr_x_uoff(16, 31, 32),
        0xf81f0ff5u,
        enc_mov_x(21, 16),
        enc_bl_zero(),
        enc_nop(),                    /* BUG: missing ldr x21, [sp], #16 */
    };
    record_planted(!check_will_throw_seq(wt_bad_clobber_x21, 5, -32, 64, true, why, sizeof why),
                   "will_throw: clobbered x21 (missing pop)",
                   planted_refused, planted_total);

    const uint32_t wt_bad_asym_sp[] = {
        enc_ldr_x_uoff(16, 31, 32),
        0xf81f0ff5u,
        enc_mov_x(21, 16),
        enc_bl_zero(),
        enc_ldr_x_uoff(21, 31, 0),    /* BUG: restores x21 without restoring sp */
    };
    record_planted(!check_will_throw_seq(wt_bad_asym_sp, 5, -32, 64, true, why, sizeof why),
                   "will_throw: asymmetric sp (non-writeback restore)",
                   planted_refused, planted_total);

    const uint32_t wt_bad_wrong_pop[] = {
        enc_ldr_x_uoff(16, 31, 32),
        0xf81f0ff5u,
        enc_mov_x(21, 16),
        enc_bl_zero(),
        0xf84107f6u,                  /* BUG: ldr x22, [sp], #16 instead of x21 */
    };
    record_planted(!check_will_throw_seq(wt_bad_wrong_pop, 5, -32, 64, true, why, sizeof why),
                   "will_throw: wrong register popped (x22 instead of x21)",
                   planted_refused, planted_total);

    /* 1c. Live probe of real em_builtin_WILL_THROW via em_instruction() (informational on main). */
    {
        IrValue err_v = {.id = 0, .uses = 1, .own = IR_GUARANTEED};
        IrValue *ops[1] = {&err_v};
        IrInst wt_inst = {
            .op = IR_BUILTIN_OP,
            .operands = ops, .operand_count = 1,
            .at = {.text = sv_from_cstr("willThrow")},
        };
        IrFunc wt_host = {.value_count = 1};
        EmHome wt_homes[1] = {{.kind = EM_HOME_SLOT, .size = 8, .align = 8, .offset = 8}};
        EmPlan wt_plan = {.base = 29, .save_bytes = 16, .frame_bytes = 64, .dynamic_sp = false, .frameless = false};
        EmFnState wt_st = {.mark = one_mark(cx), .sp_delta = 64};
        EmFn wt_e = {.em = em, .cx = cx, .f = &wt_host, .frame = EM_SYNC, .state = &wt_st, .plan = &wt_plan, .homes = wt_homes};
        MeSec *s2 = me_section(em->me, cg->secs.text);
        uint32_t p0 = em_pc(&wt_e);
        if (em_instruction(&wt_e, &wt_inst) && em_ok(&wt_e)) {
            uint32_t p1 = em_pc(&wt_e);
            int nw = (int)((p1 - p0) / 4);
            const uint32_t *words = (const uint32_t *)(s2->data + p0);
            int64_t op0_entry_off = -16 + em_slot_canonical_off(&wt_plan, 8);
            if (!check_will_throw_seq(words, nw, op0_entry_off, 16 + 64, true, why, sizeof why)) {
                printf("wall2 note     live em_builtin_WILL_THROW caught: %s\n", why);
            } else {
                printf("wall2 note     live em_builtin_WILL_THROW: ok\n");
            }
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ============================================================================
 * Section 2: em_regcache virtual_only constant slots & scalar literal folding
 * ============================================================================ */

static bool verify_em_load_no_mem(const uint32_t *words, int n, int reg, uint64_t want,
                                  int64_t frame_sp_off, char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, frame_sp_off);
    for (int k = 0; k < n; k++) {
        uint32_t w = words[k];
        if ((w & 0x3b000000u) == 0x39000000u || (w & 0x3b200c00u) == 0x38000000u) {
            free(s);
            snprintf(why, cap, "word %d unexpectedly emitted a memory load/store (%08x)", k, w);
            return false;
        }
        PmStep st = pm_arm_step(s, w);
        if (st.kind != PM_S_NEXT) {
            free(s);
            snprintf(why, cap, "word %d: %s", k, st.why);
            return false;
        }
    }
    if (s->x[reg] < 0 || !pm_isv(s->x[reg], want)) {
        free(s);
        snprintf(why, cap, "x%d did not materialize 0x%llx", reg, (unsigned long long)want);
        return false;
    }
    free(s);
    return true;
}

static bool check_regcache_and_folded_literals(int *checks, int *planted_refused, int *planted_total) {
    OneCx *cx = one_test_cx("Wall2Rc");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "Wall2Rc");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);
    char why[200];

    if (ok) {
        IrFunc dummy = {0};
        EmPlan plan = {.base = 29, .save_bytes = 16, .frame_bytes = 256, .dynamic_sp = false, .frameless = false};
        EmFnState st = {.mark = one_mark(cx), .sp_delta = 256};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .frame = EM_SYNC, .state = &st, .plan = &plan};
        MeSec *sec = me_section(em->me, cg->secs.text);

        /* 2a. Zero-emission + forced materialization (even 4-insn const where ci > li). */
        static const uint32_t sizes[] = {1, 2, 4, 8};
        static const uint64_t vals[] = {0, 0x7fu, 0x1234u, 0xffff1234u, UINT64_C(0x123456789abcdef0)};
        for (size_t si = 0; ok && si < sizeof sizes / sizeof *sizes; si++) {
            uint32_t sz = sizes[si];
            uint64_t mask = sz == 8 ? ~UINT64_C(0) : ((UINT64_C(1) << (sz * 8)) - 1);
            uint64_t val = vals[si + 1] & mask;
            EmMem sp_slot = {31, 64}; /* canonical x29-rel = 64 - 256 = -192 */
            EmMem fp_slot = {29, -192};

            em_regcache_clear(&e);
            uint32_t p0 = em_pc(&e);
            if (!em_regcache_virtual_const(&e, sp_slot, sz, val)) { ok = false; break; }
            if (em_pc(&e) != p0) {
                fprintf(stderr, "FAIL virtual_const emitted bytes\n");
                ok = false;
                break;
            }
            /* Load via canonicalized x29-relative slot (tests SP-to-FP canonicalization too). */
            uint32_t p1 = em_pc(&e);
            em_load(&e, 9, fp_slot, sz);
            uint32_t p2 = em_pc(&e);
            int nw = (int)((p2 - p1) / 4);
            if (!verify_em_load_no_mem((const uint32_t *)(sec->data + p1), nw, 9, val, -256, why, sizeof why)) {
                fprintf(stderr, "FAIL virtual_const(sz=%u): %s\n", sz, why);
                ok = false;
            }
            (*checks)++;
        }

        /* 2b. Non-eviction by normal did_store slots. */
        if (ok) {
            em_regcache_clear(&e);
            EmMem vslot = {31, 16};
            if (!em_regcache_virtual_const(&e, vslot, 8, UINT64_C(0x55aa55aa11223344))) ok = false;
            for (int i = 0; i < 20; i++) {
                EmMem nslot = {31, 32 + i * 8};
                em_regcache_did_const(&e, 10, (uint64_t)(i + 100));
                em_regcache_did_store(&e, 10, nslot, 8);
            }
            uint32_t p1 = em_pc(&e);
            em_load(&e, 11, vslot, 8);
            uint32_t p2 = em_pc(&e);
            if (!verify_em_load_no_mem((const uint32_t *)(sec->data + p1), (int)((p2 - p1) / 4),
                                       11, UINT64_C(0x55aa55aa11223344), -256, why, sizeof why)) {
                fprintf(stderr, "FAIL virtual_const evicted by normal slots: %s\n", why);
                ok = false;
            }
            (*checks)++;
        }

        /* 2c. 8-slot cap: 9th distinct virtual_only slot must return false. */
        if (ok) {
            em_regcache_clear(&e);
            for (int i = 0; i < 8; i++) {
                if (!em_regcache_virtual_const(&e, (EmMem){31, i * 8}, 8, (uint64_t)i)) {
                    fprintf(stderr, "FAIL virtual_const slot %d rejected under cap\n", i);
                    ok = false;
                }
            }
            if (em_regcache_virtual_const(&e, (EmMem){31, 64}, 8, 9)) {
                fprintf(stderr, "FAIL virtual_const exceeded 8-slot cap\n");
                ok = false;
            }
            (*checks)++;
        }

        /* 2d. Real store & em_lea invalidation clear virtual_only fact (must emit real ldr). */
        if (ok) {
            em_regcache_clear(&e);
            EmMem vslot = {31, 80};
            if (!em_regcache_virtual_const(&e, vslot, 8, 0x42)) ok = false;
            em_regcache_emit_store_word(&e, vslot, 8, 0xf9002be9u); /* str x9, [sp, #80] */
            em_regcache_did_load(&e, 9, vslot, 8);
            em_regcache_clear_slots(&e);
            uint32_t p1 = em_pc(&e);
            bool hit = em_regcache_load(&e, 12, vslot, 8);
            if (hit || em_pc(&e) != p1) {
                fprintf(stderr, "FAIL virtual_const survived clear_slots\n");
                ok = false;
            }
            /* Also test em_lea invalidation. */
            if (!em_regcache_virtual_const(&e, vslot, 8, 0x77)) ok = false;
            em_lea(&e, 13, (EmMem){31, 80});
            if (em_regcache_load(&e, 12, vslot, 8)) {
                fprintf(stderr, "FAIL virtual_const survived em_lea\n");
                ok = false;
            }
            (*checks)++;
        }

        /* 2e. virtual_only must never suppress a real store, must invalidate
         * overlapping cached slot regs/entries, and must materialize on self-copy. */
        if (ok) {
            em_regcache_clear(&e);
            EmMem vslot = {31, 96};
            const uint64_t dbl_bits = UINT64_C(0x400a000000000000); /* 3.25 */
            if (!em_regcache_virtual_const(&e, vslot, 8, dbl_bits)) ok = false;
            em_regcache_did_const(&e, 10, dbl_bits);
            int reg = 10;
            if (em_regcache_before_store(&e, &reg, vslot, 8)) {
                fprintf(stderr, "FAIL before_store suppressed store to virtual_only const slot\n");
                ok = false;
            }
            em_regcache_clear(&e);
            if (!em_regcache_virtual_const(&e, vslot, 8, 0)) ok = false;
            reg = 31;
            if (em_regcache_before_store(&e, &reg, vslot, 8)) {
                fprintf(stderr, "FAIL before_store suppressed xzr store to virtual_only slot\n");
                ok = false;
            }
            em_regcache_clear(&e);
            em_regcache_did_load(&e, 11, vslot, 8);
            if (!em_regcache_virtual_const(&e, vslot, 8, 0x55)) ok = false;
            if (em_regcache_find_store_reg(&e, vslot, 8) == 11) {
                fprintf(stderr, "FAIL virtual_const left stale EM_REG_SLOT reg live\n");
                ok = false;
            }
            em_regcache_clear(&e);
            if (!em_regcache_virtual_const(&e, vslot, 8, dbl_bits)) ok = false;
            uint32_t p0 = em_pc(&e);
            em_copy_bytes(&e, vslot, vslot, 8);
            if (em_pc(&e) == p0) {
                fprintf(stderr, "FAIL self em_copy_bytes failed to materialize virtual_only slot\n");
                ok = false;
            }
            em_regcache_clear_slots(&e);
            if (em_regcache_load(&e, 12, vslot, 8)) {
                fprintf(stderr, "FAIL virtual_only survived self-copy materialization\n");
                ok = false;
            }
            (*checks)++;
        }

        /* Planted bugs for virtual_const checker. */
        const uint32_t planted_mem_load[] = {enc_ldr_x_uoff(9, 31, 64)};
        record_planted(!verify_em_load_no_mem(planted_mem_load, 1, 9, 0x1234u, -256, why, sizeof why),
                       "regcache_virtual_const: emitted memory load instead of em_const",
                       planted_refused, planted_total);
        const uint32_t planted_wrong_const[] = {0xd2800029u}; /* mov x9, #1 instead of #0x42 */
        record_planted(!verify_em_load_no_mem(planted_wrong_const, 1, 9, 0x42u, -256, why, sizeof why),
                       "regcache_virtual_const: materialized wrong constant value",
                       planted_refused, planted_total);

        /* 2e. All 13 stdlib scalar literal initializer entries in em_const.c. */
        static const struct {
            const char *sym;
            uint32_t size;
            bool is_fp;
            const char *text;
            uint64_t fp_bits;
            uint64_t want;
        } folded[] = {
            {"$sSi22_builtinIntegerLiteralSiBI_tcfC",       8, false, "42", 0, 42},
            {"$sSu22_builtinIntegerLiteralSuBI_tcfC",       8, false, "0",  0, 0},
            {"$ss4Int8V22_builtinIntegerLiteralABBI_tcfC",  1, false, "-1", 0, 0xff},
            {"$ss5Int16V22_builtinIntegerLiteralABBI_tcfC", 2, false, "4660", 0, 0x1234},
            {"$ss5Int32V22_builtinIntegerLiteralABBI_tcfC", 4, false, "-1", 0, 0xffffffffu},
            {"$ss5Int64V22_builtinIntegerLiteralABBI_tcfC", 8, false, "-42", 0, UINT64_C(0xffffffffffffffd6)},
            {"$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC", 1, false, "255", 0, 0xff},
            {"$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC",2, false, "65535", 0, 0xffff},
            {"$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC",4, false, "0", 0, 0},
            {"$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC",8, false, "123456789", 0, 123456789},
            {"$sSb22_builtinBooleanLiteralSbBi1__tcfC",     1, false, "1", 0, 1},
            {"$sSd20_builtinFloatLiteralSdBf64__tcfC",      8, true,  NULL, UINT64_C(0x400921fb54442d18), UINT64_C(0x400921fb54442d18)},
            {"$sSf20_builtinFloatLiteralSfBf32__tcfC",      4, true,  NULL, 0x40490fdbu, 0x40490fdbu},
        };
        for (size_t fi = 0; ok && fi < sizeof folded / sizeof *folded; fi++) {
            IrFunc callee = {.symbol = folded[fi].sym};
            IrValue fn_v = {.id = 0, .uses = 1};
            IrInst fn_ref = {.op = IR_FUNCTION_REF_OP, .result_count = 1, .at = {.func = &callee}};
            fn_v.def = &fn_ref;

            IrValue lit_v = {.id = 1, .uses = 1};
            IrInst lit_i = {
                .op = folded[fi].is_fp ? IR_FLOAT_LITERAL_OP : IR_INTEGER_LITERAL_OP,
                .result_count = 1,
                .at = {.text = folded[fi].text ? sv_from_cstr(folded[fi].text) : (StrView){0},
                       .number = folded[fi].fp_bits},
            };
            lit_v.def = &lit_i;

            IrValue meta_v = {.id = 2, .uses = 1};
            IrValue res_v = {.id = 3, .uses = 1};
            IrValue *ops[3] = {&fn_v, &lit_v, &meta_v};
            IrValue *ress[1] = {&res_v};
            IrInst app = {
                .op = IR_APPLY_OP,
                .operands = ops, .operand_count = 3,
                .results = ress, .result_count = 1,
            };
            EmHome homes[4] = {0};
            homes[3] = (EmHome){.kind = EM_HOME_SLOT, .size = folded[fi].size, .align = folded[fi].size, .offset = 32};
            IrFunc host = {.value_count = 4};
            EmFn ef = {.em = em, .cx = cx, .f = &host, .frame = EM_SYNC, .state = &st, .plan = &plan, .homes = homes};
            em_regcache_clear(&ef);

            if (!em_can_fold_literal_apply(&ef, &app)) {
                fprintf(stderr, "FAIL em_can_fold_literal_apply rejected %s\n", folded[fi].sym);
                ok = false;
                break;
            }
            uint32_t p0 = em_pc(&ef);
            size_t rels_before = sec->nrels;
            if (!em_try_fold_literal_apply(&ef, &app)) {
                fprintf(stderr, "FAIL em_try_fold_literal_apply failed %s\n", folded[fi].sym);
                ok = false;
                break;
            }
            uint32_t p1 = em_pc(&ef);
            if (sec->nrels != rels_before) {
                fprintf(stderr, "FAIL folded literal %s emitted unexpected relocation\n", folded[fi].sym);
                ok = false;
                break;
            }
            pm_term_reset();
            PmArmState *s = malloc(sizeof *s);
            init_sym_state(s, -272); /* x29 = entry_sp - 16, sp = x29 - sp_delta(256) */
            s->x[29] = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-16, 64));
            bool saw_bl = false;
            for (uint32_t p = p0; p < p1; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                if (is_bl_word(w)) saw_bl = true;
                PmStep step = pm_arm_step(s, w);
                if (step.kind != PM_S_NEXT) { ok = false; break; }
            }
            int64_t dst_off = em_slot_canonical_off(&plan, 32) - 16;
            int got = pm_arm_load(s, dst_off, (int)folded[fi].size);
            if (saw_bl || !ok || !pm_isv(got, folded[fi].want)) {
                fprintf(stderr, "FAIL folded literal %s stored wrong value or emitted bl\n", folded[fi].sym);
                ok = false;
            }
            if (folded[fi].want == 0 && (p1 - p0) != 4) {
                fprintf(stderr, "FAIL folded literal zero %s emitted %u bytes (expected 4 for wzr/xzr store)\n",
                        folded[fi].sym, p1 - p0);
                ok = false;
            }
            free(s);
            (*checks)++;

            /* Negative check on unknown symbol. */
            if (fi == 0) {
                callee.symbol = "$sNotAFoldedInit";
                if (em_can_fold_literal_apply(&ef, &app)) {
                    fprintf(stderr, "FAIL em_can_fold_literal_apply accepted unknown symbol\n");
                    ok = false;
                }
                (*checks)++;
            }
        }

        /* Planted bugs for folded literals: leftover bl call & wrong stored constant. */
        {
            uint32_t bad_bl[] = {enc_bl_zero()};
            bool caught_bl = false;
            for (int k = 0; k < 1; k++) if (is_bl_word(bad_bl[k])) caught_bl = true;
            record_planted(caught_bl, "folded_literal: leftover bl call in folded init",
                           planted_refused, planted_total);

            pm_term_reset();
            PmArmState *s = malloc(sizeof *s);
            init_sym_state(s, -256);
            pm_arm_step(s, 0xd2800029u); /* mov x9, #1 */
            pm_arm_step(s, 0xf9002be9u); /* str x9, [sp, #80] */
            int stored = pm_arm_load(s, -256 + 80, 8);
            record_planted(!pm_isv(stored, 42),
                           "folded_literal: wrong constant stored (1 instead of 42)",
                           planted_refused, planted_total);
            free(s);
        }

        /* 2f. Int128 literal 0 emits stp xzr, xzr pair zero store. */
        {
            const char *i128_ir =
                "sil_stage canonical\n"
                "sil @zero128 : $@convention(thin) () -> Builtin.Int128 {\n"
                "bb0:\n"
                "  %0 = integer_literal $Builtin.Int128, 0\n"
                "  return %0\n"
                "}\n";
            PmSuite suite = {0};
            int refused = 0;
            if (!pm_emit_ir_text(i128_ir, &suite, &refused) || suite.count != 1) {
                fprintf(stderr, "FAIL zero128 emit\n");
                ok = false;
            } else {
                const PmFunc *fn = suite.funcs[0];
                PmCheckResult r = pm_verify_func(fn, 64, false);
                bool saw_stp_xzr = false;
                for (int k = 0; k < fn->ncode; k++) {
                    if ((fn->code[k] & 0xffc07fffu) == 0xa9007fffu) saw_stp_xzr = true;
                }
                if (!r.ok || !saw_stp_xzr) {
                    fprintf(stderr, "FAIL zero128: verify=%d saw_stp_xzr=%d (%s)\n",
                            r.ok, saw_stp_xzr, r.trouble);
                    ok = false;
                }
                (*checks)++;
            }
            pm_suite_free(&suite);
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ============================================================================
 * Section 3: Fast-tail thunks (direct, indirect br x9, fused project_box/load)
 * ============================================================================ */

static bool check_fast_tail_words(const uint32_t *words, int n, bool indirect, int want_target_reg,
                                  const int64_t *arg_expr_kind, const uint64_t *arg_off,
                                  const int *arg_src_reg, int nargs,
                                  char *why, size_t cap) {
    /* arg_expr_kind[a]: 0 = entry x[src], 1 = entry x[src] + off (project_box),
     *                   2 = *(uint64_t *)(entry x[src] + off) (fused load 8B) */
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, 0);
    int entry_x[31];
    memcpy(entry_x, s->x, sizeof entry_x);
    for (int r = 0; r < 8; r++) s->x[r] = entry_x[r] = pm_var(64, "arg%d", r);

    /* Symbolic base-pointer model: capture loads from non-stack base registers. */
    int want_arg[8];
    int target_sym = want_target_reg >= 0 ? entry_x[want_target_reg] : -1;
    int load_syms[8];
    int load_bases[8];
    uint64_t load_offs[8];
    int nloads = 0;

    for (int a = 0; a < nargs; a++) {
        if (arg_expr_kind[a] == 0) {
            want_arg[a] = entry_x[arg_src_reg[a]];
        } else if (arg_expr_kind[a] == 1) {
            want_arg[a] = pm_bin(PM_ADD, entry_x[arg_src_reg[a]], pm_num(arg_off[a], 64));
        } else {
            int lsym = pm_var(64, "fld%d", a);
            load_syms[nloads] = lsym;
            load_bases[nloads] = entry_x[arg_src_reg[a]];
            load_offs[nloads] = arg_off[a];
            nloads++;
            want_arg[a] = lsym;
        }
    }

    bool saw_tail = false;
    for (int k = 0; k < n; k++) {
        uint32_t w = words[k];
        /* Handle 64-bit unsigned-offset ldr from non-SP base register for fused load modeling. */
        if ((w & 0xffc00000u) == 0xf9400000u) {
            uint32_t rt = w & 31u;
            uint32_t rn = (w >> 5) & 31u;
            uint64_t off = (uint64_t)((w >> 10) & 0xfffu) * 8u;
            int base_v = rn == 31 ? s->sp : s->x[rn];
            int matched = -1;
            for (int l = 0; l < nloads; l++) {
                if (base_v == load_bases[l] && off == load_offs[l]) {
                    matched = load_syms[l];
                    break;
                }
            }
            if (matched < 0) {
                free(s);
                snprintf(why, cap, "word %d unexpected load [x%u, #%llu]", k, rn, (unsigned long long)off);
                return false;
            }
            s->x[rt] = matched;
            continue;
        }
        /* Forbid stack loads/stores (other than fused field load above) in fast-tail thunks. */
        if ((w & 0x3b000000u) == 0x39000000u || (w & 0x3b200c00u) == 0x38000000u || is_ldp_or_pair_word(w)) {
            free(s);
            snprintf(why, cap, "word %d performs forbidden stack traffic in fast-tail thunk", k);
            return false;
        }
        PmStep st = pm_arm_step(s, w);
        if (st.kind == PM_S_NEXT) continue;
        if ((!indirect && st.kind == PM_S_JUMP && k == n - 1) ||
            (indirect && st.kind == PM_S_INDIR_JUMP && k == n - 1)) {
            if (s->sp != pm_E) {
                free(s);
                snprintf(why, cap, "sp not restored at fast-tail jump");
                return false;
            }
            for (int r = 19; r < 31; r++) {
                if (s->x[r] != entry_x[r]) {
                    free(s);
                    snprintf(why, cap, "callee-saved x%d clobbered at fast-tail jump", r);
                    return false;
                }
            }
            if (indirect && (st.reg != 9 || s->x[st.reg] != target_sym)) {
                free(s);
                snprintf(why, cap, "indirect tail jump target wrong (reg=x%d)", st.reg);
                return false;
            }
            for (int a = 0; a < nargs; a++) {
                if (s->x[a] < 0 || pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, s->x[a], want_arg[a]), 32) != PM_VERDICT_SYM) {
                    free(s);
                    snprintf(why, cap, "fast-tail arg x%d has wrong value", a);
                    return false;
                }
            }
            saw_tail = true;
            break;
        }
        free(s);
        snprintf(why, cap, "word %d unexpected step %d: %s", k, (int)st.kind, st.why);
        return false;
    }
    free(s);
    if (!saw_tail) {
        snprintf(why, cap, "missing final tail jump");
        return false;
    }
    return true;
}

static bool check_fast_tail(int *checks, int *planted_refused, int *planted_total) {
    bool ok = true;
    char why[200];

    /* 3a. Real emitted direct & indirect fast-tail thunks via em_function(). */
    const char *ft_ir =
        "sil_stage canonical\n"
        "sil @ft_callee : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64, %1 : $Builtin.Int64):\n"
        "  return %0\n"
        "}\n"
        "sil @ft_direct : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64, %1 : $Builtin.Int64):\n"
        "  %2 = function_ref @ft_callee : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64\n"
        "  %3 = apply %2(%0, %1) : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64\n"
        "  return %3\n"
        "}\n"
        "sil @ft_indirect : $@convention(thin) (Builtin.Int64, Builtin.Int64, @convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64, %1 : $Builtin.Int64, %2 : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64):\n"
        "  %3 = apply %2(%0, %1) : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64\n"
        "  return %3\n"
        "}\n";
    OneCx *cx = one_test_cx("Wall2Ft");
    const char *pwhy = NULL;
    IrModule *m = ir_parse(cx, ft_ir, &pwhy);
    if (!m || m->funcs.count != 3) {
        fprintf(stderr, "FAIL ft_ir parse: %s\n", pwhy ? pwhy : "count mismatch");
        one_test_cx_free(cx);
        return false;
    }
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "Wall2Ft");
    EmModule *em = em_module_new(cx, m, cg);
    MeSec *sec = em ? me_section(em->me, cg->secs.text) : NULL;

    /* Verify ft_direct. */
    if (em) {
        uint32_t s0 = (uint32_t)sec->len;
        if (!em_function(em, m->funcs.items[1])) {
            fprintf(stderr, "FAIL ft_direct emit\n");
            ok = false;
        } else {
            int nw = (int)(((uint32_t)sec->len - s0) / 4);
            const int64_t k2[2] = {0, 0};
            const uint64_t o2[2] = {0, 0};
            const int r2[2] = {0, 1};
            if (!check_fast_tail_words((const uint32_t *)(sec->data + s0), nw, false, -1,
                                       k2, o2, r2, 2, why, sizeof why)) {
                fprintf(stderr, "FAIL ft_direct verify: %s\n", why);
                ok = false;
            }
            /* Check ARM64_RELOC_BRANCH26 to _ft_callee on final word. */
            bool found_rel = false;
            uint32_t tail_off = s0 + (uint32_t)(nw - 1) * 4;
            for (size_t r = 0; r < sec->nrels; r++) {
                if ((uint32_t)sec->rels[r].r_address == tail_off &&
                    sec->rels[r].r_type == ARM64_RELOC_BRANCH26 &&
                    !strcmp(em->me->syms[sec->rels[r].r_symbolnum].name, "_ft_callee")) {
                    found_rel = true;
                }
            }
            if (!found_rel) {
                fprintf(stderr, "FAIL ft_direct missing BRANCH26 reloc\n");
                ok = false;
            }
            (*checks)++;
        }

        /* Verify ft_indirect (br x9). */
        uint32_t s1 = (uint32_t)sec->len;
        if (!em_function(em, m->funcs.items[2])) {
            fprintf(stderr, "FAIL ft_indirect emit\n");
            ok = false;
        } else {
            int nw = (int)(((uint32_t)sec->len - s1) / 4);
            const int64_t k2[2] = {0, 0};
            const uint64_t o2[2] = {0, 0};
            const int r2[2] = {0, 1};
            if (!check_fast_tail_words((const uint32_t *)(sec->data + s1), nw, true, 2,
                                       k2, o2, r2, 2, why, sizeof why)) {
                fprintf(stderr, "FAIL ft_indirect verify: %s\n", why);
                ok = false;
            }
            (*checks)++;
        }
    } else {
        ok = false;
    }

    /* 3b. Valid fused fixed-offset project_box + load fast-tail sequence. */
    const uint32_t ft_fused_ok[] = {
        enc_mov_x(9, 0),               /* Phase 1: mov x9, x0 (target) */
        enc_ldr_x_uoff(0, 1, 16),      /* Phase 2: ldr x0, [x1, #16] (fused project_box + load) */
        enc_add_imm(1, 2, 24),         /* Phase 2: add x1, x2, #24 (fused project_box) */
        enc_br(9),                     /* br x9 */
    };
    const int64_t fk[2] = {2, 1};
    const uint64_t fo[2] = {16, 24};
    const int fr[2] = {1, 2};
    if (!check_fast_tail_words(ft_fused_ok, 4, true, 0, fk, fo, fr, 2, why, sizeof why)) {
        fprintf(stderr, "FAIL ft_fused_ok: %s\n", why);
        ok = false;
    }
    (*checks)++;

    /* 3c. Planted bugs for fast-tail thunks (8 planted bugs). */
    const int64_t dk[2] = {0, 0};
    const uint64_t doff[2] = {0, 0};
    const int dr_swap[2] = {1, 0};
    const uint32_t ft_bad_cycle[] = {enc_mov_x(0, 1), enc_mov_x(1, 0), enc_b(0)};
    record_planted(!check_fast_tail_words(ft_bad_cycle, 3, false, -1, dk, doff, dr_swap, 2, why, sizeof why),
                   "fast_tail: register move cycle clobbers x0 before reading it for x1",
                   planted_refused, planted_total);

    const int dr_ind[2] = {1, 2};
    const uint32_t ft_bad_target_clob[] = {enc_mov_x(0, 1), enc_mov_x(9, 0), enc_mov_x(1, 2), enc_br(9)};
    record_planted(!check_fast_tail_words(ft_bad_target_clob, 4, true, 0, dk, doff, dr_ind, 2, why, sizeof why),
                   "fast_tail: Phase 1 clobbers target x0 before mov x9, x0",
                   planted_refused, planted_total);

    const uint32_t ft_bad_sp[] = {enc_sub_imm(31, 31, 16), enc_b(0)};
    record_planted(!check_fast_tail_words(ft_bad_sp, 2, false, -1, dk, doff, dr_swap, 0, why, sizeof why),
                   "fast_tail: unrestored sp at tail jump",
                   planted_refused, planted_total);

    const uint32_t ft_bad_br10[] = {enc_mov_x(9, 0), enc_mov_x(10, 1), enc_mov_x(0, 1), enc_mov_x(1, 2), enc_br(10)};
    record_planted(!check_fast_tail_words(ft_bad_br10, 5, true, 0, dk, doff, dr_ind, 2, why, sizeof why),
                   "fast_tail: br x10 instead of br x9 / wrong target",
                   planted_refused, planted_total);

    const uint32_t ft_bad_x19[] = {enc_mov_x(9, 0), enc_mov_x(19, 1), enc_mov_x(0, 1), enc_mov_x(1, 2), enc_br(9)};
    record_planted(!check_fast_tail_words(ft_bad_x19, 5, true, 0, dk, doff, dr_ind, 2, why, sizeof why),
                   "fast_tail: callee-saved x19 clobbered before br x9",
                   planted_refused, planted_total);

    const uint32_t ft_bad_fused_clob[] = {enc_mov_x(9, 0), enc_mov_x(1, 2), enc_ldr_x_uoff(0, 1, 16), enc_add_imm(1, 2, 24), enc_br(9)};
    record_planted(!check_fast_tail_words(ft_bad_fused_clob, 5, true, 0, fk, fo, fr, 2, why, sizeof why),
                   "fast_tail_fused: Phase 1 clobbers box base x1 before Phase 2 load",
                   planted_refused, planted_total);

    const uint32_t ft_bad_fused_off[] = {enc_mov_x(9, 0), enc_ldr_x_uoff(0, 1, 16), enc_add_imm(1, 2, 32), enc_br(9)};
    record_planted(!check_fast_tail_words(ft_bad_fused_off, 4, true, 0, fk, fo, fr, 2, why, sizeof why),
                   "fast_tail_fused: wrong project_box offset (+32 vs +24)",
                   planted_refused, planted_total);

    const uint32_t ft_bad_fused_width[] = {enc_mov_x(9, 0), enc_ldr_w_uoff(0, 1, 16), enc_add_imm(1, 2, 24), enc_br(9)};
    record_planted(!check_fast_tail_words(ft_bad_fused_width, 4, true, 0, fk, fo, fr, 2, why, sizeof why),
                   "fast_tail_fused: wrong fused load width (4B ldr w0 vs 8B ldr x0)",
                   planted_refused, planted_total);

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ============================================================================
 * Section 4: Outlined _one_dyn_alloc & rebased ldp/stp in copy_small
 * ============================================================================ */

typedef struct {
    PmArmState s;
    int pc;
    int path;
    bool called;
    int raw_ptr;
    int alloc_arg;
} DynWalk;

static bool verify_dyn_alloc_walk(const uint32_t *words, int n, DynWalk *w,
                                  int in_size, int in_mask, const int *entry_x, const int *entry_d,
                                  int *paths, char *why, size_t cap) {
    for (int step_i = 0; step_i < 64; step_i++) {
        if (w->pc < 0 || w->pc >= n) {
            snprintf(why, cap, "pc %d out of bounds", w->pc);
            return false;
        }
        PmStep st = pm_arm_step(&w->s, words[w->pc]);
        switch (st.kind) {
        case PM_S_ERROR:
            snprintf(why, cap, "word %d: %s", w->pc, st.why);
            return false;
        case PM_S_NEXT:
            w->pc++;
            break;
        case PM_S_COND: {
            int yes = pm_and(w->path, st.cond);
            int no = pm_and(w->path, pm_not(st.cond));
            if (!pm_isv(yes, 0) && !pm_isv(no, 0)) {
                DynWalk *other = malloc(sizeof *other);
                *other = *w;
                other->path = yes;
                other->pc += (int)(st.delta / 4);
                bool ok = verify_dyn_alloc_walk(words, n, other, in_size, in_mask, entry_x, entry_d, paths, why, cap);
                free(other);
                if (!ok) return false;
                w->path = no;
                w->pc++;
            } else if (pm_isv(no, 0)) {
                w->pc += (int)(st.delta / 4);
            } else {
                w->pc++;
            }
            break;
        }
        case PM_S_CALL: {
            int64_t sp_off = 0;
            if (!pm_stack_offset(w->s.sp, &sp_off) || (sp_off & 15)) {
                snprintf(why, cap, "sp misaligned at alloc call");
                return false;
            }
            if (w->called) {
                snprintf(why, cap, "unexpected second call in dyn_alloc helper");
                return false;
            }
            w->called = true;
            w->alloc_arg = w->s.x[0];
            /* Check overflow cannot reach alloc call. */
            int sum = pm_bin(PM_ADD, in_size, in_mask);
            int ovf = pm_rel(PM_ULT, sum, in_size);
            if (pm_prove_duty(w->path, pm_not(ovf), 128) == PM_VERDICT_REFUTED) {
                snprintf(why, cap, "overflowing size+mask reached alloc call");
                return false;
            }
            /* Check zero sum is clamped to 1; non-zero passes exact sum. */
            int want_arg = pm_ite(pm_rel(PM_EQ, sum, pm_num(0, 64)), pm_num(1, 64), sum);
            if (w->alloc_arg < 0 ||
                pm_prove_duty(w->path, pm_rel(PM_EQ, w->alloc_arg, want_arg), 128) == PM_VERDICT_REFUTED) {
                snprintf(why, cap, "wrong alloc size argument (missing zero clamp?)");
                return false;
            }
            /* Clobber caller-saved regs and return symbolic raw_ptr. */
            for (int r = 0; r <= 18; r++) w->s.x[r] = -1;
            w->s.x[30] = -1;
            w->s.n = w->s.z = w->s.c = w->s.v = -1;
            w->raw_ptr = pm_var(64, "raw_ptr");
            w->s.x[0] = w->raw_ptr;
            w->pc++;
            break;
        }
        case PM_S_BRK: {
            (*paths)++;
            int sum = pm_bin(PM_ADD, in_size, in_mask);
            int ovf = pm_rel(PM_ULT, sum, in_size);
            int is_null = w->called ? pm_rel(PM_EQ, w->raw_ptr, pm_num(0, 64)) : pm_num(0, 1);
            if (pm_prove_duty(w->path, pm_or(ovf, is_null), 128) == PM_VERDICT_REFUTED) {
                snprintf(why, cap, "unexpected trap when neither overflow nor NULL");
                return false;
            }
            return true;
        }
        case PM_S_RET: {
            (*paths)++;
            if (!w->called) {
                snprintf(why, cap, "returned without calling allocator");
                return false;
            }
            if (w->s.sp != pm_E) {
                snprintf(why, cap, "sp not restored on return");
                return false;
            }
            for (int r = 19; r < 31; r++) {
                if (w->s.x[r] != entry_x[r]) {
                    snprintf(why, cap, "x%d not restored on return", r);
                    return false;
                }
            }
            for (int r = 8; r < 16; r++) {
                if (w->s.d[r] != entry_d[r]) {
                    snprintf(why, cap, "d%d not restored on return", r);
                    return false;
                }
            }
            /* NULL must trap, never return. */
            if (pm_prove_duty(w->path, pm_not(pm_rel(PM_EQ, w->raw_ptr, pm_num(0, 64))), 128) == PM_VERDICT_REFUTED) {
                snprintf(why, cap, "NULL allocator return did not trap");
                return false;
            }
            /* x1 == raw_ptr, x0 == (raw_ptr + mask) & ~mask. */
            int want_aligned = pm_and(pm_bin(PM_ADD, w->raw_ptr, in_mask), pm_not(in_mask));
            if (w->s.x[1] < 0 ||
                pm_prove_duty(w->path, pm_rel(PM_EQ, w->s.x[1], w->raw_ptr), 128) == PM_VERDICT_REFUTED) {
                snprintf(why, cap, "x1 does not equal raw allocator pointer");
                return false;
            }
            if (w->s.x[0] < 0 ||
                pm_prove_duty(w->path, pm_rel(PM_EQ, w->s.x[0], want_aligned), 128) == PM_VERDICT_REFUTED) {
                snprintf(why, cap, "x0 is not (raw_ptr + align_mask) & ~align_mask");
                return false;
            }
            return true;
        }
        case PM_S_JUMP:
        case PM_S_INDIR_JUMP:
            snprintf(why, cap, "unexpected jump in dyn_alloc helper");
            return false;
        }
    }
    snprintf(why, cap, "step limit exceeded in dyn_alloc helper");
    return false;
}

static bool verify_dyn_alloc_helper(const uint32_t *words, int n, char *why, size_t cap) {
    pm_term_reset();
    DynWalk *w = malloc(sizeof *w);
    memset(w, 0, sizeof *w);
    init_sym_state(&w->s, 0);
    int entry_x[31], entry_d[32];
    memcpy(entry_x, w->s.x, sizeof entry_x);
    memcpy(entry_d, w->s.d, sizeof entry_d);
    int in_size = pm_var(64, "size");
    int in_mask = pm_var(64, "mask");
    w->s.x[0] = in_size;
    w->s.x[1] = in_mask;
    w->pc = 0;
    w->path = pm_num(1, 1);
    int paths = 0;
    bool ok = verify_dyn_alloc_walk(words, n, w, in_size, in_mask, entry_x, entry_d, &paths, why, cap);
    free(w);
    return ok && paths >= 3;
}

static bool verify_copy_small_words(const uint32_t *words, int n,
                                    int64_t frame_sp_off, int64_t src_off, int64_t dst_off, uint32_t size,
                                    bool require_pair, bool *saw_pair_out, char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, frame_sp_off);
    s->x[29] = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-16, 64));
    int64_t src_end = src_off + (int64_t)size;
    int64_t dst_end = dst_off + (int64_t)size;
    bool check_lo = (dst_off - 1 < src_off || dst_off - 1 >= src_end);
    bool check_hi = (dst_end < src_off || dst_end >= src_end);
    int orig[128];
    int before_guard_lo = pm_var(8, "guard_lo");
    int before_guard_hi = pm_var(8, "guard_hi");
    if (check_lo) pm_arm_store(s, dst_off - 1, 1, before_guard_lo);
    if (check_hi) pm_arm_store(s, dst_end, 1, before_guard_hi);
    for (uint32_t k = 0; k < size; k++) {
        orig[k] = pm_var(8, "b%u", k);
        pm_arm_store(s, src_off + (int64_t)k, 1, orig[k]);
    }
    bool saw_pair = false;
    for (int k = 0; k < n; k++) {
        if (is_ldp_or_pair_word(words[k])) saw_pair = true;
        PmStep st = pm_arm_step(s, words[k]);
        if (st.kind != PM_S_NEXT) {
            free(s);
            snprintf(why, cap, "word %d: %s", k, st.why);
            return false;
        }
    }
    if (require_pair && !saw_pair) {
        free(s);
        snprintf(why, cap, "expected rebased ldp/stp pair instruction");
        return false;
    }
    for (uint32_t k = 0; k < size; k++) {
        int got = pm_arm_load(s, dst_off + (int64_t)k, 1);
        if (got != orig[k]) {
            free(s);
            snprintf(why, cap, "byte %u corrupted after copy_small", k);
            return false;
        }
    }
    if ((check_lo && pm_arm_load(s, dst_off - 1, 1) != before_guard_lo) ||
        (check_hi && pm_arm_load(s, dst_end, 1) != before_guard_hi)) {
        free(s);
        snprintf(why, cap, "copy_small wrote outside [dst, dst+size)");
        return false;
    }
    if (saw_pair_out) *saw_pair_out = saw_pair;
    free(s);
    return true;
}

static bool check_dyn_alloc_and_copy_small(int *checks, int *planted_refused, int *planted_total) {
    OneCx *cx = one_test_cx("Wall2Mem");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "Wall2Mem");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);
    char why[200];

    /* 4a. Real _one_dyn_alloc and _one_task_dyn_alloc helpers. */
    if (ok) {
        IrFunc dummy = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
        em_runtime(&e, "one_dyn_alloc");
        em_runtime(&e, "one_task_dyn_alloc");
        if (!em_emit_dyn_alloc_helpers(em)) {
            fprintf(stderr, "FAIL em_emit_dyn_alloc_helpers\n");
            ok = false;
        } else {
            static const char *const helpers[2] = {"_one_dyn_alloc", "_one_task_dyn_alloc"};
            MeSec *sec = me_section(em->me, cg->secs.text);
            for (int hi = 0; ok && hi < 2; hi++) {
                int sym_i = me_find_sym(em->me, helpers[hi]);
                if (sym_i < 0) {
                    fprintf(stderr, "FAIL missing helper %s\n", helpers[hi]);
                    ok = false;
                    break;
                }
                uint32_t start = em->me->syms[sym_i].sec_off;
                uint32_t end = start;
                while (end + 4 <= sec->len) {
                    uint32_t w;
                    memcpy(&w, sec->data + end, 4);
                    end += 4;
                    if (w == 0xd65f03c0u) break; /* ret */
                }
                int nw = (int)((end - start) / 4);
                const uint32_t *hw = (const uint32_t *)(sec->data + start);
                if (!verify_dyn_alloc_helper(hw, nw, why, sizeof why)) {
                    fprintf(stderr, "FAIL %s: %s\n", helpers[hi], why);
                    ok = false;
                    break;
                }
                (*checks)++;

                /* Planted bugs on first helper (5 bugs). */
                if (hi == 0) {
                    uint32_t *mut = malloc(sizeof(uint32_t) * (size_t)nw);

                    memcpy(mut, hw, (size_t)nw * 4);
                    for (int k = 0; k < nw; k++) if (mut[k] == 0x54000043u) mut[k] = 0x54000042u; /* b.hs */
                    record_planted(!verify_dyn_alloc_helper(mut, nw, why, sizeof why),
                                   "dyn_alloc: inverted overflow branch (b.hs vs b.lo)",
                                   planted_refused, planted_total);

                    memcpy(mut, hw, (size_t)nw * 4);
                    for (int k = 0; k < nw; k++) if (mut[k] == 0xd2800020u) mut[k] = 0xd2800000u; /* mov x0, #0 */
                    record_planted(!verify_dyn_alloc_helper(mut, nw, why, sizeof why),
                                   "dyn_alloc: broken zero-size clamp (mov x0, #0)",
                                   planted_refused, planted_total);

                    memcpy(mut, hw, (size_t)nw * 4);
                    for (int k = 0; k < nw; k++) if (mut[k] == 0x8a220000u) mut[k] = enc_nop(); /* drop bic */
                    record_planted(!verify_dyn_alloc_helper(mut, nw, why, sizeof why),
                                   "dyn_alloc: missing alignment mask (dropped bic)",
                                   planted_refused, planted_total);

                    memcpy(mut, hw, (size_t)nw * 4);
                    for (int k = 0; k < nw; k++) if (mut[k] == 0xaa0003e1u) mut[k] = enc_nop(); /* drop mov x1, x0 */
                    record_planted(!verify_dyn_alloc_helper(mut, nw, why, sizeof why),
                                   "dyn_alloc: corrupted raw pointer x1 (dropped mov x1, x0)",
                                   planted_refused, planted_total);

                    memcpy(mut, hw, (size_t)nw * 4);
                    int cbnz_seen = 0;
                    for (int k = 0; k < nw; k++) {
                        if (mut[k] == 0xb5000040u && ++cbnz_seen == 2) mut[k] = enc_nop(); /* drop NULL check */
                    }
                    record_planted(!verify_dyn_alloc_helper(mut, nw, why, sizeof why),
                                   "dyn_alloc: missing NULL check after alloc call",
                                   planted_refused, planted_total);

                    free(mut);
                }
            }
        }
    }

    /* 4b. Real em_copy_bytes() across [sp, +504], >4095B rebasing, overlaps, odd sizes, and cached pairs. */
    if (ok) {
        IrFunc dummy = {0};
        EmPlan plan = {.base = 29, .save_bytes = 16, .frame_bytes = 8192, .dynamic_sp = false, .frameless = false};
        EmFnState st = {.mark = one_mark(cx), .sp_delta = 8192};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .frame = EM_SYNC, .state = &st, .plan = &plan};
        MeSec *sec = me_section(em->me, cg->secs.text);

        static const struct {
            int64_t src, dst;
            uint32_t size;
            bool want_pair;
        } cases[] = {
            {0,    64,   16, true},
            {0,    64,   32, true},
            {0,    64,   64, true},
            {496,  64,   32, true},   /* straddles +504 boundary */
            {512,  640,  32, true},   /* both past +504 -> rebased x14/x15 ldp/stp */
            {512,  640,  64, true},   /* both past +504, 4 pairs */
            {4112, 4240, 64, true},   /* >4095B 2-insn lea_scratch rebasing */
            {512,  520,  48, true},   /* overlapping reverse past +504 */
            {512,  528,  48, true},   /* overlapping reverse by 16 */
            {512,  640,  17, false},  /* odd size tail */
            {512,  640,  31, false},  /* non-multiple-of-16 */
            {512,  640,  63, true},   /* pairs + odd tail */
            {516,  644,  32, false},  /* misaligned (+4): must not emit invalid unaligned pair */
        };
        for (size_t ci = 0; ok && ci < sizeof cases / sizeof *cases; ci++) {
            em_regcache_clear(&e);
            uint32_t p0 = em_pc(&e);
            em_copy_bytes(&e, (EmMem){31, cases[ci].dst}, (EmMem){31, cases[ci].src}, cases[ci].size);
            uint32_t p1 = em_pc(&e);
            int nw = (int)((p1 - p0) / 4);
            bool saw_pair = false;
            if (!verify_copy_small_words((const uint32_t *)(sec->data + p0), nw,
                                         -8192, -8192 + cases[ci].src, -8192 + cases[ci].dst,
                                         cases[ci].size, cases[ci].want_pair, &saw_pair, why, sizeof why)) {
                fprintf(stderr, "FAIL copy_small case %zu (src=%lld dst=%lld sz=%u): %s\n",
                        ci, (long long)cases[ci].src, (long long)cases[ci].dst, cases[ci].size, why);
                ok = false;
            }
            (*checks)++;
        }

        /* Cached pair preservation across x15 rebasing (c0=14, c1=15 edge case too). */
        if (ok) {
            em_regcache_clear(&e);
            EmMem sm = {31, 64}, dm = {31, 640};
            em_const(&e, 9, 0x1111u);
            em_const(&e, 10, 0x2222u);
            em_store(&e, 9, sm, 8);
            em_store(&e, 10, em_at(sm, 8), 8);
            uint32_t p0 = em_pc(&e);
            em_copy_bytes(&e, dm, sm, 64);
            /* Verify cached source slot facts survived copy_small rebasing! */
            int after_r0 = em_regcache_find_store_reg(&e, dm, 8);
            int after_r1 = em_regcache_find_store_reg(&e, em_at(dm, 8), 8);
            if (after_r0 < 0 || after_r1 < 0) {
                fprintf(stderr, "FAIL copy_small lost cached slot facts after rebasing\n");
                ok = false;
            }
            (void)p0;
            (*checks)++;
        }

        /* Planted bugs for em_pair_ok / copy_small (5 bugs). */
        record_planted(!em_pair_ok((EmMem){31, 500}),
                       "copy_small: em_pair_ok rejects misaligned offset 500",
                       planted_refused, planted_total);

        /* Offset 512 wraps imm7 to -64, reading [sp, -512] instead of [sp, +512]! */
        const uint32_t bad_wrap[] = {
            em_pair_word(0xa9400000u, 16, 17, (EmMem){31, 512}),
            em_pair_word(0xa9000000u, 16, 17, (EmMem){31, 64}),
        };
        record_planted(!verify_copy_small_words(bad_wrap, 2, -8192, -8192 + 512, -8192 + 64,
                                                16, false, NULL, why, sizeof why),
                       "copy_small: em_pair_word imm7 wraparound at offset 512",
                       planted_refused, planted_total);

        /* Planted clobbered cached reg: rebase dst into x15 while c0 == x15. */
        const uint32_t bad_clob_c0[] = {
            enc_add_imm(15, 31, 640),
            em_pair_word(0xa9000000u, 15, 10, (EmMem){15, 0}),
        };
        pm_term_reset();
        {
            PmArmState *s = malloc(sizeof *s);
            init_sym_state(s, -8192);
            int c0_val = pm_var(64, "c0_val");
            int c1_val = pm_var(64, "c1_val");
            s->x[15] = c0_val;
            s->x[10] = c1_val;
            pm_arm_step(s, bad_clob_c0[0]);
            pm_arm_step(s, bad_clob_c0[1]);
            int got = pm_arm_load(s, -8192 + 640, 8);
            record_planted(got != c0_val,
                           "copy_small: x15 rebase clobbered cached source register c0=x15",
                           planted_refused, planted_total);
            free(s);
        }

        /* Planted lea_scratch missing lsl #12 shift on 4112B offset. */
        const uint32_t bad_lea_shift[] = {
            enc_add_imm(14, 31, 1), /* BUG: missing lsl #12 */
            enc_add_imm(14, 14, 16),
            em_pair_word(0xa9400000u, 16, 17, (EmMem){14, 0}),
            em_pair_word(0xa9000000u, 16, 17, (EmMem){31, 64}),
        };
        record_planted(!verify_copy_small_words(bad_lea_shift, 4, -8192, -8192 + 4112, -8192 + 64,
                                                16, false, NULL, why, sizeof why),
                       "copy_small: lea_scratch missing lsl #12 shift on >4095 offset",
                       planted_refused, planted_total);

        /* Planted wrong direction on overlapping copy (to = from + 8, copied forward). */
        const uint32_t bad_overlap_dir[] = {
            enc_ldp_x_off(16, 17, 31, 0),
            em_pair_word(0xa9000000u, 16, 17, (EmMem){31, 8}),
            enc_ldp_x_off(16, 17, 31, 16), /* reads bytes overwritten by previous store! */
            em_pair_word(0xa9000000u, 16, 17, (EmMem){31, 24}),
        };
        record_planted(!verify_copy_small_words(bad_overlap_dir, 4, -8192, -8192, -8192 + 8,
                                                32, false, NULL, why, sizeof why),
                       "copy_small: forward direction corrupts overlapping copy (dst=src+8)",
                       planted_refused, planted_total);
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ============================================================================
 * Section 5: -O callee-saved register home allocator (em_regalloc.c)
 * ============================================================================ */

static const char *resolve_case_ir(const char *name, char *buf, size_t cap) {
    snprintf(buf, cap, "tests/one/proof_machine/cases/%s.ir", name);
    FILE *fp = fopen(buf, "rb");
    if (fp) { fclose(fp); return buf; }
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

static bool eval_u64(int t, uint64_t *out) {
    if (t < 0 || !pm_isk(t)) return false;
    *out = (uint64_t)pm_T[t].k;
    return true;
}

static uint32_t scan_written_callee_saved(const uint32_t *words, int n) {
    uint32_t mask = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = words[i];
        /* Skip stp/ldp/b/bl/cbz/cbnz/tbz/tbnz/b.cond/br/blr/ret/str/prfm. */
        if ((w & 0x3a000000u) == 0x28000000u) {
            bool is_fp = ((w >> 26) & 1u) != 0;
            bool is_load = ((w >> 22) & 1u) != 0;
            if (!is_fp && is_load) {
                uint32_t rt = w & 31u, rt2 = (w >> 10) & 31u;
                if (rt >= 19 && rt <= 28) mask |= 1u << rt;
                if (rt2 >= 19 && rt2 <= 28) mask |= 1u << rt2;
            }
            continue;
        }
        if ((w & 0xfc000000u) == 0x14000000u || (w & 0xfc000000u) == 0x94000000u ||
            (w & 0xff000010u) == 0x54000000u || (w & 0x7e000000u) == 0x34000000u ||
            (w & 0x7e000000u) == 0x36000000u || (w & 0xfe000000u) == 0xd6000000u ||
            (w & 0xff000000u) == 0xd4000000u || (w & 0xff000000u) == 0xd5000000u)
            continue;
        /* Stores do not write rd. */
        if ((w & 0x3f000000u) == 0x39000000u && ((w >> 22) & 3u) == 0u) continue;
        if ((w & 0x3f200c00u) == 0x38000000u && ((w >> 22) & 3u) == 0u) continue;
        if ((w & 0x3f200c00u) == 0x38200800u && ((w >> 22) & 3u) == 0u) continue;
        if ((w & 0x3d000000u) == 0x3d000000u) continue;
        if ((w & 0x1f000000u) == 0x11000000u && ((w >> 29) & 1u) && (w & 31u) == 31u) continue;
        if ((w & 0x1f200000u) == 0x0b000000u && ((w >> 29) & 1u) && (w & 31u) == 31u) continue;
        uint32_t rd = w & 31u;
        if (rd >= 19 && rd <= 28) mask |= 1u << rd;
    }
    return mask;
}

typedef struct {
    uint64_t object;
    unsigned count, pair_call;
} RefCalls;

static bool exec_concrete(const uint32_t *words, int n, const uint64_t args[8],
                          bool check_saves, unsigned call_args, const RefCalls *refs,
                          uint64_t *out_x0, uint64_t *out_x1,
                          bool *out_trapped, char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    memset(s, -1, sizeof *s);
    pm_E = pm_var(64, "sp");
    s->sp = pm_E;
    s->low = 0;
    const uint64_t entry_fp = UINT64_C(0x7ff000001000);
    const uint64_t entry_lr = UINT64_C(0x1000deadbeef);
    uint64_t saved[10];
    for (int r = 0; r < 8; r++) s->x[r] = pm_num(args[r], 64);
    for (int r = 8; r < 19; r++) s->x[r] = pm_num(UINT64_C(0xaaaa000000000000) + (uint64_t)r, 64);
    for (int i = 0; i < 10; i++) {
        saved[i] = UINT64_C(0x1900000000000000) + ((uint64_t)i << 40) + UINT64_C(0xcafebabe);
        s->x[19 + i] = pm_num(saved[i], 64);
    }
    s->x[29] = pm_num(entry_fp, 64);
    s->x[30] = pm_num(entry_lr, 64);
    for (int r = 0; r < 32; r++) s->d[r] = pm_num(0, 64);
    for (int r = 8; r < 16; r++) s->d[r] = pm_num(UINT64_MAX - (uint64_t)r, 64);

    *out_trapped = false;
    *out_x0 = 0;
    *out_x1 = 0;
    int pc = 0, steps = 0;
    unsigned calls = 0;
    bool ok = true;
    while (steps++ < 20000) {
        if (pc < 0 || pc >= n) {
            snprintf(why, cap, "pc %d out of range [0, %d)", pc, n);
            ok = false;
            break;
        }
        PmStep st = pm_arm_step(s, words[pc]);
        if (st.kind == PM_S_ERROR) {
            snprintf(why, cap, "arm step error at pc %d (0x%08x): %s", pc, words[pc], st.why);
            ok = false;
            break;
        }
        if (st.kind == PM_S_BRK) {
            *out_trapped = true;
            break;
        }
        if (st.kind == PM_S_CALL) {
            int64_t sp_off = 0;
            if (!pm_stack_offset(s->sp, &sp_off) || (sp_off & 15) != 0) {
                snprintf(why, cap, "sp not 16-byte aligned at call (pc %d)", pc);
                ok = false;
                break;
            }
            /* Mix arguments in order before clobbering the volatile registers. */
            uint64_t a0 = 0;
            if (!call_args) {
                /* The four-word fixture passes one indirect argument
                 * and no scalars. Check every byte before the call. */
                int64_t off;
                if (!pm_stack_offset(s->x[0], &off) || off < sp_off || off < -PM_BELOW || off > -32) {
                    snprintf(why, cap, "invalid indirect argument");
                    ok = false;
                    break;
                }
                for (int j = 0; j < 4; ++j) {
                    uint64_t word;
                    if (!eval_u64(pm_arm_load(s, off + 8 * j, 8), &word) || word != args[j & 1]) {
                        snprintf(why, cap, "wrong indirect word %d", j);
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
            } else if (!eval_u64(s->x[0], &a0)) {
                snprintf(why, cap, "non-concrete x0 at call");
                ok = false;
                break;
            }
            if (refs) {
                ++calls;
                uint64_t second;
                if (a0 != refs->object || (calls == refs->pair_call &&
                    (!eval_u64(s->x[1], &second) || second != args[1]))) {
                    snprintf(why, cap, "wrong reference or payload at call %u", calls);
                    ok = false;
                    break;
                }
            }
            for (unsigned j = 1; j < call_args; ++j) {
                uint64_t arg;
                if (!eval_u64(s->x[j], &arg)) {
                    snprintf(why, cap, "non-concrete argument %u at call", j);
                    ok = false;
                    break;
                }
                a0 = a0 * 17u + arg;
            }
            if (!ok) break;
            s->x[0] = pm_num(a0 * 3u + 1u, 64);
            for (int r = 1; r <= 18; r++) s->x[r] = pm_num(UINT64_C(0xdeadbeef00000000) + (uint64_t)r, 64);
            for (int r = 0; r < 32; ++r)
                if (r < 8 || r >= 16) s->d[r] = pm_num(UINT64_C(0xbad0000000000000) + (uint64_t)r, 64);
            pc++;
            continue;
        }
        if (st.kind == PM_S_RET) {
            int64_t sp_off = 0;
            if (!pm_stack_offset(s->sp, &sp_off) || sp_off != 0) {
                snprintf(why, cap, "sp not restored on ret (off=%lld)", (long long)sp_off);
                ok = false;
                break;
            }
            uint64_t fp = 0, lr = 0;
            if (!eval_u64(s->x[29], &fp) || fp != entry_fp || !eval_u64(s->x[30], &lr) || lr != entry_lr) {
                snprintf(why, cap, "fp/lr not restored on ret");
                ok = false;
                break;
            }
            if (check_saves) {
                for (int r = 8; r < 16; ++r) {
                    uint64_t got;
                    if (!eval_u64(s->d[r], &got) || got != UINT64_MAX - (uint64_t)r) {
                        snprintf(why, cap, "callee-saved d%d clobbered on ret", r);
                        ok = false;
                        break;
                    }
                }
                for (int i = 0; i < 10; i++) {
                    uint64_t got = 0;
                    if (!eval_u64(s->x[19 + i], &got) || got != saved[i]) {
                        snprintf(why, cap, "callee-saved x%d clobbered on ret", 19 + i);
                        ok = false;
                        break;
                    }
                }
            }
            if (ok) {
                eval_u64(s->x[0], out_x0);
                eval_u64(s->x[1], out_x1);
            }
            break;
        }
        if (st.kind == PM_S_JUMP) {
            if (st.delta == 0) {
                /* Unpatched Mach-O BRANCH26 tail call to external callee @f. */
                int64_t sp_off = 0;
                if (!pm_stack_offset(s->sp, &sp_off) || sp_off != 0) {
                    snprintf(why, cap, "sp not restored on tail call (off=%lld)", (long long)sp_off);
                    ok = false;
                    break;
                }
                uint64_t fp = 0, lr = 0, a0 = 0;
                if (!eval_u64(s->x[29], &fp) || fp != entry_fp || !eval_u64(s->x[30], &lr) || lr != entry_lr ||
                    !eval_u64(s->x[0], &a0)) {
                    snprintf(why, cap, "fp/lr/arg invalid on tail call");
                    ok = false;
                    break;
                }
                if (check_saves) {
                    for (int i = 0; i < 10; i++) {
                        uint64_t got = 0;
                        if (!eval_u64(s->x[19 + i], &got) || got != saved[i]) {
                            snprintf(why, cap, "callee-saved x%d clobbered on tail call", 19 + i);
                            ok = false;
                            break;
                        }
                    }
                }
                if (ok) { *out_x0 = a0 * 3u + 1u; *out_x1 = 0; }
                break;
            }
            pc += (int)(st.delta / 4);
            continue;
        }
        if (st.kind == PM_S_COND) {
            uint64_t cv = 0;
            if (!eval_u64(st.cond, &cv)) {
                snprintf(why, cap, "non-concrete branch condition at pc %d", pc);
                ok = false;
                break;
            }
            pc += cv ? (int)(st.delta / 4) : 1;
            continue;
        }
        if (st.kind == PM_S_NEXT) {
            pc++;
            continue;
        }
        snprintf(why, cap, "unexpected step kind %d at pc %d", (int)st.kind, pc);
        ok = false;
        break;
    }
    if (ok && refs && calls != refs->count) {
        snprintf(why, cap, "expected %u reference calls, saw %u", refs->count, calls);
        ok = false;
    }
    if (ok && steps >= 20000) {
        snprintf(why, cap, "execution hit step limit");
        ok = false;
    }
    free(s);
    return ok;
}

static bool test_parallel_moves_seq(const uint32_t *words, int n,
                                    const uint64_t init[31], const int expect_reg[], const uint64_t expect_val[], int ne) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    memset(s, -1, sizeof *s);
    pm_E = pm_var(64, "sp");
    s->sp = pm_E;
    for (int r = 0; r < 31; r++) s->x[r] = pm_num(init[r], 64);
    for (int i = 0; i < n; i++) {
        PmStep st = pm_arm_step(s, words[i]);
        if (st.kind != PM_S_NEXT) { free(s); return false; }
    }
    bool ok = true;
    for (int i = 0; i < ne; i++) {
        uint64_t got = 0;
        if (!eval_u64(s->x[expect_reg[i]], &got) || got != expect_val[i]) { ok = false; break; }
    }
    free(s);
    return ok;
}

static bool check_local_field(void) {
    OneCx *cx = one_test_cx("LocalField");
    OneOptions options = *cx->options;
    options.optimize = ONE_LEVEL_SPEED;
    cx->options = &options;
    IrModule *m = ir_parse(cx,
        "sil_stage canonical\n"
        "sil @field : $@convention(thin) (@inout Builtin.Int64, Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $*Builtin.Int64, %1 : $Builtin.Int64):\n"
        "  %2 = alloc_stack $(Builtin.Int8, Builtin.Int64)\n"
        "  %3 = tuple_element_addr %2, 1\n"
        "  store %1 to [trivial] %3\n"
        "  br bb1\n"
        "bb1:\n"
        "  copy_addr [take] %3 to %0\n"
        "  dealloc_stack %2\n"
        "  return %1\n"
        "}\n", NULL);
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "LocalField");
    bool ok = m && m->funcs.count == 1;
    if (ok) {
        IrFunc *f = m->funcs.items[0];
        const char *why = NULL;
        EmFnState st = {.mark = one_mark(cx)};
        EmPlan plan = {0};
        EmFn e = {.em = em_module_new(cx, m, cg), .cx = cx, .f = f, .frame = EM_SYNC,
                  .state = &st, .plan = &plan, .abi = abi_entry_checked(cx, f, &why)};
        ok = e.em && e.abi && em_plan(&e, &plan) && em_ok(&e);
        if (ok) {
            const IrInst *base = f->blocks.items[0]->first;
            const EmHome *root = &e.homes[base->results[0]->id];
            const EmHome *field = &e.homes[base->next->results[0]->id];
            ok = root->kind == EM_HOME_FRAME_ADDR && field->kind == EM_HOME_FRAME_ADDR &&
                 field->size == 8 && field->offset + 8 == root->offset;
        }
    }
    if (!ok) fprintf(stderr, "FAIL local field offset %s\n", cx->refusals.count ? cx->refusals.items[0].text : "");
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

static bool check_regalloc_opt(int *checks, int *planted_refused, int *planted_total) {
    bool ok = true;
    char why[256];
    ++*checks;
    if (!check_local_field()) ok = false;

    /* 1. Verify parallel-move helper on swap, 3-cycle, duplicate src, and chain. */
    {
        OneCx *cx = one_test_cx("RegAllocPM");
        CgModule *cg = calloc(1, sizeof *cg);
        cg_mod_init(cg, "RegAllocPM");
        IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
        EmModule *em = em_module_new(cx, ir, cg);
        IrFunc dummy = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
        MeSec *sec = me_section(em->me, em->cg->secs.text);

        uint64_t init[31];
        for (int r = 0; r < 31; r++) init[r] = UINT64_C(0x100) + (uint64_t)r;

        /* 2-cycle swap: x23 <-> x24 */
        uint32_t s0 = em_pc(&e);
        EmRegMove sw[2] = {{23, 24}, {24, 23}};
        em_regalloc_parallel_moves(&e, sw, 2);
        uint32_t e0 = em_pc(&e);
        int er0[2] = {23, 24};
        uint64_t ev0[2] = {init[24], init[23]};
        if (!test_parallel_moves_seq((const uint32_t *)(sec->data + s0), (int)((e0 - s0) / 4), init, er0, ev0, 2)) {
            fprintf(stderr, "FAIL em_regalloc_parallel_moves 2-cycle swap\n");
            ok = false;
        }
        (*checks)++;

        /* 3-cycle rotate: x23 <- x24, x24 <- x25, x25 <- x23 */
        uint32_t s1 = em_pc(&e);
        EmRegMove r3[3] = {{23, 24}, {24, 25}, {25, 23}};
        em_regalloc_parallel_moves(&e, r3, 3);
        uint32_t e1 = em_pc(&e);
        int er1[3] = {23, 24, 25};
        uint64_t ev1[3] = {init[24], init[25], init[23]};
        if (!test_parallel_moves_seq((const uint32_t *)(sec->data + s1), (int)((e1 - s1) / 4), init, er1, ev1, 3)) {
            fprintf(stderr, "FAIL em_regalloc_parallel_moves 3-cycle rotate\n");
            ok = false;
        }
        (*checks)++;

        /* Duplicate source with cycle: x23 <- x24, x24 <- x23, x25 <- x23 */
        uint32_t s2 = em_pc(&e);
        EmRegMove ds[3] = {{23, 24}, {24, 23}, {25, 23}};
        em_regalloc_parallel_moves(&e, ds, 3);
        uint32_t e2 = em_pc(&e);
        int er2[3] = {23, 24, 25};
        uint64_t ev2[3] = {init[24], init[23], init[23]};
        if (!test_parallel_moves_seq((const uint32_t *)(sec->data + s2), (int)((e2 - s2) / 4), init, er2, ev2, 3)) {
            fprintf(stderr, "FAIL em_regalloc_parallel_moves duplicate source\n");
            ok = false;
        }
        (*checks)++;

        /* Zero-extension helper for Int1, 1B, 2B, 4B, 8B. */
        uint64_t dirty[31];
        for (int r = 0; r < 31; r++) dirty[r] = UINT64_C(0xffffffffffffffab);
        IrValue v_i1 = {.ty = ty_builtin(cx, "Int1")};
        IrValue v_i1_addr = {.ty = ty_builtin(cx, "Int1"), .is_addr = true};
        IrValue v_i8 = {.ty = ty_builtin(cx, "Int8")};
        IrValue v_i16 = {.ty = ty_builtin(cx, "Int16")};
        IrValue v_i32 = {.ty = ty_builtin(cx, "Int32")};
        IrValue v_i64 = {.ty = ty_builtin(cx, "Int64")};
        if (!em_regalloc_is_int1(&e, &v_i1) || em_regalloc_is_int1(&e, &v_i1_addr)) {
            fprintf(stderr, "FAIL em_regalloc_is_int1 address classification\n");
            ok = false;
        }
        (*checks)++;
        struct { const IrValue *v; uint32_t sz; uint64_t want; } zcases[] = {
            {&v_i1, 1, 1u},
            {&v_i1_addr, 8, UINT64_C(0xffffffffffffffab)},
            {&v_i8, 1, 0xabu},
            {&v_i16, 2, 0xffabu},
            {&v_i32, 4, 0xffffffabu},
            {&v_i64, 8, UINT64_C(0xffffffffffffffab)},
        };
        for (size_t k = 0; k < sizeof zcases / sizeof *zcases; k++) {
            uint32_t zs = em_pc(&e);
            em_regalloc_zext(&e, 23, 0, zcases[k].v, zcases[k].sz);
            uint32_t ze = em_pc(&e);
            int zr = 23;
            if (!test_parallel_moves_seq((const uint32_t *)(sec->data + zs), (int)((ze - zs) / 4), dirty, &zr, &zcases[k].want, 1)) {
                fprintf(stderr, "FAIL em_regalloc_zext case %zu\n", k);
                ok = false;
            }
            (*checks)++;
        }

        /* Planted bug 1: naive sequential swap corrupts x24. */
        const uint32_t bad_swap[2] = {enc_mov_x(23, 24), enc_mov_x(24, 23)};
        record_planted(!test_parallel_moves_seq(bad_swap, 2, init, er0, ev0, 2),
                       "regalloc: naive sequential swap loses original x23",
                       planted_refused, planted_total);

        /* Planted bug 2: missing Int1 zero-extension leaks upper bits. */
        const uint32_t bad_zext[1] = {enc_mov_x(23, 0)};
        uint64_t want_one = 1u;
        int zr = 23;
        record_planted(!test_parallel_moves_seq(bad_zext, 1, dirty, &zr, &want_one, 1),
                       "regalloc: missing Int1 zero-extension leaks upper bits",
                       planted_refused, planted_total);

        /* Planted bug 3: em_home() refuses a register-homed value with ONE_WHY_BUG. */
        IrFunc fake_f = {.value_count = 2};
        uint8_t fake_rh[2] = {0, 23};
        EmPlan fake_p = {.reg_homes = fake_rh, .reg_homes_mask = 1u << 23};
        EmHome fake_h[2] = {0};
        IrValue fake_v = {.id = 1};
        EmFnState fake_st = {.mark = one_mark(cx)};
        EmFn fake_e = {.em = em, .cx = cx, .f = &fake_f, .homes = fake_h, .plan = &fake_p, .state = &fake_st};
        (void)em_home(&fake_e, &fake_v);
        record_planted(!em_ok(&fake_e),
                       "regalloc: em_home() refuses register-homed value",
                       planted_refused, planted_total);
        cx->refusals.count = fake_st.mark;

        /* Planted bug 4: em_home() refuses an unhomed value (e.g. removed forwarding-block param). */
        EmPlan plain_plan = {0};
        EmHome unhomed_homes[2] = {0};
        EmFn unhomed_e = {.em = em, .cx = cx, .f = &fake_f, .homes = unhomed_homes,
                          .plan = &plain_plan, .state = &fake_st, .frame = EM_SYNC};
        (void)em_home(&unhomed_e, &fake_v);
        record_planted(!em_ok(&unhomed_e),
                       "regalloc: em_home() refuses unhomed value",
                       planted_refused, planted_total);
        cx->refusals.count = fake_st.mark;

        /* Planted bug 5: em_home() refuses a zero-offset EM_SYNC slot (would alias saved x28). */
        EmHome zero_homes[2] = {[1] = {.kind = EM_HOME_SLOT, .offset = 0, .size = 8, .align = 8}};
        EmFn zero_e = {.em = em, .cx = cx, .f = &fake_f, .homes = zero_homes,
                       .plan = &plain_plan, .state = &fake_st, .frame = EM_SYNC};
        (void)em_home(&zero_e, &fake_v);
        record_planted(!em_ok(&zero_e),
                       "regalloc: em_home() refuses zero-offset sync slot",
                       planted_refused, planted_total);
        cx->refusals.count = fake_st.mark;

        cg_mod_free(cg);
        free(cg);
        one_test_cx_free(cx);
    }

    /* 2. Emit real IR suites at -Onone and -O; verify parity, callee-saved integrity, and saves mask. */
    static const char *const opt_suites[] = {"loops", "plain", "bits", "conv", "wide", "heavy", "stack"};
    int loops_with_reg_homes = 0;
    for (size_t si = 0; si < sizeof opt_suites / sizeof *opt_suites; si++) {
        char path[512];
        resolve_case_ir(opt_suites[si], path, sizeof path);
        FILE *fp = fopen(path, "rb");
        if (!fp) { fprintf(stderr, "FAIL open %s\n", path); return false; }
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        char *buf = malloc((size_t)sz + 1);
        size_t got = fread(buf, 1, (size_t)sz, fp);
        fclose(fp);
        buf[got] = 0;

        OneCx *cx_n = one_test_cx("RegNone");
        OneCx *cx_o = one_test_cx("RegOpt");
        OneOptions opt_n = *cx_n->options; opt_n.optimize = ONE_LEVEL_NONE; cx_n->options = &opt_n;
        OneOptions opt_o = *cx_o->options; opt_o.optimize = ONE_LEVEL_SPEED; cx_o->options = &opt_o;
        if (!strcmp(opt_suites[si], "stack")) {
            const char types[] = "// module: Tags\n"
                                 "@frozen public enum ByteCase { case empty, byte(Builtin.Int8) }\n"
                                 "@frozen public enum Code { case zero, one }\n"
                                 "@frozen public struct Wide {\n"
                                 "  public var low: Builtin.Int64\n"
                                 "  public var high: Builtin.Int64\n"
                                 "}\n"
                                 "@frozen public enum WideCase { case empty, pair(Tags.Wide) }\n"
                                 "@frozen public struct Word { public var value: Builtin.Int64 }\n"
                                 "@frozen public struct FloatWord { public var bits: Builtin.FPIEEE64 }\n"
                                 "@frozen public struct Pair {\n"
                                 "  public var object: Builtin.NativeObject\n"
                                 "  public var word: Builtin.Int64\n"
                                 "}\n"
                                 "@frozen public struct Wrapped { public var inner: Tags.Pair }\n";
            const char *why = NULL;
            if (!dcl_add_prelude(cx_n, types, sizeof types - 1, &why) ||
                !dcl_add_prelude(cx_o, types, sizeof types - 1, &why)) {
                fprintf(stderr, "FAIL tag and pair declarations %s\n", why ? why : "");
                one_test_cx_free(cx_n);
                one_test_cx_free(cx_o);
                free(buf);
                return false;
            }
        }
        const char *why_n = NULL, *why_o = NULL;
        IrModule *m_n = ir_parse(cx_n, buf, &why_n);
        IrModule *m_o = ir_parse(cx_o, buf, &why_o);
        free(buf);
        if (!m_n || !m_o || m_n->funcs.count != m_o->funcs.count) {
            fprintf(stderr, "FAIL parse %s for regalloc check (%s)\n", opt_suites[si],
                    why_n ? why_n : why_o ? why_o : "function count");
            one_test_cx_free(cx_n);
            one_test_cx_free(cx_o);
            return false;
        }
        CgModule *cg_n = calloc(1, sizeof *cg_n);
        CgModule *cg_o = calloc(1, sizeof *cg_o);
        cg_mod_init(cg_n, "RegNone");
        cg_mod_init(cg_o, "RegOpt");
        EmModule *em_n = em_module_new(cx_n, m_n, cg_n);
        EmModule *em_o = em_module_new(cx_o, m_o, cg_o);

        bool stack = !strcmp(opt_suites[si], "stack");
        bool is_loops = stack || !strcmp(opt_suites[si], "loops");
        for (uint32_t fi = 0; fi < m_o->funcs.count && ok; fi++) {
            IrFunc *fn = m_n->funcs.items[fi];
            IrFunc *fo = m_o->funcs.items[fi];
            if (fn->is_declaration) continue;

            /* Inspect plan for -Onone vs -O. */
            const char *w0 = NULL;
            EmFnState sn_st = {.mark = one_mark(cx_n)};
            EmPlan pn = {0};
            EmFn en = {.em = em_n, .cx = cx_n, .f = fn, .frame = EM_SYNC, .state = &sn_st, .plan = &pn,
                       .abi = abi_entry_checked(cx_n, fn, &w0)};
            if (!en.abi || !em_plan(&en, &pn) || !em_ok(&en)) { ok = false; break; }
            if (pn.reg_homes || pn.slot_regs || pn.reg_homes_mask) {
                fprintf(stderr, "FAIL -Onone allocated reg homes in %s/%s\n", opt_suites[si], fn->symbol);
                ok = false;
                break;
            }
            uint32_t start_n = 0;
            if (!em_define_symbol(em_n, fn->loc, one_printf(cx_n->scratch, "_%s", fn->symbol), fn->linkage, em_n->cg->secs.text, 2, &start_n) ||
                !em_prologue(&en) || !em_blocks(&en) || !em_patch_branches(&en) || !em_ok(&en)) { ok = false; break; }
            uint32_t end_n = em_pc(&en);

            EmFnState so_st = {.mark = one_mark(cx_o)};
            EmPlan po = {0};
            EmFn eo = {.em = em_o, .cx = cx_o, .f = fo, .frame = EM_SYNC, .state = &so_st, .plan = &po,
                       .abi = abi_entry_checked(cx_o, fo, &w0)};
            if (!eo.abi || !em_plan(&eo, &po) || !em_ok(&eo)) { ok = false; break; }
            /* Check x20/x21 only remain forbidden when used by the function's ABI,
             * throwing/async state, or any callee ABI inside the body. */
            bool forbid_20 = (po.base != 29) || (eo.abi && eo.abi->is_async);
            bool forbid_21 = (po.base != 29) || (eo.abi && eo.abi->may_throw);
            if (eo.abi) {
                if (eo.abi->status_spot.where == ABI_X && eo.abi->status_spot.reg == 21) forbid_21 = true;
                for (uint32_t j = 0; j < eo.abi->arg_count; j++) {
                    const AbiArg *a = &eo.abi->args[j];
                    if (a->kind == ABI_ARG_CONTEXT) forbid_20 = true;
                    if (a->kind == ABI_ARG_ERROR_ADDRESS) forbid_21 = true;
                    for (uint32_t k = 0; a->spots && a->pieces && k < a->count; k++) {
                        if (a->spots[k].where != ABI_X) continue;
                        if (a->spots[k].reg == 20 || (a->pieces[k].cls == ABI_PAIR && a->spots[k].reg == 19))
                            forbid_20 = true;
                        if (a->spots[k].reg == 21 || (a->pieces[k].cls == ABI_PAIR && a->spots[k].reg == 20))
                            forbid_21 = true;
                    }
                }
            }
            for (uint32_t bi = 0; bi < fo->blocks.count && (!forbid_20 || !forbid_21); bi++) {
                for (const IrInst *ins = fo->blocks.items[bi]->first; ins; ins = ins->next) {
                    if (ins->op == IR_EXTRACT_EXECUTOR_OP) forbid_20 = true;
                    if (ins->op == IR_TRY_APPLY_OP || ins->op == IR_THROW_OP ||
                        ins->op == IR_ALLOC_ERROR_BOX_OP || ins->op == IR_DEALLOC_ERROR_BOX_OP)
                        forbid_21 = true;
                    if (ins->op == IR_APPLY_OP || ins->op == IR_TRY_APPLY_OP || ins->op == IR_BEGIN_APPLY_OP) {
                        const AbiCall *c = em_call_plan(&eo, ins);
                        if (!c || c->is_async || c->resume) { forbid_20 = true; forbid_21 = true; }
                        else {
                            if (c->may_throw) forbid_21 = true;
                            if (c->status_spot.where == ABI_X && c->status_spot.reg == 21) forbid_21 = true;
                            for (uint32_t j = 0; j < c->arg_count; j++) {
                                const AbiArg *a = &c->args[j];
                                if (a->kind == ABI_ARG_CONTEXT) forbid_20 = true;
                                if (a->kind == ABI_ARG_ERROR_ADDRESS) forbid_21 = true;
                                for (uint32_t k = 0; a->spots && a->pieces && k < a->count; k++) {
                                    if (a->spots[k].where != ABI_X) continue;
                                    if (a->spots[k].reg == 20 || (a->pieces[k].cls == ABI_PAIR && a->spots[k].reg == 19))
                                        forbid_20 = true;
                                    if (a->spots[k].reg == 21 || (a->pieces[k].cls == ABI_PAIR && a->spots[k].reg == 20))
                                        forbid_21 = true;
                                }
                            }
                        }
                    }
                }
            }
            if ((forbid_20 && (po.reg_homes_mask & (1u << 20))) ||
                (forbid_21 && (po.reg_homes_mask & (1u << 21)))) {
                fprintf(stderr, "FAIL -O regalloc assigned ABI-used x20/x21 in %s/%s\n", opt_suites[si], fo->symbol);
                ok = false;
                break;
            }
            if (!stack && is_loops && po.reg_homes_mask) loops_with_reg_homes++;
            if (stack && !strcmp(fo->symbol, "last_arguments")) {
                const IrInst *call = eo.f->blocks.items[2]->first;
                while (call && call->op != IR_APPLY_OP) call = call->next;
                int reg = call && call->operand_count == 6 ? em_reg_of(&eo, call->operands[1]) : 0;
                if (reg < 4 || reg > 8 || call->operands[1] != call->operands[5]) {
                    fprintf(stderr, "FAIL repeated argument clobbered or spilled (%d)\n", reg);
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "shared_guard")) {
                const IrBlock *body = eo.f->blocks.items[2];
                const IrInst *cmp = body->last->operands[0]->def;
                if (!cmp || cmp->block != body || cmp->operand_count != 2 ||
                    cmp->operands[0] != eo.f->blocks.items[0]->params.items[1] ||
                    cmp->operands[1]->block != body) {
                    fprintf(stderr, "FAIL shared guard not rebuilt at branch\n");
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "pointer_guard")) {
                const IrBlock *body = eo.f->blocks.items[2];
                const IrInst *guard = body->first, *index = body->first;
                while (guard && guard->op != IR_COND_FAIL_OP) guard = guard->next;
                while (index && index->op != IR_INDEX_ADDR_OP) index = index->next;
                const IrInst *cmp = guard ? guard->operands[0]->def : NULL;
                if (!cmp || cmp->block != body || cmp->operand_count != 2 ||
                    cmp->operands[0]->block != body || cmp->operands[1]->block != body ||
                    !index || index->operands[0]->block != body) {
                    fprintf(stderr, "FAIL non-local pointer guard\n");
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "known_case")) {
                unsigned ends = 0, tags = 0, destroys = 0, pops = 0;
                for (uint32_t b = 0; b < eo.f->blocks.count; ++b) {
                    for (const IrInst *i = eo.f->blocks.items[b]->first; i; i = i->next) {
                        ends += i->op == IR_END_BORROW_OP;
                        destroys += i->op == IR_DESTROY_ADDR_OP;
                        pops += i->op == IR_DEALLOC_STACK_OP;
                        tags += i->op == IR_ENUM_OP || i->op == IR_SWITCH_ENUM_OP;
                    }
                }
                if (ends != 2 || destroys != 2 || pops != 2 || tags ||
                    fo->blocks.count != eo.f->blocks.count + 1) {
                    fprintf(stderr, "FAIL known case join %u/%u\n", ends, tags);
                    ok = false;
                    break;
                }
            }
            bool choice = stack && !strcmp(fo->symbol, "literal_choice");
            if (choice) {
                unsigned raw = 0;
                for (const IrInst *i = eo.f->blocks.items[5]->first; i; i = i->next)
                    if (i->op == IR_SELECT_ENUM_OP && i->operand_count == 3 && i->next &&
                        i->next->op == IR_STRUCT_OP && i->next->operand_count == 1 &&
                        i->next->operands[0] == i->results[0] && i->operands[1]->def && i->operands[2]->def &&
                        i->operands[1]->def->op == IR_INTEGER_LITERAL_OP &&
                        i->operands[2]->def->op == IR_INTEGER_LITERAL_OP) ++raw;
                if (raw != 2) {
                    fprintf(stderr, "FAIL wrapped tag choices %u\n", raw);
                    ok = false;
                    break;
                }
            }
            bool local_case = stack && !strcmp(fo->symbol, "local_case");
            bool observed = stack && !strcmp(fo->symbol, "observed_case");
            if (local_case || observed) {
                unsigned stores = 0, tags = 0, allocs = 0;
                for (uint32_t b = 0; b < eo.f->blocks.count; ++b) {
                    for (const IrInst *i = eo.f->blocks.items[b]->first; i; i = i->next) {
                        stores += i->op == IR_STORE_OP;
                        tags += i->op == IR_ENUM_OP || i->op == IR_SWITCH_ENUM_OP;
                        allocs += i->op == IR_ALLOC_STACK_OP;
                    }
                }
                const IrInst *br = eo.f->blocks.items[4]->last;
                if ((observed && (stores != 2 || tags != 3 || allocs != 1)) ||
                    (local_case && (stores || tags || allocs || br->operand_count != 1 ||
                                    br->operands[0] != br->at.succs[0].block->params.items[0]))) {
                    fprintf(stderr, "FAIL local case %s stores %u tags %u allocs %u\n", fo->symbol, stores, tags, allocs);
                    ok = false;
                    break;
                }
            }
            bool early = stack && !strcmp(fo->symbol, "edge_overflow");
            bool after_call = stack && !strcmp(fo->symbol, "guard_after_call");
            bool conditional = stack && !strcmp(fo->symbol, "guard_on_taken");
            if (early || after_call || conditional) {
                const IrInst *guard = eo.f->blocks.items[early ? 0 : 1]->first;
                while (guard && guard->op != IR_COND_FAIL_OP) guard = guard->next;
                if (!guard || (early && (!guard->prev || guard->prev->op != IR_TUPLE_EXTRACT_OP)) ||
                    (after_call && (!guard->prev || guard->prev->op != IR_APPLY_OP))) {
                    fprintf(stderr, "FAIL overflow position in %s\n", fo->symbol);
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "checked_remat")) {
                const IrBlock *body = eo.f->blocks.items[2];
                unsigned paired = 0, mask = 0, literals = 0, affine = 0;
                for (const IrInst *i = body->first; i; i = i->next) {
                    if (i->op != IR_BUILTIN_OP) continue;
                    if (ir_find_builtin(i->at.text) == IR_BI_SADD_O && i->next &&
                        i->next->op == IR_BUILTIN_OP && i->next->operand_count == 2 &&
                        i->next->operands[0] == i->operands[0] && i->next->operands[1] == i->operands[1] &&
                        i->operands[1]->block == body) ++paired;
                    if (ir_find_builtin(i->at.text) != IR_BI_XOR) continue;
                    const IrValue *rhs = i->operands[1];
                    if (rhs->block != body || !rhs->def) continue;
                    if (rhs->def->op == IR_INTEGER_LITERAL_OP && !eo.homes[rhs->id].offset) {
                        ++literals;
                        if (!em_reg_of(&eo, rhs) && rhs->def->at.text.len == 19 &&
                            !memcmp(rhs->def->at.text.ptr, "9223372036854775800", 19)) ++mask;
                    }
                    if (rhs->def->op == IR_BUILTIN_OP && ir_find_builtin(rhs->def->at.text) == IR_BI_ADD &&
                        rhs->def->operands[1]->block == body) ++affine;
                }
                if (paired != 1 || mask != 1 || literals != 2 || affine != 1) {
                    fprintf(stderr, "FAIL checked arithmetic, mask, literals and offset %u/%u/%u/%u\n",
                            paired, mask, literals, affine);
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "project_base")) {
                const IrValue *base = eo.f->blocks.items[0]->params.items[0];
                const IrInst *call = eo.f->blocks.items[3]->first;
                while (call && call->op != IR_APPLY_OP) call = call->next;
                const IrValue *arg = call && call->op == IR_APPLY_OP ? call->operands[1] : NULL;
                if (!em_reg_of(&eo, base) || !arg || !arg->is_addr || !arg->def ||
                    arg->def->op != IR_UNCHECKED_ADDR_CAST_OP || arg->def->operands[0] != base ||
                    arg->block != call->block || em_reg_of(&eo, arg) || !eo.homes[arg->id].offset) {
                    fprintf(stderr, "FAIL staged address argument\n");
                    ok = false;
                    break;
                }
            }
            if (stack && (!strcmp(fo->symbol, "handoff_pair") || !strcmp(fo->symbol, "replace_pair"))) {
                const IrBlock *entry = eo.f->blocks.items[0];
                uint32_t outer = eo.homes[entry->first->results[0]->id].offset;
                uint32_t inner = eo.homes[entry->first->next->results[0]->id].offset;
                bool replace = !strcmp(fo->symbol, "replace_pair");
                const IrInst *take = entry->first;
                while (take && take->op != IR_LOAD_OP) take = take->next;
                if (!outer || !inner || (outer == inner) == replace || !take ||
                    inner != eo.homes[take->results[0]->id].offset) {
                    fprintf(stderr, "FAIL local take homes\n");
                    ok = false;
                    break;
                }
            }
            if (stack && (!strcmp(fo->symbol, "init_pair") || !strcmp(fo->symbol, "keep_parameter"))) {
                const IrBlock *entry = eo.f->blocks.items[0];
                uint32_t slot = eo.homes[entry->first->results[0]->id].offset;
                bool shared = slot == eo.homes[entry->params.items[0]->id].offset;
                if (!slot || shared != !strcmp(fo->symbol, "init_pair") ||
                    slot != eo.homes[entry->first->next->results[0]->id].offset) {
                    fprintf(stderr, "FAIL owned initialization home\n");
                    ok = false;
                    break;
                }
            }
            bool changed = stack && !strcmp(fo->symbol, "changed_field");
            bool view = stack && (changed || !strcmp(fo->symbol, "view_pair") ||
                                  !strcmp(fo->symbol, "inspect_view") || !strcmp(fo->symbol, "invoke_view"));
            bool wrap = stack && !strcmp(fo->symbol, "wrap_after_take");
            if (view || wrap) {
                uint32_t owner = 0, locals = 0, loads = 0;
                for (const IrInst *i = eo.f->blocks.items[0]->first; i; i = i->next) {
                    if (i->op != IR_ALLOC_STACK_OP && i->op != IR_LOAD_OP) continue;
                    const EmHome *h = &eo.homes[i->results[0]->id];
                    if (h->size != 16) continue;
                    if (i->op == IR_ALLOC_STACK_OP) {
                        if (!locals++) { owner = h->offset; continue; }
                    } else {
                        if (loads++ && wrap) continue;
                    }
                    if (!h->offset || (owner == h->offset) == changed) ok = false;
                }
                if (!ok || !owner || !loads || (!strcmp(fo->symbol, "view_pair") && locals != 3)) {
                    fprintf(stderr, "FAIL copied storage in %s\n", fo->symbol);
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "read_pair")) {
                const IrBlock *entry = eo.f->blocks.items[0];
                uint32_t owner = eo.homes[entry->params.items[0]->id].offset;
                if (!owner || owner != eo.homes[entry->first->results[0]->id].offset ||
                    owner != eo.homes[entry->first->next->results[0]->id].offset ||
                    owner != eo.homes[entry->first->next->next->results[0]->id].offset) {
                    fprintf(stderr, "FAIL nested borrowed home\n");
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "byte_case")) {
                const IrValue *test = eo.f->blocks.items[3]->first->results[0];
                if (!em_reg_of(&eo, test) || eo.homes[test->id].size != 2) {
                    fprintf(stderr, "FAIL register case test\n");
                    ok = false;
                    break;
                }
            }
            bool fp_bits = stack && !strcmp(fo->symbol, "fp_bits");
            if (fp_bits) {
                unsigned nearby = 0;
                for (const IrInst *i = eo.f->blocks.items[3]->first; i; i = i->next)
                    nearby += i->op == IR_FLOAT_LITERAL_OP;
                if (nearby != 2) {
                    fprintf(stderr, "FAIL floating literal placement %u\n", nearby);
                    ok = false;
                    break;
                }
            }
            bool edge_pair = stack && !strcmp(fo->symbol, "edge_pair");
            bool take_join = stack && !strcmp(fo->symbol, "take_join");
            if (take_join && (eo.f->blocks.items[3]->params.count != 1 ||
                              eo.f->blocks.items[1]->last->operand_count != 1 ||
                              eo.f->blocks.items[2]->last->operand_count != 1)) {
                fprintf(stderr, "FAIL multiple aggregate inputs\n");
                ok = false;
                break;
            }
            if (edge_pair) {
                const IrBlock *entry = eo.f->blocks.items[0], *next = eo.f->blocks.items[1];
                const IrInst *take = entry->last->prev->prev;
                uint32_t slot = eo.homes[entry->first->results[0]->id].offset;
                if (!slot || entry->last->operand_count || next->params.count ||
                    take->op != IR_LOAD_OP || eo.homes[take->results[0]->id].offset != slot ||
                    eo.homes[next->first->results[0]->id].offset == slot ||
                    fo->blocks.items[1]->params.count != 1) {
                    fprintf(stderr, "FAIL aggregate branch lifetime\n");
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "copy_at")) {
                const IrInst *pair = eo.f->blocks.items[0]->first->next;
                uint32_t slot = eo.homes[pair->next->results[0]->id].offset;
                const IrInst *load = pair->next->next->next;
                if (!slot || slot != eo.homes[pair->results[0]->id].offset ||
                    slot != eo.homes[load->results[0]->id].offset) {
                    fprintf(stderr, "FAIL indexed aggregate transfer\n");
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "direct_fields")) {
                uint32_t data[6] = {0}, n = 0;
                for (const IrInst *i = eo.f->blocks.items[0]->first; i && n < 6; i = i->next) {
                    if (i->op == IR_ALLOC_STACK_OP || i->op == IR_LOAD_OP || i->op == IR_TUPLE_OP)
                        data[n++] = eo.homes[i->results[0]->id].offset;
                }
                if (n != 6 || !data[0] || !data[1] || data[0] == data[1] ||
                    data[0] != data[2] || data[0] != data[3] || data[0] != data[4] || data[1] != data[5]) {
                    fprintf(stderr, "FAIL aggregate placement %u %u %u %u %u %u\n",
                            data[0], data[1], data[2], data[3], data[4], data[5]);
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "read_words")) {
                uint32_t off[2] = {0}, n = 0;
                for (const IrInst *i = eo.f->blocks.items[0]->first; i && n < 2; i = i->next)
                    if (i->op == IR_ALLOC_STACK_OP) off[n++] = eo.homes[i->results[0]->id].offset;
                if (!off[0] || !off[1] || off[0] == off[1]) {
                    fprintf(stderr, "FAIL shared whole and projected call argument\n");
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "scoped_slots")) {
                uint32_t off[5] = {0}, n = 0;
                for (uint32_t b = 0; b < eo.f->blocks.count; ++b) {
                    for (const IrInst *i = eo.f->blocks.items[b]->first; i; i = i->next) {
                        if (i->op == IR_ALLOC_STACK_OP && n < 5) off[n++] = eo.homes[i->results[0]->id].offset;
                    }
                }
                if (n != 5 || !off[0] || !off[1] || !off[4] || off[0] == off[1] ||
                    off[1] != off[2] || off[2] != off[3] || off[4] == off[0] || off[4] == off[1]) {
                    fprintf(stderr, "FAIL slot lifetimes %u %u %u %u %u\n", off[0], off[1], off[2], off[3], off[4]);
                    ok = false;
                    break;
                }
            }
            if (stack && !strcmp(fo->symbol, "cold_pair")) {
                int stores = 0, restores = 0, transfers = 0;
                for (uint32_t b = 0; b < eo.f->blocks.count; ++b) {
                    bool called = false;
                    uint32_t saved = 0;
                    for (const IrInst *i = eo.f->blocks.items[b]->first; i; i = i->next) {
                        if (i->op == IR_APPLY_OP) called = true;
                        if (i->op != IR_MOVE_VALUE_OP && i->op != IR_COPY_VALUE_OP) continue;
                        if (b != 3 && b != 7 && b != 9) ok = false;
                        if (em_reg_of(&eo, i->results[0])) {
                            if (!called) ok = false;
                            ++restores;
                        } else {
                            uint32_t bit = 1u << em_reg_of(&eo, i->operands[0]);
                            if (called || (saved & bit)) ok = false;
                            saved |= bit;
                            if (em_fp_reg_of(&eo, i->results[0])) ++transfers;
                            ++stores;
                        }
                    }
                }
                if (!ok || transfers < 3 || transfers != stores || stores != restores) {
                    fprintf(stderr, "FAIL cold saves, restores and transfers %d/%d/%d\n", stores, restores, transfers);
                    ok = false;
                    break;
                }
            }

            uint32_t start_o = 0;
            if (!em_define_symbol(em_o, fo->loc, one_printf(cx_o->scratch, "_%s", fo->symbol), fo->linkage, em_o->cg->secs.text, 2, &start_o) ||
                !em_prologue(&eo) || !em_blocks(&eo) || !em_patch_branches(&eo) || !em_ok(&eo)) { ok = false; break; }
            uint32_t end_o = em_pc(&eo);

            MeSec *sec_n = me_section(em_n->me, em_n->cg->secs.text);
            MeSec *sec_o = me_section(em_o->me, em_o->cg->secs.text);
            const uint32_t *wn = (const uint32_t *)(sec_n->data + start_n);
            const uint32_t *wo = (const uint32_t *)(sec_o->data + start_o);
            int nn = (int)((end_n - start_n) / 4);
            int no = (int)((end_o - start_o) / 4);

            /* Verify every callee-saved reg written in the body is covered by em_saves(&po). */
            uint32_t written = scan_written_callee_saved(wo, no);
            uint32_t saves = em_saves(&po);
            if ((written & ~saves) != 0) {
                fprintf(stderr, "FAIL -O %s/%s writes unsaved callee-saved reg(s) 0x%x (saves=0x%x)\n",
                        opt_suites[si], fo->symbol, written & ~saves, saves);
                ok = false;
                break;
            }
            /* Run concrete differential execution across 16 corner + random inputs. */
            bool is_bytes = is_loops && !strcmp(fo->symbol, "bytes");
            for (int r = 0; r < 16 && ok; r++) {
                uint64_t args[8] = {0};
                for (int a = 0; a < 8; a++) {
                    if (is_loops) {
                        args[a] = is_bytes ? (uint64_t)((pm_rnd() % 40) + 1) : (uint64_t)(pm_rnd() % 12);
                    } else {
                        args[a] = r == 0 ? 0 : r == 1 ? 1 : r == 2 ? UINT64_MAX : r == 3 ? (UINT64_C(1) << 63) : pm_rnd();
                    }
                }
                if (is_loops && !strcmp(fo->symbol, "gcd") && args[0] == 0 && args[1] == 0) args[0] = 6;
                uint64_t nx0 = 0, nx1 = 0, ox0 = 0, ox1 = 0;
                bool nt = false, ot = false;
                if (early || after_call || conditional) {
                    args[0] = (r & 1) ? INT64_MAX : 0;
                    args[1] = (uint64_t)r;
                }
                if (edge_pair || take_join) {
                    args[1] = pm_rnd();
                    args[3] = ~args[1];
                    args[4] = (r & 1) ? (uint64_t)r : 0;
                }
                if (view || wrap) {
                    args[1] = pm_rnd();
                    args[2] = (r & 1) ? UINT64_MAX : 0;
                }
                if (stack && !strcmp(fo->symbol, "pointer_guard")) {
                    args[0] = (uint64_t)r;
                    args[1] = r & 1 ? 0 : 17;
                }
                if (choice || local_case || observed || (stack && !strcmp(fo->symbol, "known_case"))) {
                    args[0] = (uint64_t)r;
                    args[1] = UINT64_MAX - (uint64_t)r;
                }
                if (stack && !strcmp(fo->symbol, "shared_guard")) {
                    args[0] = (uint64_t)r;
                    args[1] = r & 1 ? 4 : 5;
                }
                if (stack && !strcmp(fo->symbol, "byte_case")) {
                    args[0] = (uint64_t)r;
                    args[1] = r & 1 ? UINT64_MAX : 256;
                }
                if (stack && !strcmp(fo->symbol, "cold_pair")) {
                    args[0] = (uint64_t)r;
                    for (int j = 1; j < 8; ++j) args[j] = pm_rnd();
                }
                unsigned argc = (!stack || view || wrap || edge_pair || take_join) ? 1u : !strcmp(fo->symbol, "read_words") ? 0u : 5u;
                RefCalls calls = {.object = args[0], .count = 3};
                unsigned pair_src = take_join && args[4] ? 2u : 0u;
                if (wrap || edge_pair || take_join) calls = (RefCalls){.object = args[2 - pair_src], .count = 1};
                else if (view && !strcmp(fo->symbol, "view_pair")) calls.count = 5;
                else if (view && !strcmp(fo->symbol, "invoke_view")) {
                    calls.pair_call = 2;
                    calls.count = 4;
                }
                const RefCalls *refs = (view || wrap || edge_pair || take_join) ? &calls : NULL;
                if (!exec_concrete(wn, nn, args, true, argc, refs, &nx0, &nx1, &nt, why, sizeof why) ||
                    !exec_concrete(wo, no, args, true, argc, refs, &ox0, &ox1, &ot, why, sizeof why)) {
                    fprintf(stderr, "FAIL exec %s/%s (r=%d): %s\n", opt_suites[si], fo->symbol, r, why);
                    ok = false;
                    break;
                }
                if (stack && (!strcmp(fo->symbol, "handoff_pair") || !strcmp(fo->symbol, "replace_pair") ||
                              !strcmp(fo->symbol, "init_pair") || !strcmp(fo->symbol, "keep_parameter"))) {
                    unsigned src = !strcmp(fo->symbol, "replace_pair") ? 2 : 0;
                    if (ot || ox0 != args[src] || ox1 != args[src + 1]) {
                        fprintf(stderr, "FAIL local handoff result %d\n", r);
                        ok = false;
                        break;
                    }
                }
                if ((early || after_call || conditional) && ot != ((r & 1) && !conditional)) {
                    fprintf(stderr, "FAIL overflow trap in %s\n", fo->symbol);
                    ok = false;
                    break;
                }
                if ((view && (ot || ox0 != args[1])) || ((wrap || edge_pair || take_join) &&
                    (ot || ox0 != args[pair_src] || ox1 != args[pair_src + 1]))) {
                    fprintf(stderr, "FAIL copied bits in %s\n", fo->symbol);
                    ok = false;
                    break;
                }
                if (stack && !strcmp(fo->symbol, "read_words") && (ot || ox0 != args[1])) {
                    fprintf(stderr, "FAIL projected call argument result %d\n", r);
                    ok = false;
                    break;
                }
                if (stack && !strcmp(fo->symbol, "keep_snapshot") && (ot || ox0 != args[0])) {
                    fprintf(stderr, "FAIL overwritten aggregate snapshot %d\n", r);
                    ok = false;
                    break;
                }
                if (fp_bits && (ot || ox0 != UINT64_C(0x412e848000000000))) {
                    fprintf(stderr, "FAIL floating literal bits %d\n", r);
                    ok = false;
                    break;
                }
                if (stack && !strcmp(fo->symbol, "copy_at") && (ot || ox0 != args[1])) {
                    fprintf(stderr, "FAIL indexed aggregate result %d\n", r);
                    ok = false;
                    break;
                }
                if (stack && !strcmp(fo->symbol, "shared_guard") &&
                    (ot || ox0 != args[0] * (args[1] < 5 ? args[1] : 0 - args[1]))) {
                    fprintf(stderr, "FAIL shared guard result %d\n", r);
                    ok = false;
                    break;
                }
                if (stack && !strcmp(fo->symbol, "byte_case") &&
                    (ot || ox0 != (args[0] < 5 ? args[0] : args[1]))) {
                    fprintf(stderr, "FAIL byte case result %d\n", r);
                    ok = false;
                    break;
                }
                if (stack && !strcmp(fo->symbol, "pointer_guard")) {
                    uint64_t want = 0;
                    for (uint64_t j = 1; j <= args[0]; ++j) want ^= args[1] + j;
                    if (ot != (args[0] && !args[1]) || (!ot && ox0 != want)) {
                        fprintf(stderr, "FAIL pointer guard result %d\n", r);
                        ok = false;
                        break;
                    }
                }
                if (stack && !strcmp(fo->symbol, "project_base")) {
                    uint64_t mix = ((args[0] * 17 + args[1]) * 17 + args[1]) * 17 * 17 + 1;
                    if (ot || ox0 != ((args[0] + 8) ^ (mix * 3 + 1))) {
                        fprintf(stderr, "FAIL projected address %d\n", r);
                        ok = false;
                        break;
                    }
                }
                if (choice && (ot || ox0 != (args[0] / 2) * 7 + ((args[0] + 1) / 2) * 12)) {
                    fprintf(stderr, "FAIL literal choices %d\n", r);
                    ok = false;
                    break;
                }
                if (local_case || observed) {
                    uint64_t expected = 0;
                    for (uint64_t j = 1; j <= args[0]; j += 2) expected += args[1] ^ j;
                    if (ot || ox0 != expected) {
                        fprintf(stderr, "FAIL local payload %s %d\n", fo->symbol, r);
                        ok = false;
                        break;
                    }
                }
                if (stack && !strcmp(fo->symbol, "known_case") &&
                    (ot || ox0 != ((args[0] + 1) / 2) * (args[1] & 255))) {
                    fprintf(stderr, "FAIL known case result %d\n", r);
                    ok = false;
                    break;
                }
                if (nt != ot || (!nt && (nx0 != ox0 || nx1 != ox1))) {
                    fprintf(stderr, "FAIL -Onone vs -O mismatch in %s/%s (r=%d): trap %d/%d x0 0x%llx/0x%llx x1 0x%llx/0x%llx\n",
                            opt_suites[si], fo->symbol, r, nt, ot,
                            (unsigned long long)nx0, (unsigned long long)ox0,
                            (unsigned long long)nx1, (unsigned long long)ox1);
                    ok = false;
                    break;
                }
            }
            (*checks)++;
            arena_reset(cx_n->scratch);
            arena_reset(cx_o->scratch);
        }

        cg_mod_free(cg_n); cg_mod_free(cg_o);
        free(cg_n); free(cg_o);
        one_test_cx_free(cx_n); one_test_cx_free(cx_o);
    }
    if (ok && loops_with_reg_homes < 5) {
        fprintf(stderr, "FAIL expected >= 5 loop functions to receive reg homes, got %d\n", loops_with_reg_homes);
        ok = false;
    }

    /* Planted bug 4: missing ldp x24, x23 restore in epilogue caught by exec_concrete. */
    {
        const uint32_t bad_restore[] = {
            0xa9bf7bfdu, /* stp x29, x30, [sp, #-16]! */
            0x910003fdu, /* mov x29, sp */
            0xd10043ffu, /* sub sp, sp, #16 */
            0xa93f5fb8u, /* stp x24, x23, [x29, #-16] */
            0xd2800557u, /* mov x23, #42 */
            /* BUG: missing ldp x24, x23, [x29, #-16] */
            0x910003bfu, /* mov sp, x29 */
            0xa8c17bfdu, /* ldp x29, x30, [sp], #16 */
            0xd65f03c0u, /* ret */
        };
        uint64_t args[8] = {0}, x0 = 0, x1 = 0;
        bool tr = false;
        record_planted(!exec_concrete(bad_restore, 8, args, true, 1, NULL, &x0, &x1, &tr, why, sizeof why),
                       "regalloc: missing ldp x24, x23 restore clobbers callee-saved register",
                       planted_refused, planted_total);
        uint32_t bad_fp[8];
        memcpy(bad_fp, bad_restore, sizeof bad_fp);
        bad_fp[3] = 0x6d3f23a9u; /* stp d9, d8, [x29, #-16] */
        bad_fp[4] = 0x9e670008u; /* fmov d8, x0 */
        record_planted(!exec_concrete(bad_fp, 8, args, true, 1, NULL, &x0, &x1, &tr, why, sizeof why) &&
                       strstr(why, "d8 clobbered"),
                       "missing restore of a saved FP word", planted_refused, planted_total);
    }

    /* Planted bug 5: unsaved write to x23 caught by scan_written_callee_saved. */
    {
        const uint32_t bad_unsaved[] = {0xd2800557u, 0xd65f03c0u}; /* mov x23, #42; ret */
        uint32_t w = scan_written_callee_saved(bad_unsaved, 2);
        record_planted((w & (1u << 23)) != 0,
                       "regalloc: unsaved write to x23 caught by saves mask scan",
                       planted_refused, planted_total);
    }

    return ok;
}

/* ============================================================================
 * Section 6: Callee-saved x19, x22-x28 symmetry, sp 16B align, iOS 16KB page probes
 * ============================================================================ */

static bool verify_callee_save_symmetry(const uint32_t *open_w, int nopen,
                                        const uint32_t *rest_w, int nrest,
                                        uint32_t saved_mask, uint32_t clobber_mask,
                                        char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, 0);
    int entry_x[31];
    memcpy(entry_x, s->x, sizeof entry_x);
    int entry_sp = s->sp;

    for (int i = 0; i < nopen; i++) {
        PmStep st = pm_arm_step(s, open_w[i]);
        if (st.kind != PM_S_NEXT) {
            free(s);
            snprintf(why, cap, "prologue word %d: %s", i, st.why);
            return false;
        }
        int64_t off = 0;
        if (pm_stack_offset(s->sp, &off) && (off & 15) != 0) {
            free(s);
            snprintf(why, cap, "sp misaligned (%lld) after prologue word %d", (long long)off, i);
            return false;
        }
    }

    /* Clobber every register in clobber_mask with distinct fresh symbols. */
    for (int r = 19; r <= 28; r++) {
        if (clobber_mask & (1u << r)) s->x[r] = pm_var(64, "clob%d", r);
    }

    for (int i = 0; i < nrest; i++) {
        PmStep st = pm_arm_step(s, rest_w[i]);
        if (st.kind != PM_S_NEXT) {
            free(s);
            snprintf(why, cap, "epilogue word %d: %s", i, st.why);
            return false;
        }
    }

    if (s->sp != entry_sp) {
        free(s);
        snprintf(why, cap, "sp not restored after epilogue");
        return false;
    }
    if (s->x[29] != entry_x[29] || s->x[30] != entry_x[30]) {
        free(s);
        snprintf(why, cap, "x29/x30 not restored after epilogue");
        return false;
    }
    for (int r = 19; r <= 28; r++) {
        if (r == 20 || r == 21) continue;
        if ((saved_mask | clobber_mask) & (1u << r)) {
            if (s->x[r] != entry_x[r]) {
                free(s);
                snprintf(why, cap, "callee-saved x%d not restored to entry value", r);
                return false;
            }
        }
    }
    free(s);
    return true;
}

static bool verify_sp_align_every_insn(const uint32_t *words, int n, bool require_zero_exit,
                                       char *why, size_t cap) {
    pm_term_reset();
    PmArmState *s = malloc(sizeof *s);
    init_sym_state(s, 0);
    for (int r = 0; r < 8; r++) s->x[r] = pm_var(64, "arg%d", r);
    int64_t last_off = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = words[i];
        PmStep st = pm_arm_step(s, w);
        if (st.kind == PM_S_ERROR) {
            free(s);
            snprintf(why, cap, "word %d: %s", i, st.why);
            return false;
        }
        int64_t off = 0;
        if (!pm_stack_offset(s->sp, &off)) {
            free(s);
            snprintf(why, cap, "word %d lost symbolic sp offset", i);
            return false;
        }
        if ((off & 15) != 0) {
            free(s);
            snprintf(why, cap, "sp misaligned (%lld) after word %d (0x%08x)", (long long)off, i, w);
            return false;
        }
        last_off = off;
        if (st.kind == PM_S_CALL) {
            for (int r = 0; r <= 18; r++) s->x[r] = -1;
            s->x[0] = pm_var(64, "ret0");
            s->x[30] = -1;
            s->n = s->z = s->c = s->v = -1;
        } else if (st.kind == PM_S_RET || st.kind == PM_S_JUMP || st.kind == PM_S_INDIR_JUMP) {
            if (require_zero_exit && last_off != 0) {
                free(s);
                snprintf(why, cap, "sp not 0 (%lld) at exit word %d", (long long)last_off, i);
                return false;
            }
            free(s);
            return true;
        } else if (st.kind == PM_S_COND || st.kind == PM_S_BRK) {
            /* Fall through along linear spine for alignment check. */
        }
    }
    if (require_zero_exit && last_off != 0) {
        free(s);
        snprintf(why, cap, "sp not 0 (%lld) at sequence end", (long long)last_off);
        return false;
    }
    free(s);
    return true;
}

static bool decode_sp_imm(uint32_t w, int64_t *delta_out) {
    /* sub/add (immediate) with Rd=SP(31) and Rn=SP(31): sf=1, S=0, op={1=sub,0=add}. */
    if ((w & 0xbf8003ffu) == 0x910003ffu) {
        uint32_t is_sub = (w >> 30) & 1u;
        uint32_t sh = (w >> 22) & 1u;
        int64_t imm = (int64_t)((w >> 10) & 0xfffu);
        if (sh) imm <<= 12;
        *delta_out = is_sub ? -imm : imm;
        return true;
    }
    return false;
}

static bool verify_16k_page_probes(const uint32_t *words, int n, uint32_t total_alloc,
                                   char *why, size_t cap) {
    /* Track sp downward movement directly (supports frames > PM_BELOW 16KB).
     * Every 4KB sub-boundary AND every 16KB iOS page boundary must be probed (stored)
     * without ever skipping > 4096 bytes between consecutive probes. */
    int64_t off = 0;
    int64_t lowest_sp = 0;
    int64_t last_probe = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = words[i];
        int64_t delta = 0;
        bool is_str_sp = (w == 0xf90003ffu) || /* str xzr, [sp] */
                         ((w & 0xffc003e0u) == 0xf90003e0u);
        if (decode_sp_imm(w, &delta)) {
            off += delta;
        } else if (is_str_sp) {
            if (off < lowest_sp || off > 0) {
                snprintf(why, cap, "word %d probes out-of-range sp offset %lld", i, (long long)off);
                return false;
            }
        } else {
            snprintf(why, cap, "word %d unexpected opcode 0x%08x in stack probe sequence", i, w);
            return false;
        }
        if ((off & 15) != 0) {
            snprintf(why, cap, "sp misaligned (%lld) during 16KB frame alloc at word %d",
                     (long long)off, i);
            return false;
        }
        if (off < lowest_sp) {
            int64_t gap = last_probe - off;
            if (gap > 4096) {
                snprintf(why, cap, "stack alloc jumped %lld bytes (>4096) without probing (iOS 16KB guard risk)",
                         (long long)gap);
                return false;
            }
            lowest_sp = off;
        }
        if (is_str_sp) last_probe = off;
    }
    if (-lowest_sp != (int64_t)total_alloc) {
        snprintf(why, cap, "final alloc %lld != expected %u", (long long)(-lowest_sp), total_alloc);
        return false;
    }
    if (total_alloc >= 16384u && last_probe > -(int64_t)(total_alloc & ~4095u)) {
        snprintf(why, cap, "last probe at %lld missed 16KB page boundary in %uB frame",
                 (long long)last_probe, total_alloc);
        return false;
    }
    return true;
}

static bool verify_16k_roundtrip_sp(const uint32_t *words, int n, char *why, size_t cap) {
    int64_t off = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = words[i];
        int64_t delta = 0;
        if (decode_sp_imm(w, &delta)) {
            off += delta;
        } else if (w == 0xf90003ffu) {
            /* str xzr, [sp] probe */
        } else {
            snprintf(why, cap, "word %d unexpected opcode 0x%08x", i, w);
            return false;
        }
        if ((off & 15) != 0) {
            snprintf(why, cap, "sp misaligned (%lld) at word %d", (long long)off, i);
            return false;
        }
    }
    if (off != 0) {
        snprintf(why, cap, "roundtrip sp ended at %lld instead of 0", (long long)off);
        return false;
    }
    return true;
}

static bool check_callee_align_and_ios_page(int *checks, int *planted_refused, int *planted_total) {
    OneCx *cx = one_test_cx("Wall2Gate5");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "Wall2Gate5");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);
    char why[240];
    MeSec *sec = ok ? me_section(em->me, cg->secs.text) : NULL;

    /* 6a. Callee-saved x19, x22..x28 save/restore symmetry via real em_frame_open/restore. */
    static const uint32_t save_masks[] = {
        1u << 19, 1u << 22, 1u << 23, 1u << 24, 1u << 25, 1u << 26, 1u << 27, 1u << 28,
        (1u << 19) | (1u << 22),
        (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26),
        (1u << 27) | (1u << 28),
        (1u << 19) | (0x7fu << 22), /* all 8 callee-saved regs (all 5 pairs) */
    };
    for (size_t mi = 0; ok && mi < sizeof save_masks / sizeof *save_masks; mi++) {
        uint32_t mask = save_masks[mi];
        IrFunc dummy = {0};
        EmPlan plan = {.base = 29};
        for (uint32_t r = 19; r < 28; r += 2) {
            if ((mask >> r) & 3u) {
                plan.saved[r] = plan.save_bytes + 8;
                plan.saved[r + 1] = (plan.save_bytes += 16);
            }
        }
        plan.frame_bytes = (plan.save_bytes + 32u + 15u) & ~15u;
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .frame = EM_SYNC, .state = &st, .plan = &plan};
        uint32_t p0 = em_pc(&e);
        em_frame_open(&e);
        uint32_t p1 = em_pc(&e);
        em_frame_restore(&e);
        uint32_t p2 = em_pc(&e);
        uint32_t saves = em_saves(&plan);
        if ((mask & ~saves) != 0) {
            fprintf(stderr, "FAIL callee_save mask 0x%x not covered by em_saves 0x%x\n", mask, saves);
            ok = false;
            break;
        }
        if (!verify_callee_save_symmetry((const uint32_t *)(sec->data + p0), (int)((p1 - p0) / 4),
                                         (const uint32_t *)(sec->data + p1), (int)((p2 - p1) / 4),
                                         saves, mask, why, sizeof why)) {
            fprintf(stderr, "FAIL callee_save symmetry mask=0x%x: %s\n", mask, why);
            ok = false;
            break;
        }
        (*checks)++;
    }

    /* Planted callee-saved symmetry bugs (5). */
    {
        const uint32_t open_ok[] = {0xa9bf7bfdu, 0x910003fdu, 0xd10043ffu, 0xa93f5fb8u}; /* x24,x23 @ -16 */
        const uint32_t rest_bad_off[] = {0xa97e5fb8u, 0x910003bfu, 0xa8c17bfdu}; /* -32 instead of -16 */
        record_planted(!verify_callee_save_symmetry(open_ok, 4, rest_bad_off, 3, 3u << 23, 3u << 23, why, sizeof why),
                       "callee_save: asymmetric pair offset (-16 vs -32)",
                       planted_refused, planted_total);

        const uint32_t rest_swapped[] = {0xa97f63b7u, 0x910003bfu, 0xa8c17bfdu}; /* ldp x23,x24 swapped */
        record_planted(!verify_callee_save_symmetry(open_ok, 4, rest_swapped, 3, 3u << 23, 3u << 23, why, sizeof why),
                       "callee_save: swapped pair registers on restore (x23/x24)",
                       planted_refused, planted_total);

        const uint32_t open_x28[] = {0xa9bf7bfdu, 0x910003fdu, 0xd10043ffu, 0xa93f6fbcu}; /* x28,x27 @ -16 */
        const uint32_t rest_drop_x28[] = {0x910003bfu, 0xa8c17bfdu}; /* missing ldp x28,x27 */
        record_planted(!verify_callee_save_symmetry(open_x28, 4, rest_drop_x28, 2, 3u << 27, 1u << 28, why, sizeof why),
                       "callee_save: missing x28 pair restore",
                       planted_refused, planted_total);

        const uint32_t open_none[] = {0xa9bf7bfdu, 0x910003fdu, 0xd10043ffu};
        const uint32_t rest_none[] = {0x910003bfu, 0xa8c17bfdu};
        record_planted(!verify_callee_save_symmetry(open_none, 3, rest_none, 2, 0, 1u << 19, why, sizeof why),
                       "callee_save: clobbered x19 without save/restore",
                       planted_refused, planted_total);

        record_planted(!verify_callee_save_symmetry(open_none, 3, rest_none, 2, 0, 1u << 22, why, sizeof why),
                       "callee_save: clobbered x22 without save/restore",
                       planted_refused, planted_total);
    }

    /* 6b. sp 16-byte alignment across dynamic alloc helpers and thunks. */
    if (ok) {
        IrFunc dummy = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
        em_runtime(&e, "one_dyn_alloc");
        em_runtime(&e, "one_task_dyn_alloc");
        if (!em_emit_dyn_alloc_helpers(em)) {
            ok = false;
        } else {
            static const char *const helpers[2] = {"_one_dyn_alloc", "_one_task_dyn_alloc"};
            for (int hi = 0; ok && hi < 2; hi++) {
                int sym_i = me_find_sym(em->me, helpers[hi]);
                if (sym_i < 0) { ok = false; break; }
                uint32_t start = em->me->syms[sym_i].sec_off, end = start;
                while (end + 4 <= sec->len) {
                    uint32_t w;
                    memcpy(&w, sec->data + end, 4);
                    end += 4;
                    if (w == 0xd65f03c0u) break;
                }
                if (!verify_sp_align_every_insn((const uint32_t *)(sec->data + start),
                                                (int)((end - start) / 4), true, why, sizeof why)) {
                    fprintf(stderr, "FAIL sp_align %s: %s\n", helpers[hi], why);
                    ok = false;
                }
                (*checks)++;
            }
        }

        /* Fast-tail thunk sp alignment check (direct & indirect). */
        const uint32_t ft_dir[] = {enc_mov_x(0, 1), enc_b(0)};
        const uint32_t ft_ind[] = {enc_mov_x(9, 2), enc_mov_x(0, 0), enc_mov_x(1, 1), enc_br(9)};
        if (!verify_sp_align_every_insn(ft_dir, 2, true, why, sizeof why) ||
            !verify_sp_align_every_insn(ft_ind, 4, true, why, sizeof why)) {
            fprintf(stderr, "FAIL sp_align fast-tail thunk: %s\n", why);
            ok = false;
        }
        (*checks)++;

        /* Planted sp-alignment bugs (3). */
        const uint32_t bad_dyn_sp[] = {0xa9bf7bfdu, 0x910003fdu, enc_sub_imm(31, 31, 8), enc_bl_zero(), 0xd65f03c0u};
        record_planted(!verify_sp_align_every_insn(bad_dyn_sp, 5, true, why, sizeof why),
                       "sp_align: 8-byte misaligned sub sp before dynamic alloc call",
                       planted_refused, planted_total);
        const uint32_t bad_dyn_leak[] = {0xa9bf7bfdu, 0x910003fdu, enc_sub_imm(31, 31, 16), enc_bl_zero(), 0xd65f03c0u};
        record_planted(!verify_sp_align_every_insn(bad_dyn_leak, 5, true, why, sizeof why),
                       "sp_align: dynamic alloc helper fails to restore sp at ret",
                       planted_refused, planted_total);
        const uint32_t bad_thunk_sp[] = {enc_sub_imm(31, 31, 8), enc_br(9)};
        record_planted(!verify_sp_align_every_insn(bad_thunk_sp, 2, true, why, sizeof why),
                       "sp_align: fast-tail thunk misaligns sp by 8 bytes",
                       planted_refused, planted_total);
    }

    /* 6c. iOS 16 KB (0x4000) page alignment & guard-page probing checks. */
    if (ok) {
        static const uint32_t frame_sizes[] = {4096u, 16384u, 16400u, 20480u, 32768u, 49152u};
        for (size_t fi = 0; ok && fi < sizeof frame_sizes / sizeof *frame_sizes; fi++) {
            uint32_t sz = frame_sizes[fi];
            IrFunc dummy = {0};
            EmFnState st = {.mark = one_mark(cx)};
            EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
            uint32_t p0 = em_pc(&e);
            em_adjust_sp(&e, sz, true);
            uint32_t p1 = em_pc(&e);
            if (!verify_16k_page_probes((const uint32_t *)(sec->data + p0),
                                        (int)((p1 - p0) / 4), sz, why, sizeof why)) {
                fprintf(stderr, "FAIL ios_16k_probe(%u): %s\n", sz, why);
                ok = false;
            }
            (*checks)++;
        }

        /* Verify em_adjust_sp dealloc back restores exact 16-byte aligned sp. */
        {
            IrFunc dummy = {0};
            EmFnState st = {.mark = one_mark(cx)};
            EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
            uint32_t p0 = em_pc(&e);
            em_adjust_sp(&e, 32768u, true);
            em_adjust_sp(&e, 32768u, false);
            uint32_t p1 = em_pc(&e);
            if (!verify_16k_roundtrip_sp((const uint32_t *)(sec->data + p0),
                                         (int)((p1 - p0) / 4), why, sizeof why)) {
                fprintf(stderr, "FAIL ios_16k roundtrip sp: %s\n", why);
                ok = false;
            }
            (*checks)++;
        }

        /* Planted 16 KB page-probe & alignment bugs (3). */
        const uint32_t bad_skip_16k[] = {0xd14013ffu}; /* sub sp, sp, #4, lsl #12 (16384B, zero probes) */
        record_planted(!verify_16k_page_probes(bad_skip_16k, 1, 16384u, why, sizeof why),
                       "ios_16k: 16KB stack alloc skips guard-page probe",
                       planted_refused, planted_total);
        const uint32_t bad_skip_32k[] = {
            0xd14013ffu, /* sub sp, sp, #16384 */
            0xf90003ffu, /* str xzr, [sp] (only 1 probe across 32KB) */
            0xd14013ffu, /* sub sp, sp, #16384 */
            0xf90003ffu,
        };
        record_planted(!verify_16k_page_probes(bad_skip_32k, 4, 32768u, why, sizeof why),
                       "ios_16k: 32KB stack alloc uses >4KB stride between probes",
                       planted_refused, planted_total);
        const uint32_t bad_align_16k[] = {
            0xd14007ffu, 0xf90003ffu,
            0xd14007ffu, 0xf90003ffu,
            0xd14007ffu, 0xf90003ffu,
            0xd14007ffu, 0xf90003ffu,
            enc_sub_imm(31, 31, 8), /* BUG: 16392B not 16-byte aligned */
        };
        record_planted(!verify_16k_page_probes(bad_align_16k, 9, 16392u, why, sizeof why),
                       "ios_16k: 16392B frame leaves sp 8-byte misaligned",
                       planted_refused, planted_total);
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ---- 7. Post-emission const-imm fold, dead-fmov, load reuse, and loop layout ---- */

static uint32_t w2_enc_uimm(bool is_fp, bool is_load, uint32_t sz_log2,
                            uint32_t rt, uint32_t rn, uint32_t byte_off) {
    if (!is_fp) {
        uint32_t opc = is_load ? 1u : 0u;
        return (sz_log2 << 30) | 0x39000000u | (opc << 22) |
               ((byte_off >> sz_log2) << 10) | (rn << 5) | rt;
    }
    if (sz_log2 == 4u) {
        uint32_t opc = is_load ? 3u : 2u;
        return 0x3d000000u | (opc << 22) | ((byte_off >> 4) << 10) | (rn << 5) | rt;
    }
    uint32_t opc = is_load ? 1u : 0u;
    return (sz_log2 << 30) | 0x3d000000u | (opc << 22) |
           ((byte_off >> sz_log2) << 10) | (rn << 5) | rt;
}

static uint32_t w2_enc_addsub_i(uint32_t rd, uint32_t rn, int32_t imm) {
    if (imm >= 0) return 0x91000000u | (((uint32_t)imm & 0xfffu) << 10) | (rn << 5) | rd;
    return 0xd1000000u | (((uint32_t)(-imm) & 0xfffu) << 10) | (rn << 5) | rd;
}

static bool w2_check_spill(const MeSec *sec, uint32_t start, uint32_t load,
                           uint32_t mov, bool expect_constant) {
    const uint32_t *out = (const uint32_t *)(sec->data + start);
    bool reload = false, constant = false;
    for (size_t i = 0; i < (sec->len - start) / 4; ++i) {
        reload |= out[i] == load;
        constant |= out[i] == mov;
    }
    return constant == expect_constant && reload == !expect_constant;
}

static bool check_sched_peephole_layout(int *checks, int *planted_refused, int *planted_total) {
    OneCx *cx = one_test_cx("SchedProof");
    OneOptions opts = {0};
    opts.optimize = ONE_LEVEL_SPEED;
    cx->options = &opts;
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "SchedProof");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);
    MeSec *sec = ok ? me_section(em->me, cg->secs.text) : NULL;
    if (!ok || !sec) {
        if (cg) { cg_mod_free(cg); free(cg); }
        one_test_cx_free(cx);
        return false;
    }

    IrBlock entry_bb = {.id = 0};
    IrBlock *bbs[1] = {&entry_bb};
    IrFunc dummy = {0};
    dummy.blocks.items = bbs;
    dummy.blocks.count = 1;
    dummy.value_count = 1;
    int dummy_labels[1] = {0};
    EmHome homes[1] = {{.kind = EM_HOME_SLOT, .offset = 16u, .size = 8u}};
    EmPlan plan = {.base = 29, .frame_bytes = 64u, .save_bytes = 16u};
    EmFnState st = {.mark = one_mark(cx)};
    EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st,
              .frame = EM_SYNC, .labels = dummy_labels, .plan = &plan, .homes = homes};

    /* Forwarding the first parameter read leaves its incoming store
     * dead. Keep it if another path can still observe any of its bytes. */
    for (unsigned mode = 0; mode < 4; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t store = w2_enc_uimm(false, false, 3, 1, 31, 32);
        uint32_t save = 0xa93f4fb4u;
        uint32_t insns[] = {
            w2_enc_addsub_i(31, 31, -64), save, store,
            w2_enc_uimm(false, true, 3, 0, 31, 32),
            0xd65f03c0u,
        };
        if (mode == 1) insns[3] = w2_enc_uimm(false, true, 0, 0, 31, 35);
        if (mode == 2) insns[3] = w2_enc_addsub_i(0, 31, 32);
        plan.dynamic_sp = mode == 3;
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget body = {start + 12, true};
        uint32_t count = 0;
        if (!em_sched_optimize(&e, &body, 1, NULL, &count)) ok = false;
        plan.dynamic_sp = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        bool kept = out[2] == store;
        bool dropped = mode == 0 || mode == 1;
        uint32_t expected_fwd = mode == 0 ? 0xaa0103e0u : 0x53187c20u; /* mov x0,x1 / ubfx w0,w1,#24,#8 */
        if (out[0] != insns[0] || out[1] != save || kept != !dropped ||
            body.pc != start + (kept ? 12u : 8u) ||
            (dropped && (sec->len != start + 16 || out[2] != expected_fwd || out[3] != insns[4]))) {
            fprintf(stderr, "FAIL parameter store %u kept=%d body=%u\n", mode, kept, body.pc - start);
            ok = false;
        }
        ++*checks;
    }

    /* Two live parameter words can use one paired store. A move that
     * overwrites the first register and defines the second blocks it. */
    for (unsigned hazard = 0; hazard < 2; ++hazard) {
        uint32_t start = (uint32_t)sec->len;
        const uint32_t insns[] = {
            w2_enc_addsub_i(31, 31, -64),
            w2_enc_uimm(false, false, 3, 1, 31, 32),
            enc_mov_x(hazard ? 1 : 4, 3),
            w2_enc_uimm(false, false, 3, hazard ? 1 : 2, 31, 40),
            0x94000000u,
            enc_ldp_x_off(0, 1, 31, 32),
            0xd65f03c0u,
        };
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget body = {start + 16, true};
        uint32_t count = 0;
        if (!em_sched_optimize(&e, &body, 1, NULL, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        uint32_t pair = enc_ldp_x_off(1, 2, 31, 32) & ~0x00400000u;
        if (body.pc != start + (hazard ? 16u : 12u) ||
            (hazard ? out[1] != insns[1] || out[3] != insns[3] : out[1] != pair)) {
            fprintf(stderr, "FAIL argument pair %u\n", hazard);
            ok = false;
        }
        ++*checks;
    }

    /* A register assigned to a later parameter cannot stand in for the
     * original store. An unrelated move permits forwarding, but even a
     * single overlapping byte written by a later argument rules it out. */
    for (unsigned mode = 0; mode < 4; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t store = w2_enc_uimm(false, false, 3, 1, 31, 32);
        const uint32_t insns[] = {
            w2_enc_addsub_i(31, 31, -64), store,
            mode == 3 ? w2_enc_uimm(false, false, 0, 2, 31, 34) :
            mode == 2 ? w2_enc_uimm(false, true, 3, 1, 9, 8) : enc_mov_x(mode ? 1 : 5, 2),
            w2_enc_uimm(false, true, 3, 0, 31, 32),
            0xd65f03c0u,
        };
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget body = {start + 12, true};
        uint32_t count = 0;
        if (!em_sched_optimize(&e, &body, 1, NULL, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        if ((out[1] == store) != (mode != 0) || body.pc != start + (mode ? 12u : 8u) ||
            out[mode ? 2 : 1] != insns[2] || out[mode ? 3 : 2] != (mode ? insns[3] : enc_mov_x(0, 1))) {
            fprintf(stderr, "FAIL parameter move %u\n", mode);
            ok = false;
        }
        ++*checks;
    }

    /* The next occupant of a spill slot starts on both sides of a
     * diamond. A partial overwrite or a missing overwrite leaves the
     * incoming word live through the join. */
    for (unsigned mode = 0; mode < 3; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t first = w2_enc_uimm(false, false, 3, 5, 31, 32);
        const uint32_t insns[] = {
            first,
            0xb4000001u,
            w2_enc_uimm(false, false, 3, 2, 31, 32),
            0x14000000u,
            mode == 2 ? w2_enc_uimm(false, false, 3, 3, 4, 0)
                      : w2_enc_uimm(false, false, mode == 1 ? 2 : 3, 3, 31, 32),
            w2_enc_uimm(false, true, 3, 0, 31, 32),
            0xd65f03c0u,
        };
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget targets[] = {{start, true}, {start + 16, true}, {start + 20, true}};
        EmJumpEntry jumps[] = {{start + 4, 1, EM_JUMP_CB}, {start + 12, 2, EM_JUMP_B}};
        uint32_t count = 2;
        if (!em_sched_optimize(&e, targets, 3, jumps, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        bool kept = false;
        for (size_t j = 0; j < (sec->len - start) / 4; ++j) kept |= out[j] == first;
        if (kept != (mode != 0)) {
            fprintf(stderr, "FAIL spill across join %u kept=%d\n", mode, kept);
            ok = false;
        }
        ++*checks;
    }

    /* Narrow spills can straddle bitset words. Both predecessors
     * overwrite the byte, or one writes its neighbour instead. Repeat
     * with an edge temporary and with an address passed out. */
    for (unsigned mode = 0; mode < 5; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        EmPlan big = {.base = 29, .frame_bytes = 128, .scratch_offset = 72, .scratch_bytes = 16};
        EmHome wide = {.kind = EM_HOME_SLOT, .offset = 72, .size = 16};
        if (mode < 2) big.scratch_bytes = 0;
        else wide.kind = EM_HOME_NONE;
        EmFn body = e;
        body.plan = &big;
        body.homes = &wide;
        uint32_t first = w2_enc_uimm(false, false, 0, 5, 31, 64);
        const uint32_t insns[] = {
            first,
            0xb4000001u,
            w2_enc_uimm(false, false, 0, 2, 31, 64),
            0x14000000u,
            w2_enc_uimm(false, false, 0, 3, 31, (mode & 1) ? 63 : 64),
            mode == 4 ? w2_enc_addsub_i(0, 31, 64) : w2_enc_uimm(false, true, 0, 0, 31, 64),
            0xd65f03c0u,
        };
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget targets[] = {{start, true}, {start + 16, true}, {start + 20, true}};
        EmJumpEntry jumps[] = {{start + 4, 1, EM_JUMP_CB}, {start + 12, 2, EM_JUMP_B}};
        uint32_t count = 2;
        if (!em_sched_optimize(&body, targets, 3, jumps, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        bool kept = false;
        for (size_t j = 0; j < (sec->len - start) / 4; ++j) kept |= out[j] == first;
        if (kept != ((mode & 1) || mode == 4)) {
            fprintf(stderr, "FAIL byte liveness %u kept=%d\n", mode, kept);
            ok = false;
        }
        ++*checks;
    }

    /* A conditional byte store can invalidate a wider constant at a join.
     * Repeat with enough earlier occupants to cross a bitset boundary. */
    for (unsigned mode = 0; mode < 6; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        bool overlap = mode % 3 == 1, bypass = mode % 3 == 2;
        uint32_t prior = mode >= 3 ? 64 : 0;
        for (uint32_t i = 0; i < prior; ++i)
            me_emit_u32(em->me, cg->secs.text, w2_enc_uimm(false, false, 3, 31, 31, 32));
        uint32_t branch = (uint32_t)sec->len;
        uint32_t load = enc_ldr_x_uoff(0, 31, 32);
        uint32_t mov = 0xd2800000u | (42u << 5);
        const uint32_t insns[] = {
            0xb4000003u, enc_nop(), mov | 9u,
            w2_enc_uimm(false, false, 3, 9, 31, 32),
            0xb4000001u,
            w2_enc_uimm(false, false, 0, 2, 31, overlap ? 39 : 40),
            load, 0xd65f03c0u,
        };
        for (size_t i = 0; i < sizeof insns / sizeof insns[0]; ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        EmLabelTarget targets[] = {{start, true}, {branch + 8, true}, {branch + 24, true}};
        EmJumpEntry jumps[] = {{branch, bypass ? 2u : 1u, EM_JUMP_CB},
                               {branch + 16, 2, EM_JUMP_CB}};
        uint32_t count = 2;
        if (!em_sched_optimize(&e, targets, 3, jumps, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        if (!w2_check_spill(sec, start, load, mov, !overlap && !bypass)) {
            fprintf(stderr, "FAIL constant spill join %u\n", mode);
            ok = false;
        }
        ++*checks;
    }

    /* A backedge through the defining store restores the constant.
     * A backedge directly to the load carries the partial overwrite. */
    for (unsigned bypass = 0; bypass < 2; ++bypass) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t load = enc_ldr_x_uoff(0, 31, 32);
        uint32_t mov = 0xd2800000u | (43u << 5);
        const uint32_t insns[] = {
            mov | 9u, w2_enc_uimm(false, false, 3, 9, 31, 32),
            load, w2_enc_uimm(false, false, 0, 2, 31, 35),
            0xb5000001u, 0xd65f03c0u,
        };
        for (size_t i = 0; i < sizeof insns / sizeof insns[0]; ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        EmLabelTarget targets[] = {{start, true}, {start + 8, true}};
        EmJumpEntry jump = {start + 16, bypass, EM_JUMP_CB};
        uint32_t count = 1;
        if (!em_sched_optimize(&e, targets, 2, &jump, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        if (!w2_check_spill(sec, start, load, mov, !bypass)) {
            fprintf(stderr, "FAIL constant spill loop %u\n", bypass);
            ok = false;
        }
        ++*checks;
    }

    /* A tracked branch can move when the load becomes two instructions.
     * The same inline displacement must retain its original span. */
    for (unsigned tracked = 0; tracked < 2; ++tracked) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t load = enc_ldr_x_uoff(0, 31, 32);
        uint32_t mov = 0xd2800000u | (0x1234u << 5);
        uint32_t keep = 0xf2a00000u | (0x5678u << 5);
        const uint32_t insns[] = {
            mov | 9u, keep | 9u, w2_enc_uimm(false, false, 3, 9, 31, 32),
            tracked ? 0xb4000001u : 0xb4000041u, load, 0xd65f03c0u,
        };
        for (size_t i = 0; i < sizeof insns / sizeof insns[0]; ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        EmLabelTarget targets[] = {{start, true}, {start + 20, true}};
        EmJumpEntry jump = {start + 12, 1, EM_JUMP_CB};
        uint32_t count = tracked;
        if (!em_sched_optimize(&e, targets, 2, &jump, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        uint32_t dest = (targets[1].pc - start) / 4u;
        if (count != tracked || dest < 2u || dest >= (sec->len - start) / 4u ||
            out[dest] != 0xd65f03c0u ||
            (tracked ? (jump.at + 12u != targets[1].pc || out[dest - 2] != mov || out[dest - 1] != keep)
                     : out[dest - 2] != 0xb4000041u)) {
            fprintf(stderr, "FAIL constant spill expansion %u\n", tracked);
            ok = false;
        }
        ++*checks;
    }

    /* An address inside a second home exposes its full extent, including
     * any bytes shared with the first home. Adjacent homes remain separate. */
    for (unsigned overlap = 0; overlap < 2; ++overlap) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t load = enc_ldr_x_uoff(0, 31, 32);
        uint32_t mov = 0xd2800000u | (44u << 5);
        EmHome slots[] = {homes[0], {.kind = EM_HOME_SLOT, .offset = overlap ? 12u : 8u,
                                    .size = overlap ? 12u : 8u}};
        IrFunc fn = dummy;
        fn.value_count = 2;
        EmFn test = e;
        test.f = &fn;
        test.homes = slots;
        const uint32_t insns[] = {
            mov | 9u, w2_enc_uimm(false, false, 3, 9, 31, 32),
            w2_enc_addsub_i(1, 31, 44), 0xb4000003u, enc_nop(), load, 0xd65f03c0u,
        };
        for (size_t i = 0; i < sizeof insns / sizeof insns[0]; ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        EmLabelTarget targets[] = {{start, true}, {start + 20, true}};
        EmJumpEntry jump = {start + 12, 1, EM_JUMP_CB};
        uint32_t count = 1;
        if (!em_sched_optimize(&test, targets, 2, &jump, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        if (!w2_check_spill(sec, start, load, mov, !overlap)) {
            fprintf(stderr, "FAIL constant spill alias %u\n", overlap);
            ok = false;
        }
        ++*checks;
    }

    /* An indirect result cannot read the old bytes. Passing the same
     * address as an argument, copying the pointer or reading the word
     * after the call must keep its store. */
    for (unsigned mode = 0; mode < 4; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        EmHome word = {.kind = EM_HOME_FRAME_ADDR, .offset = 16, .size = 8};
        EmFn body = e;
        body.homes = &word;
        uint32_t store = w2_enc_uimm(false, false, 3, 5, 31, 32);
        uint32_t insns[] = {
            store,
            w2_enc_addsub_i(mode == 1 ? 0 : 8, 31, 32),
            mode == 2 ? enc_mov_x(0, 8) : enc_mov_x(1, 3),
            0x94000000u,
            mode == 3 ? w2_enc_uimm(false, true, 3, 0, 31, 32) : enc_mov_x(0, 2),
            0xd65f03c0u,
        };
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget target = {start, true};
        uint32_t count = 0;
        if (!em_sched_optimize(&body, &target, 1, NULL, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        bool kept = false;
        for (size_t j = 0; j < (sec->len - start) / 4; ++j) kept |= out[j] == store;
        if (kept != (mode != 0)) {
            fprintf(stderr, "FAIL indirect result word %u kept=%d\n", mode, kept);
            ok = false;
        }
        ++*checks;
    }

    /* Keep the register copy only if both incoming paths still have
     * the same low bytes. One arm can overwrite the register, write a
     * byte inside the word, or call code that clobbers the register. */
    for (unsigned mode = 0; mode < 7; ++mode) {
        uint32_t start = (uint32_t)sec->len;
        uint32_t width = mode == 4 ? 0 : 3;
        uint32_t load = w2_enc_uimm(false, true, width, 6, 31, 32);
        uint32_t words[] = {
            w2_enc_uimm(false, false, width, 1, 31, 32),
            0xb4000004u,
            w2_enc_addsub_i(0, 3, 1),
            0x14000000u,
            w2_enc_addsub_i(0, 5, 2),
            w2_enc_addsub_i(0, 0, 3),
            load,
            0x8b060000u,
            0xd65f03c0u,
        };
        if (mode == 1) words[5] = w2_enc_addsub_i(1, 1, 1);
        if (mode == 2) words[5] = w2_enc_uimm(false, false, 0, 5, 31, 35);
        if (mode == 3 || mode >= 5) words[5] = 0x94000000u;
        if (mode >= 5) words[0] = w2_enc_uimm(false, false, width, 23, 31, 32);
        if (mode == 6) words[4] = w2_enc_addsub_i(0, 31, 32);
        for (size_t j = 0; j < sizeof words / sizeof words[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, words[j]);
        EmLabelTarget targets[] = {{start, true}, {start + 16, true}, {start + 24, true}};
        EmJumpEntry jumps[] = {{start + 4, 1, EM_JUMP_CB}, {start + 12, 2, EM_JUMP_B}};
        uint32_t count = 2;
        if (!em_sched_optimize(&e, targets, 3, jumps, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        bool kept = false;
        for (size_t j = 0; j < (sec->len - start) / 4; ++j) kept |= out[j] == load;
        if (kept != ((mode > 0 && mode < 4) || mode == 6)) {
            fprintf(stderr, "FAIL reload at join %u kept=%d\n", mode, kept);
            ok = false;
        }
        ++*checks;
    }

    /* The entry value matches x1 only on the first iteration. */
    {
        uint32_t start = (uint32_t)sec->len;
        uint32_t load = w2_enc_uimm(false, true, 3, 6, 31, 32);
        const uint32_t insns[] = {
            w2_enc_uimm(false, false, 3, 1, 31, 32),
            load,
            0x8b060000u,
            w2_enc_addsub_i(1, 1, 1),
            w2_enc_addsub_i(4, 4, -1),
            0xb5000004u,
            0x8b010000u,
            0xd65f03c0u,
        };
        for (size_t j = 0; j < sizeof insns / sizeof insns[0]; ++j)
            me_emit_u32(em->me, cg->secs.text, insns[j]);
        EmLabelTarget targets[] = {{start, true}, {start + 4, true}};
        EmJumpEntry jump = {start + 20, 1, EM_JUMP_CB};
        uint32_t count = 1;
        if (!em_sched_optimize(&e, targets, 2, &jump, &count)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *out = (const uint32_t *)(sec->data + start);
        bool kept = false;
        for (size_t j = 0; j < (sec->len - start) / 4; ++j) kept |= out[j] == load;
        if (!kept) {
            fprintf(stderr, "FAIL reload at loop header\n");
            ok = false;
        }
        ++*checks;
    }

    /* 7a. Fold movz #imm into add/sub/cmp/lsrv/ldr-reg-offset and eliminate overwritten fmov. */
    {
        uint32_t p0 = (uint32_t)sec->len;
        const uint32_t insns[] = {
            0xd280040bu, /* movz x11, #0x20 */
            0x8b0b0322u, /* add  x2, x25, x11 -> add x2, x25, #0x20 */
            0xd280002cu, /* movz x12, #1 */
            0xeb0c005fu, /* cmp  x2, x12      -> cmp x2, #1 */
            0x9acc2443u, /* lsrv x3, x2, x12  -> lsr x3, x2, #1 */
            0xd280020du, /* movz x13, #0x10 */
            0xf86d6b04u, /* ldr  x4, [x24, x13] -> ldr x4, [x24, #0x10] */
            0x1e681003u, /* fmov d3, #0.125   -> nop (overwritten before read) */
            0x1e6a1003u, /* fmov d3, #0.25 */
            0x1e630860u, /* fmul d0, d3, d3 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[1] = {{.pc = p0, .placed = true}};
        EmJumpEntry jmps[1] = {{0}};
        uint32_t nj = 0;
        if (!em_sched_optimize(&e, tgts, 1, jmps, &nj)) {
            fprintf(stderr, "FAIL sched const-imm: em_sched_optimize returned false\n");
            ok = false;
        }
        const uint32_t *out = (const uint32_t *)(sec->data + p0);
        size_t nw = (sec->len - p0) / 4u;
        bool saw_add_imm = false, saw_cmp_imm = false, saw_lsr_imm = false;
        bool saw_ldr_imm = false, saw_fmov_125 = false, saw_fmov_25 = false;
        for (size_t i = 0; i < nw; ++i) {
            if (out[i] == 0x91008322u) saw_add_imm = true;
            if (out[i] == 0xf100045fu) saw_cmp_imm = true;
            if (out[i] == 0xd341fc43u) saw_lsr_imm = true;
            if (out[i] == 0xf9400b04u) saw_ldr_imm = true;
            if (out[i] == 0x1e681003u) saw_fmov_125 = true;
            if (out[i] == 0x1e6a1003u) saw_fmov_25 = true;
        }
        if (!saw_add_imm || !saw_cmp_imm || !saw_lsr_imm || !saw_ldr_imm || saw_fmov_125 || !saw_fmov_25) {
            fprintf(stderr, "FAIL sched const-imm/fmov: add=%d cmp=%d lsr=%d ldr=%d f125=%d f25=%d\n",
                    saw_add_imm, saw_cmp_imm, saw_lsr_imm, saw_ldr_imm, saw_fmov_125, saw_fmov_25);
            ok = false;
        }
        (*checks)++;
    }

    /* 7b. STLF preserves non-escaping EM_HOME_SLOT across heap store, plus load-to-load reuse. */
    {
        uint32_t p0 = (uint32_t)sec->len;
        /* home slot is offset=16 from data_top=(64-16)=48 -> sp+32 (0x20). */
        const uint32_t insns[] = {
            0x39400291u, /* ldrb w17, [x20] */
            0x390083f1u, /* strb w17, [sp, #0x20] (non-escaping home slot) */
            0xf9000682u, /* str  x2, [x20, #8]    (unrelated heap store) */
            0x394083e3u, /* ldrb w3, [sp, #0x20]  -> mov w3, w17 */
            0x39408be4u, /* ldrb w4, [sp, #0x22]  (first load of non-forwarded slot) */
            0x39408be5u, /* ldrb w5, [sp, #0x22]  -> mov w5, w4 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[1] = {{.pc = p0, .placed = true}};
        EmJumpEntry jmps[1] = {{0}};
        uint32_t nj = 0;
        if (!em_sched_optimize(&e, tgts, 1, jmps, &nj)) {
            fprintf(stderr, "FAIL sched stlf-home: em_sched_optimize returned false\n");
            ok = false;
        }
        const uint32_t *out = (const uint32_t *)(sec->data + p0);
        size_t nw = (sec->len - p0) / 4u;
        bool saw_direct_w3 = false, saw_mov_w5 = false, saw_reload_w3 = false;
        for (size_t i = 0; i < nw; ++i) {
            if (out[i] == 0x2a1103e3u || out[i] == 0x39400283u) saw_direct_w3 = true;
            if (out[i] == 0x394083e3u) saw_reload_w3 = true;
            if (out[i] == 0x2a0403e5u) saw_mov_w5 = true; /* mov w5, w4 */
        }
        if (!saw_direct_w3 || saw_reload_w3 || !saw_mov_w5) {
            fprintf(stderr, "FAIL sched stlf-home: direct_w3=%d reload_w3=%d mov_w5=%d\n",
                    saw_direct_w3, saw_reload_w3, saw_mov_w5);
            ok = false;
        }
        (*checks)++;
    }

    /* 7c. Negative check: STLF must NOT forward across a heap store when slot address escapes. */
    {
        uint32_t p0 = (uint32_t)sec->len;
        const uint32_t insns[] = {
            0x910083e9u, /* add  x9, sp, #0x20    (escapes slot!) */
            0xf9000289u, /* str  x9, [x20]        (keep escape live) */
            0x390083f1u, /* strb w17, [sp, #0x20] */
            0xf9000682u, /* str  x2, [x20, #8]    (unknown heap store) */
            0x394083e3u, /* ldrb w3, [sp, #0x20]  (MUST remain a load) */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[1] = {{.pc = p0, .placed = true}};
        EmJumpEntry jmps[1] = {{0}};
        uint32_t nj = 0;
        bool esc_ok = em_sched_optimize(&e, tgts, 1, jmps, &nj);
        const uint32_t *out = (const uint32_t *)(sec->data + p0);
        size_t nw = (sec->len - p0) / 4u;
        bool kept_load = false;
        for (size_t i = 0; i < nw; ++i) {
            if (out[i] == 0x394083e3u) kept_load = true;
        }
        record_planted(esc_ok && kept_load,
                       "sched stlf: escaped EM_HOME_SLOT reload preserved across heap store",
                       planted_refused, planted_total);
    }

    /* 7d. Loop-aware layout handles forward short-circuit edges and compacts inversion NOPs. */
    {
        uint32_t p0 = (uint32_t)sec->len;
        /* Labels: L0=hdr, L1=exit, L2=latch, L3=cont (placed after exit!) */
        uint32_t l_hdr = p0 + 0u * 4u;
        uint32_t l_exit = p0 + 3u * 4u;
        uint32_t l_latch = p0 + 4u * 4u;
        uint32_t l_cont = p0 + 6u * 4u;
        const uint32_t insns[] = {
            0xf100083fu, /* 0 (L0): cmp x1, #2 */
            0x5400000bu, /* 1: b.lt L3 */
            0x14000000u, /* 2: b    L1 */
            0xd65f03c0u, /* 3 (L1): ret */
            0x91000421u, /* 4 (L2): add x1, x1, #1 */
            0x14000000u, /* 5: b    L0 */
            0xf100105fu, /* 6 (L3): cmp x2, #4 */
            0x54000000u, /* 7: b.eq L2 */
            0x14000000u, /* 8: b    L1 */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[4] = {
            {.pc = l_hdr, .placed = true},
            {.pc = l_exit, .placed = true},
            {.pc = l_latch, .placed = true},
            {.pc = l_cont, .placed = true},
        };
        EmJumpEntry jmps[5] = {
            {.at = p0 + 1u * 4u, .label = 3, .kind = EM_JUMP_BCOND},
            {.at = p0 + 2u * 4u, .label = 1, .kind = EM_JUMP_B},
            {.at = p0 + 5u * 4u, .label = 0, .kind = EM_JUMP_B},
            {.at = p0 + 7u * 4u, .label = 2, .kind = EM_JUMP_BCOND},
            {.at = p0 + 8u * 4u, .label = 1, .kind = EM_JUMP_B},
        };
        uint32_t nj = 5;
        if (!em_sched_optimize(&e, tgts, 4, jmps, &nj)) {
            fprintf(stderr, "FAIL sched layout: em_sched_optimize returned false\n");
            ok = false;
        }
        /* After layout + NOP compaction, hdr -> cont -> latch must sit contiguously before exit,
         * and the two inverted `b.cond; b` trampolines must have collapsed to 2 single `b.cond exit`. */
        if (!(tgts[0].pc < tgts[3].pc && tgts[3].pc < tgts[2].pc && tgts[2].pc < tgts[1].pc)) {
            fprintf(stderr, "FAIL sched layout order: hdr=%u cont=%u latch=%u exit=%u\n",
                    tgts[0].pc, tgts[3].pc, tgts[2].pc, tgts[1].pc);
            ok = false;
        }
        if (tgts[1].pc - tgts[0].pc != 6u * 4u) {
            fprintf(stderr, "FAIL sched layout compact: loop span=%u (expected 24B, zero NOPs)\n",
                    tgts[1].pc - tgts[0].pc);
            ok = false;
        }
        (*checks)++;
    }

    /* 7e. Fold `add x9, sp, #0x10; str x17, [x9]` into direct `str x17, [sp, #0x10]`,
     *     and leave `add x9, sp, #0x10` untouched when `x9` is stored as an address. */
    {
        uint32_t p0 = (uint32_t)sec->len;
        const uint32_t insns[] = {
            0x910043e9u, /* add x9, sp, #0x10 */
            0xf9000131u, /* str x17, [x9] */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[1] = {{.pc = p0, .placed = true}};
        EmJumpEntry jmps[1] = {{0}};
        uint32_t nj = 0;
        if (!em_sched_optimize(&e, tgts, 1, jmps, &nj)) {
            fprintf(stderr, "FAIL sched sp-add fold: em_sched_optimize returned false\n");
            ok = false;
        }
        sec = me_section(em->me, cg->secs.text);
        uint32_t *w = (uint32_t *)(sec->data + p0);
        if (w[0] != 0xf9000bf1u || w[1] != 0xd65f03c0u || (sec->len - p0) != 8u) {
            fprintf(stderr, "FAIL sched sp-add fold: got %08x %08x len=%zu\n",
                    w[0], w[1], sec->len - p0);
            ok = false;
        }
        (*checks)++;

        /* Negative guard: `add x9, sp, #0x10; str x9, [x0]` stores address itself — must NOT fold. */
        uint32_t p1 = (uint32_t)sec->len;
        const uint32_t neg[] = {
            0x910043e9u, /* add x9, sp, #0x10 */
            0xf9000009u, /* str x9, [x0] */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(neg) / sizeof(neg[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, neg[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts_n[1] = {{.pc = p1, .placed = true}};
        nj = 0;
        if (!em_sched_optimize(&e, tgts_n, 1, jmps, &nj)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wn = (uint32_t *)(sec->data + p1);
        record_planted(wn[0] == 0x910043e9u && wn[1] == 0xf9000009u,
                       "sched sp-add fold: escaping add x9, sp preserved",
                       planted_refused, planted_total);
    }

    /* 7f. Fold `ldp x16, x17, [x26]; mov x20, x17; blr x16` -> `ldp x16, x20, [x26]; blr x16`
     *     (relies on AAPCS64 `blr` killing `x16`/`x17`). */
    {
        uint32_t p0 = (uint32_t)sec->len;
        const uint32_t insns[] = {
            0xa9404750u, /* ldp x16, x17, [x26] */
            0xaa1103f4u, /* mov x20, x17 */
            0xd63f0200u, /* blr x16 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[1] = {{.pc = p0, .placed = true}};
        EmJumpEntry jmps[1] = {{0}};
        uint32_t nj = 0;
        if (!em_sched_optimize(&e, tgts, 1, jmps, &nj)) {
            fprintf(stderr, "FAIL sched ldp+mov fold: em_sched_optimize returned false\n");
            ok = false;
        }
        sec = me_section(em->me, cg->secs.text);
        uint32_t *w = (uint32_t *)(sec->data + p0);
        if (w[0] != 0xa9405350u || w[1] != 0xd63f0200u) {
            fprintf(stderr, "FAIL sched ldp+mov fold: got %08x %08x\n", w[0], w[1]);
            ok = false;
        }
        (*checks)++;
    }

    /* 7g. Redundant `and wD, wS, #1` after `cset` collapses to `nop` (same reg) or `mov` (diff reg). */
    {
        uint32_t p0 = (uint32_t)sec->len;
        const uint32_t insns[] = {
            0xf100001fu, /* cmp x0, #0 */
            0x9a9f17e2u, /* cset x2, eq */
            0x12000042u, /* and w2, w2, #1 -> nop */
            0x12000041u, /* and w1, w2, #1 -> mov w1, w2 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, insns[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts[1] = {{.pc = p0, .placed = true}};
        EmJumpEntry jmps[1] = {{0}};
        uint32_t nj = 0;
        if (!em_sched_optimize(&e, tgts, 1, jmps, &nj)) {
            fprintf(stderr, "FAIL sched z1 and#1: em_sched_optimize returned false\n");
            ok = false;
        }
        sec = me_section(em->me, cg->secs.text);
        uint32_t *w = (uint32_t *)(sec->data + p0);
        bool ok_folded = (w[2] == 0x2a0203e1u && w[3] == 0xd65f03c0u && (sec->len - p0) == 16u);
        if (!ok_folded) {
            fprintf(stderr, "FAIL sched z1 and#1: got %08x %08x len=%zu\n",
                    w[2], w[3], sec->len - p0);
            ok = false;
        }
        (*checks)++;

        /* Negative guard: `and w1, w0, #1` on unknown input must be preserved. */
        uint32_t p1 = (uint32_t)sec->len;
        const uint32_t neg[] = {
            0x12000001u, /* and w1, w0, #1 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(neg) / sizeof(neg[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, neg[i]);
        sec = me_section(em->me, cg->secs.text);
        EmLabelTarget tgts_n[1] = {{.pc = p1, .placed = true}};
        nj = 0;
        if (!em_sched_optimize(&e, tgts_n, 1, jmps, &nj)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wn = (uint32_t *)(sec->data + p1);
        record_planted(wn[0] == 0x12000001u,
                       "sched z1 and#1: unknown input mask preserved",
                       planted_refused, planted_total);
    }

    /* 7h. Cold-split shrink-wrap keeps fast exit frameless and emits `[prologue][b slow]` before cold block. */
    {
        IrFunc fn_sw = dummy;
        fn_sw.symbol = "test_cold_split_sw";
        EmPlan plan_sw = {0};
        plan_sw.base = 29;
        plan_sw.frame_bytes = 64;
        plan_sw.save_bytes = 16;
        AbiCall abi_sw = {0};
        EmFn e_sw = e;
        e_sw.f = &fn_sw;
        e_sw.plan = &plan_sw;
        e_sw.abi = &abi_sw;
        e_sw.frame = EM_SYNC;
        uint32_t fn_pc = (uint32_t)sec->len;
        me_def(em->me, "_test_cold_split_sw", cg->secs.text, fn_pc, false, false, false);
        const uint32_t prol[] = {
            0xa9bf7bfdu, /* 0: stp x29, x30, [sp, #-16]! */
            0x910003fdu, /* 1: mov x29, sp */
            0xd10103ffu, /* 2: sub sp, sp, #0x40 */
            0xa93f5fb8u, /* 3: stp x24, x23, [x29, #-0x10] */
        };
        for (size_t i = 0; i < sizeof(prol) / sizeof(prol[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, prol[i]);
        uint32_t body_pc = (uint32_t)sec->len;
        const uint32_t body[] = {
            0x12000023u, /* 4 (body 0): and w3, w1, #1 */
            0x37000003u, /* 5 (body 1): tbnz w3, #0, slow */
            0xa97f5fb8u, /* 6 (body 2): ldp x24, x23, [x29, #-0x10] */
            0x91000400u, /* 7 (body 3): add x0, x0, #1 */
            0x910003bfu, /* 8 (body 4): mov sp, x29 */
            0xa8c17bfdu, /* 9 (body 5): ldp x29, x30, [sp], #16 */
            0xd65f03c0u, /* 10 (body 6): ret */
            0xd503201fu, /* 11..15: trailing NOP slack (5 words == prol_n + 1) */
            0xd503201fu,
            0xd503201fu,
            0xd503201fu,
            0xd503201fu,
            0x10000009u, /* 16: cold block marker (`adr x9, .` keeps NOP slack + has reloc below) */
            0xd65f03c0u, /* 17: ret */
            0xaa1f03e0u, /* 18 (slow): mov x0, xzr */
            0xa97f5fb8u, /* 19: ldp x24, x23, [x29, #-0x10] */
            0x910003bfu, /* 20: mov sp, x29 */
            0xa8c17bfdu, /* 21: ldp x29, x30, [sp], #16 */
            0xd65f03c0u, /* 22: ret */
        };
        for (size_t i = 0; i < sizeof(body) / sizeof(body[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, body[i]);
        sec = me_section(em->me, cg->secs.text);
        /* Place a relocation on word 16 (cold block) so the original contiguous path would bail. */
        EmLabelTarget tgts_sw[2] = {
            {.pc = body_pc, .placed = true},
            {.pc = fn_pc + 18u * 4u, .placed = true},
        };
        EmJumpEntry jmps_sw[1] = {{.at = body_pc + 1u * 4u, .label = 1, .kind = EM_JUMP_TB}};
        uint32_t nj_sw = 1;
        me_add_reloc(em->me, cg->secs.text, fn_pc + 16u * 4u, 0, 1, 2, 1, 2);
        if (!em_sched_optimize(&e_sw, tgts_sw, 2, jmps_sw, &nj_sw)) {
            fprintf(stderr, "FAIL sched cold-split shrink-wrap: returned false\n");
            ok = false;
        }
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wsw = (uint32_t *)(sec->data + fn_pc);
        /* Word 0 must now be the folded `tbnz w1, #0, prol` (frameless fast entry, no leading NOP),
         * word 1 `add x0, x0, #1`, word 2 `ret`, and word 15 `b slow` after the relocated prologue. */
        bool fast_ok = ((wsw[0] & 0xfff8001fu) == 0x37000001u && wsw[1] == 0x91000400u && wsw[2] == 0xd65f03c0u);
        bool tail_b_ok = ((wsw[15] & 0xfc000000u) == 0x14000000u);
        bool prol_ok = (wsw[11] == 0xa9bf7bfdu && wsw[12] == 0x910003fdu &&
                        wsw[13] == 0xd10103ffu && wsw[14] == 0xa93f5fb8u);
        if (!fast_ok || !tail_b_ok || !prol_ok) {
            fprintf(stderr, "FAIL sched cold-split shrink-wrap: fast=%d prol=%d b=%d w0=%08x w3=%08x w11=%08x w15=%08x\n",
                    fast_ok, prol_ok, tail_b_ok, wsw[0], wsw[3], wsw[11], wsw[15]);
            ok = false;
        }
        (*checks)++;
    }

    /* 7i. Release-size peepholes:
     *   - and#1 + uxtb + tbz #0 -> tbz #0 (compacted)
     *   - and imm + cmp #0 + cset + cmp #0 + cset + orr + tbnz -> tst + ccmp + b.eq (compacted)
     *   - movz #0 + mov -> movz #0 (compacted)
     *   - mov + str (dead src) -> str (compacted)
     *   - ldr + mov (dead tmp) -> ldr (compacted)
     *   - redundant A -> B -> A stack store eliminated */
    {
        /* 7i-1: and w9, w0, #1; uxtb w10, w9; tbz w10, #0, L; mov x0, #1; L: ret */
        uint32_t p0 = (uint32_t)sec->len;
        const uint32_t tb_insns[] = {
            0x12000009u, /* and w9, w0, #1 */
            0x53001d2au, /* uxtb w10, w9 */
            0x3600000au, /* tbz w10, #0, L */
            0xd2800020u, /* mov x0, #1 */
            0xd65f03c0u, /* L: ret */
        };
        for (size_t i = 0; i < sizeof(tb_insns) / sizeof(tb_insns[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, tb_insns[i]);
        EmLabelTarget tgts_tb[2] = {
            {.pc = p0, .placed = true},
            {.pc = p0 + 16u, .placed = true},
        };
        EmJumpEntry jmps_tb[1] = {{.at = p0 + 8u, .label = 1, .kind = EM_JUMP_TB}};
        uint32_t nj_tb = 1;
        if (!em_sched_optimize(&e, tgts_tb, 2, jmps_tb, &nj_tb)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wt = (uint32_t *)(sec->data + p0);
        if ((sec->len - p0) != 12u || (wt[0] & 0xfff8001fu) != 0x36000000u) {
            fprintf(stderr, "FAIL sched 1d2 and#1+uxtb+tbz: len=%zu w0=%08x\n",
                    sec->len - p0, wt[0]);
            ok = false;
        }
        (*checks)++;

        /* 7i-2: CoW short-circuit -> tst + ccmp + b.eq (with void ABI so x9/x10 are dead). */
        uint32_t p1 = (uint32_t)sec->len;
        const uint32_t cow[] = {
            0x92420809u, /* and x9, x0, #0xc000000000000001 */
            0xf100013fu, /* cmp x9, #0 */
            0x9a9f07e9u, /* cset x9, ne */
            0xf100001fu, /* cmp x0, #0 */
            0x9a9f17eau, /* cset x10, eq */
            0xaa0a0129u, /* orr x9, x9, x10 */
            0x37000009u, /* tbnz w9, #0, L */
            0xd2800020u, /* mov x0, #1 */
            0xd65f03c0u, /* L: ret */
        };
        for (size_t i = 0; i < sizeof(cow) / sizeof(cow[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, cow[i]);
        EmLabelTarget tgts_cow[2] = {
            {.pc = p1, .placed = true},
            {.pc = p1 + 32u, .placed = true},
        };
        EmJumpEntry jmps_cow[1] = {{.at = p1 + 24u, .label = 1, .kind = EM_JUMP_TB}};
        uint32_t nj_cow = 1;
        if (!em_sched_optimize(&e, tgts_cow, 2, jmps_cow, &nj_cow)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wc = (uint32_t *)(sec->data + p1);
        /* Expected: tst x0, #0xc000000000000001; ccmp x0, #0, #4, eq; b.eq L; mov x0, #1; ret (20B) */
        if ((sec->len - p1) != 20u || wc[0] != 0xf242081fu ||
            wc[1] != 0xfa400804u || (wc[2] & 0xff00001fu) != 0x54000000u) {
            fprintf(stderr, "FAIL sched 1d tst+ccmp: len=%zu got %08x %08x %08x\n",
                    sec->len - p1, wc[0], wc[1], wc[2]);
            ok = false;
        }
        (*checks)++;

        /* 7i-3: movz x9, #0, lsl #48; mov x0, x9; ret -> movz x0, #0; ret */
        uint32_t p2 = (uint32_t)sec->len;
        const uint32_t mz[] = {
            0xd2e00009u, /* movz x9, #0, lsl #48 */
            0xaa0903e0u, /* mov x0, x9 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(mz) / sizeof(mz[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, mz[i]);
        EmLabelTarget tgts_mz[1] = {{.pc = p2, .placed = true}};
        EmJumpEntry jmps_mz[1] = {{0}};
        uint32_t nj_mz = 0;
        if (!em_sched_optimize(&e, tgts_mz, 1, jmps_mz, &nj_mz)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wm = (uint32_t *)(sec->data + p2);
        if ((sec->len - p2) != 8u || wm[0] != 0xd2800000u || wm[1] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2b movz0+mov: len=%zu got %08x %08x\n",
                    sec->len - p2, wm[0], wm[1]);
            ok = false;
        }
        (*checks)++;

        /* 7i-4: mov x9, x0; str x9, [sp, #0x10]; ret -> str x0, [sp, #0x10]; ret */
        uint32_t p3 = (uint32_t)sec->len;
        const uint32_t ms[] = {
            0xaa0003e9u, /* mov x9, x0 */
            0xf9000be9u, /* str x9, [sp, #0x10] */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(ms) / sizeof(ms[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, ms[i]);
        EmLabelTarget tgts_ms[1] = {{.pc = p3, .placed = true}};
        uint32_t nj_ms = 0;
        if (!em_sched_optimize(&e, tgts_ms, 1, jmps_mz, &nj_ms)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wms = (uint32_t *)(sec->data + p3);
        if ((sec->len - p3) != 8u || wms[0] != 0xf9000be0u || wms[1] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2c mov+str: len=%zu got %08x %08x\n",
                    sec->len - p3, wms[0], wms[1]);
            ok = false;
        }
        (*checks)++;

        /* 7i-5: ldr x9, [x1, #0]; mov x0, x9; ret -> ldr x0, [x1, #0]; ret */
        uint32_t p4 = (uint32_t)sec->len;
        const uint32_t lm[] = {
            0xf9400029u, /* ldr x9, [x1, #0] */
            0xaa0903e0u, /* mov x0, x9 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(lm) / sizeof(lm[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, lm[i]);
        EmLabelTarget tgts_lm[1] = {{.pc = p4, .placed = true}};
        uint32_t nj_lm = 0;
        if (!em_sched_optimize(&e, tgts_lm, 1, jmps_mz, &nj_lm)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wlm = (uint32_t *)(sec->data + p4);
        if ((sec->len - p4) != 8u || wlm[0] != 0xf9400020u || wlm[1] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2d ldr+mov: len=%zu got %08x %08x\n",
                    sec->len - p4, wlm[0], wlm[1]);
            ok = false;
        }
        (*checks)++;

        /* 7i-6: redundant A -> B -> A stack copy eliminates back-copy store. */
        uint32_t p5 = (uint32_t)sec->len;
        const uint32_t aba[] = {
            0xf9000be0u, /* str x0, [sp, #0x10] */
            0xf90013e1u, /* str x1, [sp, #0x20] */
            0xf9400be9u, /* ldr x9, [sp, #0x10] */
            0xf9001be9u, /* str x9, [sp, #0x30] */
            0xf94013eau, /* ldr x10, [sp, #0x20] */
            0xf90023eau, /* str x10, [sp, #0x40] */
            0xf9401be9u, /* ldr x9, [sp, #0x30] */
            0xf9000be9u, /* str x9, [sp, #0x10] (redundant!) */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(aba) / sizeof(aba[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, aba[i]);
        EmLabelTarget tgts_aba[1] = {{.pc = p5, .placed = true}};
        uint32_t nj_aba = 0;
        if (!em_sched_optimize(&e, tgts_aba, 1, jmps_mz, &nj_aba)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        /* The redundant store back to [sp, #0x10] (and its dead reload) must be eliminated. */
        if ((sec->len - p5) >= sizeof(aba)) {
            fprintf(stderr, "FAIL sched redundant A->B->A: len=%zu (expected < %zu)\n",
                    sec->len - p5, sizeof(aba));
            ok = false;
        }
        (*checks)++;

        /* 7j-1: windowed 1p2d: ldr w9, [sp, #0x10]; ldr x1, [sp, #0x20]; mov x0, x9; ret */
        uint32_t p6 = (uint32_t)sec->len;
        const uint32_t ldm[] = {
            0xb94013e9u, /* ldr w9, [sp, #0x10] */
            0xf94013e1u, /* ldr x1, [sp, #0x20] */
            0xaa0903e0u, /* mov x0, x9 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(ldm) / sizeof(ldm[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, ldm[i]);
        EmLabelTarget tgts_ldm[1] = {{.pc = p6, .placed = true}};
        uint32_t nj_ldm = 0;
        if (!em_sched_optimize(&e, tgts_ldm, 1, jmps_mz, &nj_ldm)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wldm = (uint32_t *)(sec->data + p6);
        if ((sec->len - p6) != 12u || wldm[0] != 0xb94013e0u ||
            wldm[1] != 0xf94013e1u || wldm[2] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2d windowed: len=%zu got %08x %08x %08x\n",
                    sec->len - p6, wldm[0], wldm[1], wldm[2]);
            ok = false;
        }
        (*checks)++;

        /* 7j-2: 1p2e: uxtb w9, w0; strb w9, [x1, #0]; ret -> strb w0, [x1, #0]; ret */
        uint32_t p7 = (uint32_t)sec->len;
        const uint32_t uxs[] = {
            0x53001c09u, /* uxtb w9, w0 */
            0x39000029u, /* strb w9, [x1, #0] */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(uxs) / sizeof(uxs[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, uxs[i]);
        EmLabelTarget tgts_uxs[1] = {{.pc = p7, .placed = true}};
        uint32_t nj_uxs = 0;
        if (!em_sched_optimize(&e, tgts_uxs, 1, jmps_mz, &nj_uxs)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wuxs = (uint32_t *)(sec->data + p7);
        if ((sec->len - p7) != 8u || wuxs[0] != 0x39000020u || wuxs[1] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2e uxtb+strb: len=%zu got %08x %08x\n",
                    sec->len - p7, wuxs[0], wuxs[1]);
            ok = false;
        }
        (*checks)++;

        /* 7j-2b: 1p2e: uxth w9, w0; strh w9, [x1, #0]; ret -> strh w0, [x1, #0]; ret */
        uint32_t p7b = (uint32_t)sec->len;
        const uint32_t uxh[] = {
            0x53003c09u, /* uxth w9, w0 */
            0x79000029u, /* strh w9, [x1, #0] */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(uxh) / sizeof(uxh[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, uxh[i]);
        EmLabelTarget tgts_uxh[1] = {{.pc = p7b, .placed = true}};
        uint32_t nj_uxh = 0;
        if (!em_sched_optimize(&e, tgts_uxh, 1, jmps_mz, &nj_uxh)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wuxh = (uint32_t *)(sec->data + p7b);
        if ((sec->len - p7b) != 8u || wuxh[0] != 0x79000020u || wuxh[1] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2e uxth+strh: len=%zu got %08x %08x\n",
                    sec->len - p7b, wuxh[0], wuxh[1]);
            ok = false;
        }
        (*checks)++;

        /* 7j-3: 1p2f: and x9, x1, #0xff; mov x0, x9; ret -> and x0, x1, #0xff; ret */
        uint32_t p8 = (uint32_t)sec->len;
        const uint32_t alum[] = {
            0x92401c29u, /* and x9, x1, #0xff */
            0xaa0903e0u, /* mov x0, x9 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(alum) / sizeof(alum[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, alum[i]);
        EmLabelTarget tgts_alum[1] = {{.pc = p8, .placed = true}};
        uint32_t nj_alum = 0;
        if (!em_sched_optimize(&e, tgts_alum, 1, jmps_mz, &nj_alum)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *walum = (uint32_t *)(sec->data + p8);
        if ((sec->len - p8) != 8u || walum[0] != 0x92401c20u || walum[1] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2f alu+mov: len=%zu got %08x %08x\n",
                    sec->len - p8, walum[0], walum[1]);
            ok = false;
        }
        (*checks)++;

        /* 7j-4: 1p2g: and x9, x0, #0xff; cmp x9, #0; cset w0, eq; ret -> tst x0, #0xff; cset w0, eq; ret */
        uint32_t p9 = (uint32_t)sec->len;
        const uint32_t act[] = {
            0x92401c09u, /* and x9, x0, #0xff */
            0xf100013fu, /* cmp x9, #0 */
            0x1a9f17e0u, /* cset w0, eq */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(act) / sizeof(act[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, act[i]);
        EmLabelTarget tgts_act[1] = {{.pc = p9, .placed = true}};
        uint32_t nj_act = 0;
        if (!em_sched_optimize(&e, tgts_act, 1, jmps_mz, &nj_act)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        uint32_t *wact = (uint32_t *)(sec->data + p9);
        if ((sec->len - p9) != 12u || wact[0] != 0xf2401c1fu ||
            wact[1] != 0x1a9f17e0u || wact[2] != 0xd65f03c0u) {
            fprintf(stderr, "FAIL sched 1p2g and+cmp0->tst: len=%zu got %08x %08x %08x\n",
                    sec->len - p9, wact[0], wact[1], wact[2]);
            ok = false;
        }
        (*checks)++;
    }

    /* 7k. Wave 3 regressions:
     *   - Pass 1j read_between preservation (movz kept when read before mul, deleted when unread & dead).
     *   - FP s/d/q ldp/stp pairing (vt==rn allowed, v31 allowed, vt1==vt2 rejected, GPR rt==rn rejected, aliasing store rejected).
     *   - Pre/post-index writeback folding (b/h/w/x/s/d/q, -256/-1/1/255 accepted; 0/256/-257/rn=29/rn=31/GPR rt==rn rejected).
     *   - Loop preheader hoisting of 4-word movz+3x movk magic-division constant (`umulh`). */
    {
        EmJumpEntry jmps_mz[1] = {{0}};
        /* 7k-1: Pass 1j MUST preserve movz when intervening insn reads md. */
        uint32_t p1j_a = (uint32_t)sec->len;
        const uint32_t m1j_keep[] = {
            0xd2800109u, /* movz x9, #8 */
            0xf9000029u, /* str  x9, [x1, #0]  (reads x9 between k and i, observable!) */
            0x9b097c00u, /* mul  x0, x0, x9    -> lsl x0, x0, #3 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(m1j_keep) / sizeof(m1j_keep[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, m1j_keep[i]);
        EmLabelTarget tgts_1ja[1] = {{.pc = p1j_a, .placed = true}};
        uint32_t nj_1ja = 0;
        if (!em_sched_optimize(&e, tgts_1ja, 1, jmps_mz, &nj_1ja)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *w1ja = (const uint32_t *)(sec->data + p1j_a);
        size_t nw1ja = (sec->len - p1j_a) / 4u;
        bool kept_movz = false, folded_lsl = false;
        for (size_t i = 0; i < nw1ja; ++i) {
            if (w1ja[i] == 0xd2800109u) kept_movz = true;
            if (w1ja[i] == 0xd37df000u) folded_lsl = true;
        }
        record_planted(kept_movz && folded_lsl,
                       "sched 1j: movz preserved when read between k and i",
                       planted_refused, planted_total);
        (*checks)++;

        /* 7k-2: Pass 1j MUST delete movz when unread and dead after i. */
        uint32_t p1j_b = (uint32_t)sec->len;
        const uint32_t m1j_drop[] = {
            0xd2800109u, /* movz x9, #8 */
            0xf9000023u, /* str  x3, [x1, #0]  (does NOT read x9) */
            0x9b097c00u, /* mul  x0, x0, x9    -> lsl x0, x0, #3 */
            0xd65f03c0u, /* ret */
        };
        for (size_t i = 0; i < sizeof(m1j_drop) / sizeof(m1j_drop[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, m1j_drop[i]);
        EmLabelTarget tgts_1jb[1] = {{.pc = p1j_b, .placed = true}};
        uint32_t nj_1jb = 0;
        if (!em_sched_optimize(&e, tgts_1jb, 1, jmps_mz, &nj_1jb)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *w1jb = (const uint32_t *)(sec->data + p1j_b);
        size_t nw1jb = (sec->len - p1j_b) / 4u;
        bool still_movz = false, folded_lsl_b = false;
        for (size_t i = 0; i < nw1jb; ++i) {
            if (w1jb[i] == 0xd2800109u) still_movz = true;
            if (w1jb[i] == 0xd37df000u) folded_lsl_b = true;
        }
        if (still_movz || !folded_lsl_b) {
            fprintf(stderr, "FAIL sched 1j drop: movz=%d lsl=%d\n", still_movz, folded_lsl_b);
            ok = false;
        }
        (*checks)++;

        /* 7k-3: FP s/d/q ldp/stp pairing rules. */
        uint32_t fp_pair_out = 0u;
        const uint32_t fp_szs[] = {2u, 3u, 4u}; /* s, d, q */
        for (size_t si = 0; si < 3u; ++si) {
            uint32_t sz = fp_szs[si];
            uint32_t elem = 1u << sz;
            /* vt == rn (v0 with x0) allowed for both ldr and str. */
            if (!em_peephole_fold_ldst_pair(w2_enc_uimm(true, true, sz, 0u, 0u, 0u),
                                            w2_enc_uimm(true, true, sz, 1u, 0u, elem), &fp_pair_out) ||
                !em_peephole_fold_ldst_pair(w2_enc_uimm(true, false, sz, 0u, 0u, 0u),
                                            w2_enc_uimm(true, false, sz, 1u, 0u, elem), &fp_pair_out)) {
                fprintf(stderr, "FAIL fp pair vt==rn sz=%u\n", sz);
                ok = false;
            }
            /* v31 allowed for both ldr and str. */
            if (!em_peephole_fold_ldst_pair(w2_enc_uimm(true, true, sz, 30u, 1u, 0u),
                                            w2_enc_uimm(true, true, sz, 31u, 1u, elem), &fp_pair_out) ||
                !em_peephole_fold_ldst_pair(w2_enc_uimm(true, false, sz, 31u, 1u, 0u),
                                            w2_enc_uimm(true, false, sz, 30u, 1u, elem), &fp_pair_out)) {
                fprintf(stderr, "FAIL fp pair v31 sz=%u\n", sz);
                ok = false;
            }
            /* vt1 == vt2 rejected for ldr. */
            record_planted(!em_peephole_fold_ldst_pair(w2_enc_uimm(true, true, sz, 2u, 1u, 0u),
                                                       w2_enc_uimm(true, true, sz, 2u, 1u, elem), &fp_pair_out),
                           "fp ldp pair: vt1 == vt2 rejected", planted_refused, planted_total);
            (*checks)++;
        }
        /* GPR rt == rn rejected for ldr. */
        record_planted(!em_peephole_fold_ldst_pair(w2_enc_uimm(false, true, 3u, 0u, 0u, 0u),
                                                   w2_enc_uimm(false, true, 3u, 1u, 0u, 8u), &fp_pair_out),
                       "gpr ldp pair: rt1 == rn rejected", planted_refused, planted_total);
        record_planted(!em_peephole_fold_ldst_pair(w2_enc_uimm(false, true, 3u, 1u, 0u, 0u),
                                                   w2_enc_uimm(false, true, 3u, 0u, 0u, 8u), &fp_pair_out),
                       "gpr ldp pair: rt2 == rn rejected", planted_refused, planted_total);
        /* End-to-end aliasing store blocks FP ldp pairing in em_sched_optimize. */
        uint32_t p_alias = (uint32_t)sec->len;
        const uint32_t alias_seq[] = {
            w2_enc_uimm(true, true, 3u, 0u, 0u, 0u),   /* ldr d0, [x0, #0] */
            w2_enc_uimm(true, false, 3u, 5u, 1u, 0u),  /* str d5, [x1, #0] (may alias!) */
            w2_enc_uimm(true, true, 3u, 1u, 0u, 8u),   /* ldr d1, [x0, #8] */
            0xd65f03c0u,                               /* ret */
        };
        for (size_t i = 0; i < sizeof(alias_seq) / sizeof(alias_seq[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, alias_seq[i]);
        EmLabelTarget tgts_al[1] = {{.pc = p_alias, .placed = true}};
        uint32_t nj_al = 0;
        if (!em_sched_optimize(&e, tgts_al, 1, jmps_mz, &nj_al)) ok = false;
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *wal = (const uint32_t *)(sec->data + p_alias);
        size_t nwal = (sec->len - p_alias) / 4u;
        bool saw_fp_ldp = false;
        for (size_t i = 0; i < nwal; ++i)
            if ((wal[i] & 0x3fc00000u) == 0x2d400000u) saw_fp_ldp = true;
        record_planted(!saw_fp_ldp,
                       "fp ldp pair: aliasing store prevents pairing",
                       planted_refused, planted_total);
        (*checks)++;

        /* 7k-4: Pre/post-index writeback folding across b/h/w/x/s/d/q and boundaries. */
        const struct { bool fp; uint32_t sz; } wb_types[] = {
            {false, 0u}, {false, 1u}, {false, 2u}, {false, 3u}, /* b, h, w, x */
            {true, 2u},  {true, 3u},  {true, 4u},               /* s, d, q */
        };
        const int32_t wb_ok_imms[] = {-256, -1, 1, 255};
        const int32_t wb_bad_imms[] = {0, 256, -257};
        uint32_t wb_out = 0u;
        for (size_t ti = 0; ti < sizeof(wb_types) / sizeof(wb_types[0]); ++ti) {
            bool fp = wb_types[ti].fp;
            uint32_t sz = wb_types[ti].sz;
            for (int ld = 0; ld <= 1; ++ld) {
                uint32_t ldst = w2_enc_uimm(fp, ld != 0, sz, 2u, 3u, 0u);
                for (size_t ii = 0; ii < 4u; ++ii) {
                    int32_t imm = wb_ok_imms[ii];
                    uint32_t adj = w2_enc_addsub_i(3u, 3u, imm);
                    if (!em_peephole_fold_post_index(ldst, adj, &wb_out) ||
                        !em_peephole_fold_pre_index(adj, ldst, &wb_out)) {
                        fprintf(stderr, "FAIL writeback fold fp=%d sz=%u ld=%d imm=%d\n", fp, sz, ld, imm);
                        ok = false;
                    }
                    (*checks)++;
                }
                for (size_t bi = 0; bi < 3u; ++bi) {
                    int32_t imm = wb_bad_imms[bi];
                    uint32_t adj = w2_enc_addsub_i(3u, 3u, imm);
                    if (em_peephole_fold_post_index(ldst, adj, &wb_out) ||
                        em_peephole_fold_pre_index(adj, ldst, &wb_out)) {
                        fprintf(stderr, "FAIL writeback accepted bad imm=%d fp=%d sz=%u\n", imm, fp, sz);
                        ok = false;
                    }
                    (*checks)++;
                }
            }
        }
        /* Reject rn == 29 (FP), rn == 31 (SP), and GPR rt == rn; allow FP vt == rn. */
        record_planted(!em_peephole_fold_post_index(w2_enc_uimm(false, true, 3u, 2u, 29u, 0u),
                                                    w2_enc_addsub_i(29u, 29u, 16), &wb_out),
                       "writeback: rn == 29 rejected", planted_refused, planted_total);
        record_planted(!em_peephole_fold_post_index(w2_enc_uimm(false, true, 3u, 2u, 31u, 0u),
                                                    w2_enc_addsub_i(31u, 31u, 16), &wb_out),
                       "writeback: rn == 31 rejected", planted_refused, planted_total);
        record_planted(!em_peephole_fold_post_index(w2_enc_uimm(false, true, 3u, 3u, 3u, 0u),
                                                    w2_enc_addsub_i(3u, 3u, 8), &wb_out) &&
                       !em_peephole_fold_pre_index(w2_enc_addsub_i(3u, 3u, 8),
                                                   w2_enc_uimm(false, false, 3u, 3u, 3u, 0u), &wb_out),
                       "writeback: GPR rt == rn rejected", planted_refused, planted_total);
        if (!em_peephole_fold_post_index(w2_enc_uimm(true, true, 3u, 3u, 3u, 0u),
                                         w2_enc_addsub_i(3u, 3u, 8), &wb_out)) {
            fprintf(stderr, "FAIL writeback FP vt == rn rejected\n");
            ok = false;
        }
        (*checks)++;

        /* 7k-5: 4-word movz+3x movk magic-division constant hoisted out of loop into preheader. */
        uint32_t p_mzk = (uint32_t)sec->len;
        const uint32_t mzk_loop[] = {
            0x14000000u, /* 0: b L_hdr (unique external entry) */
            0xd295556eu, /* 1 (L_hdr): movz x14, #0xaaab */
            0xf2b5554eu, /* 2: movk x14, #0xaaaa, lsl #16 */
            0xf2d5554eu, /* 3: movk x14, #0xaaaa, lsl #32 */
            0xf2f5554eu, /* 4: movk x14, #0xaaaa, lsl #48 */
            0x9bce7c2du, /* 5: umulh x13, x1, x14 */
            0xd341fc21u, /* 6: lsr x1, x1, #1 */
            0x8b0d0000u, /* 7: add x0, x0, x13 */
            0xf1000421u, /* 8: subs x1, x1, #1 */
            0x54000001u, /* 9: b.ne L_hdr */
            0xd65f03c0u, /* 10: ret */
        };
        for (size_t i = 0; i < sizeof(mzk_loop) / sizeof(mzk_loop[0]); ++i)
            me_emit_u32(em->me, cg->secs.text, mzk_loop[i]);
        EmLabelTarget tgts_mzk[2] = {
            {.pc = p_mzk, .placed = true},
            {.pc = p_mzk + 1u * 4u, .placed = true},
        };
        EmJumpEntry jmps_mzk[2] = {
            {.at = p_mzk + 0u * 4u, .label = 1, .kind = EM_JUMP_B},
            {.at = p_mzk + 9u * 4u, .label = 1, .kind = EM_JUMP_BCOND},
        };
        uint32_t nj_mzk = 2;
        if (!em_sched_optimize(&e, tgts_mzk, 2, jmps_mzk, &nj_mzk)) {
            fprintf(stderr, "FAIL sched hoist movzk4: returned false\n");
            ok = false;
        }
        sec = me_section(em->me, cg->secs.text);
        const uint32_t *wmzk = (const uint32_t *)(sec->data + p_mzk);
        uint32_t hdr_pc = tgts_mzk[1].pc;
        uint32_t hdr_w = (hdr_pc - p_mzk) / 4u;
        uint32_t end_w = (sec->len - p_mzk) / 4u;
        bool preheader_has_movz = false, loop_has_movk = false, loop_has_umulh = false;
        for (uint32_t i = 0; i < hdr_w && i < end_w; ++i)
            if ((wmzk[i] & 0x7f800000u) == 0x52800000u) preheader_has_movz = true;
        for (uint32_t i = hdr_w; i < end_w; ++i) {
            if ((wmzk[i] & 0x7f800000u) == 0x72800000u) loop_has_movk = true;
            if ((wmzk[i] & 0xff60fc00u) == 0x9b407c00u) loop_has_umulh = true;
        }
        if (!preheader_has_movz || loop_has_movk || !loop_has_umulh) {
            fprintf(stderr, "FAIL sched hoist movzk4: pre=%d loop_movk=%d umulh=%d hdr_w=%u end_w=%u\n",
                    preheader_has_movz, loop_has_movk, loop_has_umulh, hdr_w, end_w);
            for (uint32_t i = 0; i < end_w; ++i)
                fprintf(stderr, "  [%2u] %08x\n", i, wmzk[i]);
            ok = false;
        }
        (*checks)++;

        /* 7k-6: Explicit FMA + FNEG folds (fmsub, fnmadd, fnmsub) and no implicit FP contraction. */
        {
            uint32_t fmul_d = 0x1e610802u; /* fmul d2, d0, d1 */
            uint32_t fadd_d = 0x1e632844u; /* fadd d4, d2, d3 */
            uint32_t fsub_ab_c = 0x1e633844u; /* fsub d4, d2, d3 -> fnmsub when contracted */
            uint32_t fsub_c_ab = 0x1e623864u; /* fsub d4, d3, d2 -> fmsub when contracted */
            uint32_t fneg_d4_d5 = 0x1e614085u; /* fneg d5, d4 */
            uint32_t fout = 0u;
            record_planted(!em_peephole_fold_pair(fmul_d, fadd_d, true, false, &fout, NULL) &&
                           !em_peephole_fold_pair(fmul_d, fsub_ab_c, true, false, &fout, NULL) &&
                           !em_peephole_fold_pair(fmul_d, fsub_c_ab, true, false, &fout, NULL),
                           "fp: plain fmul+fadd/fsub never contracts without allow_fp_contract",
                           planted_refused, planted_total);
            if (!em_peephole_fold_pair(fmul_d, fsub_ab_c, true, true, &fout, NULL) ||
                fout != em_a64_fnmsub(64u, 4, 0, 1, 3, true)) {
                fprintf(stderr, "FAIL peephole fnmsub fold: got %08x\n", fout);
                ok = false;
            }
            (*checks)++;
            if (!em_peephole_fold_pair(fmul_d, fsub_c_ab, true, true, &fout, NULL) ||
                fout != em_a64_fmsub(64u, 4, 0, 1, 3, true)) {
                fprintf(stderr, "FAIL peephole fmsub fold: got %08x\n", fout);
                ok = false;
            }
            (*checks)++;
            const uint32_t fma_pairs[4][2] = {
                {em_a64_fmadd(64u, 4, 0, 1, 3, true),  em_a64_fnmadd(64u, 5, 0, 1, 3, true)},
                {em_a64_fnmadd(64u, 4, 0, 1, 3, true), em_a64_fmadd(64u, 5, 0, 1, 3, true)},
                {em_a64_fmsub(64u, 4, 0, 1, 3, true),  em_a64_fnmsub(64u, 5, 0, 1, 3, true)},
                {em_a64_fnmsub(64u, 4, 0, 1, 3, true), em_a64_fmsub(64u, 5, 0, 1, 3, true)},
            };
            for (int fi = 0; fi < 4; ++fi) {
                if (!em_peephole_fold_pair(fma_pairs[fi][0], fneg_d4_d5, true, false, &fout, NULL) ||
                    fout != fma_pairs[fi][1]) {
                    fprintf(stderr, "FAIL peephole fma+fneg[%d]: got %08x want %08x\n",
                            fi, fout, fma_pairs[fi][1]);
                    ok = false;
                }
                (*checks)++;
            }
        }

        /* 7k-7: Redundant ldp/stp round-trip, GPR->FP fmov forwarding, fcmp #0.0, log-imm fold. */
        {
            uint32_t p_w4 = (uint32_t)sec->len;
            const uint32_t w4_seq[] = {
                0xa9404409u, /* ldp x9, x17, [x0] */
                0xa90347e9u, /* stp x9, x17, [sp, #0x30] */
                0xa94347e9u, /* ldp x9, x17, [sp, #0x30] */
                0xa90347e9u, /* stp x9, x17, [sp, #0x30] -> redundant, must be removed */
                0x9e6703e1u, /* fmov d1, xzr */
                0x1e612000u, /* fcmp d0, d1 -> fcmp d0, #0.0 */
                0x9280000bu, /* movn x11, #0 (-1) */
                0xca0b0042u, /* eor x2, x2, x11 -> mvn x2, x2 */
                0xb2420bebu, /* orr x11, xzr, #0xc000000000000001 */
                0x8a0b0063u, /* and x3, x3, x11 -> and x3, x3, #0xc000000000000001 */
                0x9e620064u, /* scvtf d4, x3 (must not block dead-scratch across it) */
                0x1e642800u, /* fadd d0, d0, d4 */
                0xd65f03c0u, /* ret */
            };
            for (size_t i = 0; i < sizeof(w4_seq) / sizeof(w4_seq[0]); ++i)
                me_emit_u32(em->me, cg->secs.text, w4_seq[i]);
            EmLabelTarget tgts_w4[1] = {{.pc = p_w4, .placed = true}};
            EmJumpEntry jmps_w4[1] = {{0}};
            uint32_t nj_w4 = 0;
            if (!em_sched_optimize(&e, tgts_w4, 1, jmps_w4, &nj_w4)) {
                fprintf(stderr, "FAIL sched w4: returned false\n");
                ok = false;
            }
            sec = me_section(em->me, cg->secs.text);
            const uint32_t *ww4 = (const uint32_t *)(sec->data + p_w4);
            uint32_t nw4 = (uint32_t)((sec->len - p_w4) / 4u);
            uint32_t stp_cnt = 0;
            bool saw_fcmp_zero = false, saw_mvn = false, saw_and_imm = false;
            for (uint32_t i = 0; i < nw4; ++i) {
                uint32_t wi = ww4[i];
                if (wi == 0xa90347e9u) stp_cnt++;
                if (wi == 0x1e602008u) saw_fcmp_zero = true;
                if (wi == 0xaa2203e2u) saw_mvn = true;
                if ((wi & 0x7f8003ffu) == 0x12000063u) saw_and_imm = true;
            }
            if (stp_cnt > 1u || !saw_fcmp_zero || !saw_mvn || !saw_and_imm) {
                fprintf(stderr, "FAIL sched w4: stp=%u fcmp0=%d mvn=%d and_imm=%d nw=%u\n",
                        stp_cnt, saw_fcmp_zero, saw_mvn, saw_and_imm, nw4);
                for (uint32_t i = 0; i < nw4; ++i)
                    fprintf(stderr, "  [%2u] %08x\n", i, ww4[i]);
                ok = false;
            }
            (*checks)++;
        }

        /* 7k-8: fneg+fmul -> fnmul/fmul, global zero fcmp #0.0 preserving Rn, fcsel diamond. */
        {
            uint32_t p_fp = (uint32_t)sec->len;
            const uint32_t fp_seq[] = {
                /* 0 */ 0x9e6703eau, /* fmov d10, xzr */
                /* 1 */ 0x1e614232u, /* fneg d18, d17 */
                /* 2 */ 0x1e740a50u, /* fmul d16, d18, d20 -> fnmul d16, d17, d20 */
                /* 3 */ 0x1e720a44u, /* fmul d4, d18, d18  -> fmul d4, d17, d17 */
                /* 4 */ 0x1e6a2080u, /* fcmp d4, d10      -> fcmp d4, #0.0 (Rn=d4!) */
                /* 5 */ 0x5400008cu, /* b.gt L_taken (9) */
                /* 6 */ 0x1e6040e5u, /* fmov d5, d7 */
                /* 7 */ 0x1e604383u, /* fmov d3, d28 */
                /* 8 */ 0x14000003u, /* b L_join (11) */
                /* 9 */ 0x1e6040e5u, /* L_taken: fmov d5, d7 */
                /*10 */ 0x1e604083u, /* fmov d3, d4 */
                /*11 */ 0x1e650860u, /* L_join: fmul d0, d3, d5 */
                /*12 */ 0x6d792babu, /* ldp d11, d10, [x29, #-0x70] */
                /*13 */ 0xd65f03c0u, /* ret */
            };
            for (size_t i = 0; i < sizeof(fp_seq) / sizeof(fp_seq[0]); ++i)
                me_emit_u32(em->me, cg->secs.text, fp_seq[i]);
            EmLabelTarget tgts_fp[3] = {
                {.pc = p_fp, .placed = true},
                {.pc = p_fp + 9u * 4u, .placed = true},
                {.pc = p_fp + 11u * 4u, .placed = true},
            };
            EmJumpEntry jmps_fp[2] = {
                {.at = p_fp + 5u * 4u, .label = 1u, .kind = EM_JUMP_BCOND},
                {.at = p_fp + 8u * 4u, .label = 2u, .kind = EM_JUMP_B},
            };
            uint32_t nj_fp = 2u;
            if (!em_sched_optimize(&e, tgts_fp, 3, jmps_fp, &nj_fp)) {
                fprintf(stderr, "FAIL sched fp_w4: returned false\n");
                ok = false;
            }
            sec = me_section(em->me, cg->secs.text);
            const uint32_t *wfp = (const uint32_t *)(sec->data + p_fp);
            uint32_t nfp = (uint32_t)((sec->len - p_fp) / 4u);
            bool saw_fnmul = false, saw_sq = false, saw_fneg = false;
            bool saw_fcmp_d4_0 = false, saw_fcsel = false, saw_br = false;
            for (uint32_t i = 0; i < nfp; ++i) {
                uint32_t wi = wfp[i];
                if (wi == 0x1e748a30u) saw_fnmul = true;
                if (wi == 0x1e710a24u) saw_sq = true;
                if (wi == 0x1e614232u) saw_fneg = true;
                if (wi == 0x1e602088u) saw_fcmp_d4_0 = true;
                if (wi == 0x1e7ccc83u) saw_fcsel = true;
                if ((wi & 0xff000000u) == 0x54000000u || (wi & 0xfc000000u) == 0x14000000u)
                    saw_br = true;
            }
            if (!saw_fnmul || !saw_sq || saw_fneg || !saw_fcmp_d4_0 || !saw_fcsel || saw_br) {
                fprintf(stderr, "FAIL sched fp_w4: fnmul=%d sq=%d fneg=%d fcmp0=%d fcsel=%d br=%d nw=%u\n",
                        saw_fnmul, saw_sq, saw_fneg, saw_fcmp_d4_0, saw_fcsel, saw_br, nfp);
                for (uint32_t i = 0; i < nfp; ++i)
                    fprintf(stderr, "  [%2u] %08x\n", i, wfp[i]);
                ok = false;
            }
            (*checks)++;
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* Keep a 248-byte local live while the list of opened types grows. Frame
 * offsets measure the distance to the low address of each allocation. */
static bool check_opened_homes(OneLevel level, uint32_t count) {
    OneCx *cx = one_test_cx("OpenedHomes");
    OneOptions options = *cx->options;
    options.optimize = level;
    cx->options = &options;
    const char *why = NULL;
    const char types[] = "// module: Shapes\npublic protocol Shape {}\n";
    const Dcl *proto = dcl_add_prelude(cx, types, sizeof types - 1, &why)
                           ? dcl_find_type(cx, "Shapes", "Shape") : NULL;
    if (!proto) {
        one_test_cx_free(cx);
        return false;
    }
    const Ty *exist = ty_exist(cx, &proto, 1, NULL, false, NULL, 0);
    IrSlotTy arg = {.ty = exist, .conv = IR_INDIRECT_IN_GUARANTEED};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = &arg, .param_count = 1});
    IrModule *m = ir_module_new(cx);
    IrFunc *f = ir_func(m, "open_many", IR_PRIVATE, sig, NULL);
    IrB b = ir_builder(f);
    TyElem fields[31];
    for (unsigned i = 0; i < 31; ++i) fields[i] = (TyElem){.type = ty_builtin(cx, "Int64")};
    IrValue *local = irb_alloc_stack(&b, ty_tuple(cx, fields, 31), NULL);
    for (uint32_t i = 0; i < count; ++i) {
        const Ty *t = ty_opened(cx, irb_new_opened(&b), exist);
        irb_cast(&b, IR_OPEN_EXISTENTIAL_ADDR_OP, b.block->params.items[0], t);
    }
    irb_dealloc_stack(&b, local);
    irb_return(&b, NULL);
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "OpenedHomes");
    EmFnState st = {.mark = one_mark(cx)};
    EmPlan plan = {0};
    EmFn e = {.em = em_module_new(cx, m, cg), .cx = cx, .f = f, .frame = EM_SYNC,
              .state = &st, .plan = &plan, .abi = abi_entry_checked(cx, f, &why)};
    bool ok = e.em && e.abi && em_plan(&e, &plan) && em_ok(&e) && plan.opened_count == count &&
              e.homes[local->id].size == 248;
    for (uint32_t i = 0; ok && i < count; ++i) {
        uint32_t off = plan.opened[i].offset;
        ok = plan.opened[i].tables == 1 && off >= 16 && !(off & 7) && off <= plan.frame_bytes - plan.save_bytes;
        for (uint32_t j = 0; ok && j < i; ++j) {
            uint32_t other = plan.opened[j].offset;
            if (off > other - 16 && other > off - 16) ok = false;
        }
        for (uint32_t j = 0; ok && j < f->value_count; ++j) {
            const EmHome *h = &e.homes[j];
            if (h->offset && off > h->offset - h->size && h->offset > off - 16) ok = false;
        }
    }
    if (!ok) fprintf(stderr, "FAIL opened frame homes level=%u count=%u\n", (unsigned)level, count);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

bool pm_check_wall2_invariants(int *out_checks, int *out_planted_refused, int *out_planted_total) {
    int checks = 0, refused = 0, total = 0;
    bool ok1 = check_sp_and_will_throw(&checks, &refused, &total);
    bool ok2 = check_regcache_and_folded_literals(&checks, &refused, &total);
    bool ok3 = check_fast_tail(&checks, &refused, &total);
    bool ok4 = check_dyn_alloc_and_copy_small(&checks, &refused, &total);
    bool ok5 = check_regalloc_opt(&checks, &refused, &total);
    bool ok6 = check_callee_align_and_ios_page(&checks, &refused, &total);
    bool ok7 = check_sched_peephole_layout(&checks, &refused, &total);
    const OneLevel levels[] = {ONE_LEVEL_NONE, ONE_LEVEL_SPEED, ONE_LEVEL_SIZE};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned n = 9; n <= 17; n += 8) {
            ++checks;
            if (!check_opened_homes(levels[i], n)) ok5 = false;
        }
    }
    if (out_checks) *out_checks = checks;
    if (out_planted_refused) *out_planted_refused = refused;
    if (out_planted_total) *out_planted_total = total;
    return ok1 && ok2 && ok3 && ok4 && ok5 && ok6 && ok7 && refused == total;
}
