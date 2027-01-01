/*
 * em_peephole.h: general ARM64 instruction encoders and peephole combiners.
 *
 * Provides:
 *   1. Exact ARM64 encoders for multiply-accumulate (madd/msub/mneg/smaddl/umaddl/smsubl/umsubl),
 *      shifted-register ALU (add/sub/and/bic/orr/orn/eor/eon), bitfield and rotate/extract
 *      (ubfx/sbfx/bfi/bfxil/extr/ror), load/store pairing (ldp/stp GPR & FP), scaled and
 *      pre/post-index load/store addressing, and explicitly contracted FP FMA (fmadd/fmsub/
 *      fnmadd/fnmsub).
 *   2. A general ARM64 instruction-stream peephole combiner (em_peephole_combine_buf) that
 *      respects branch targets and relocation PCs.
 *   3. Pure IR/emission-time helpers for DivRemPairs, constant multiply/div/rem strength reduction,
 *      shifted-ALU folding, rotate recognition, bit-clear (bic/orn), and madd/msub/mneg fusion.
 *
 * Floating-point strictness: fmadd/fmsub/fnmadd/fnmsub are NEVER emitted unless the caller
 * explicitly requests contraction (allow_contract == true).
 */
#ifndef RAPIDC_ONE_EM_PEEPHOLE_H
#define RAPIDC_ONE_EM_PEEPHOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum EmA64Shift {
    EM_SH_LSL = 0,
    EM_SH_LSR = 1,
    EM_SH_ASR = 2,
    EM_SH_ROR = 3,
} EmA64Shift;

typedef enum EmA64AddrMode {
    EM_ADDR_POST = 1,
    EM_ADDR_OFFSET = 2,
    EM_ADDR_PRE = 3,
} EmA64AddrMode;

/* ---- Immediate encoders ---- */

/* Encodes ARM64 ADD/SUB/ADDS/SUBS 12-bit unsigned immediate with optional LSL #12.
 * Returns (sh << 22 | imm12 << 10) in *enc. */
bool em_a64_enc_addsub_imm(uint64_t val, uint32_t *enc);

/* Encodes ARM64 32-bit or 64-bit logical immediate (N:immr:imms in bits 22:10). */
bool em_a64_enc_log_imm(bool is64, uint64_t val, uint32_t *enc);

/* ---- Multiply-accumulate ---- */

uint32_t em_a64_madd(bool is64, int rd, int rn, int rm, int ra);
uint32_t em_a64_msub(bool is64, int rd, int rn, int rm, int ra);
uint32_t em_a64_mneg(bool is64, int rd, int rn, int rm);
uint32_t em_a64_smaddl(int rd, int rn, int rm, int ra);
uint32_t em_a64_smsubl(int rd, int rn, int rm, int ra);
uint32_t em_a64_umaddl(int rd, int rn, int rm, int ra);
uint32_t em_a64_umsubl(int rd, int rn, int rm, int ra);

/* ---- Shifted-register ALU ---- */

uint32_t em_a64_addsub_shifted(bool is64, bool sub, bool setflags,
                               int rd, int rn, int rm, EmA64Shift shift, uint32_t amt);
/* opc: 0 = AND/BIC, 1 = ORR/ORN, 2 = EOR/EON, 3 = ANDS/BICS. */
uint32_t em_a64_log_shifted(bool is64, uint32_t opc, bool neg_rm,
                            int rd, int rn, int rm, EmA64Shift shift, uint32_t amt);
uint32_t em_a64_bic(bool is64, int rd, int rn, int rm);
uint32_t em_a64_orn(bool is64, int rd, int rn, int rm);
uint32_t em_a64_eon(bool is64, int rd, int rn, int rm);

/* ---- Bitfield, extract, rotate ---- */

uint32_t em_a64_extr(bool is64, int rd, int rn, int rm, uint32_t lsb);
uint32_t em_a64_ror_imm(bool is64, int rd, int rn, uint32_t ror);
uint32_t em_a64_ubfx(bool is64, int rd, int rn, uint32_t lsb, uint32_t width);
uint32_t em_a64_sbfx(bool is64, int rd, int rn, uint32_t lsb, uint32_t width);
uint32_t em_a64_bfi(bool is64, int rd, int rn, uint32_t lsb, uint32_t width);
uint32_t em_a64_bfxil(bool is64, int rd, int rn, uint32_t lsb, uint32_t width);

/* ---- Load/store pairing & addressing modes ---- */

/* Check whether byte_off fits signed 7-bit scaled LDP/STP offset. */
bool em_a64_pair_off_ok(uint32_t scale_log2, int64_t byte_off);
/* Check whether byte_off fits signed 9-bit pre/post-index LDR/STR offset. */
bool em_a64_simm9_ok(int64_t byte_off);

uint32_t em_a64_ldp_gpr(bool is64, int rt1, int rt2, int rn, int32_t byte_off, EmA64AddrMode mode);
uint32_t em_a64_stp_gpr(bool is64, int rt1, int rt2, int rn, int32_t byte_off, EmA64AddrMode mode);
uint32_t em_a64_ldp_fp(uint32_t bits, int vt1, int vt2, int rn, int32_t byte_off, EmA64AddrMode mode);
uint32_t em_a64_stp_fp(uint32_t bits, int vt1, int vt2, int rn, int32_t byte_off, EmA64AddrMode mode);

/* Scaled/unscaled register-offset load/store: [rn, rm, lsl #s] (if scale) or [rn, rm].
 * For GPR, size_log2 in {0,1,2,3}. For FP, size_log2 in {0,1,2,3,4} (4 = Q/128-bit). */
uint32_t em_a64_ldr_scaled(uint32_t size_log2, bool is_fp, int rt, int rn, int rm, bool scale);
uint32_t em_a64_str_scaled(uint32_t size_log2, bool is_fp, int rt, int rn, int rm, bool scale);

/* Pre-index ([rn, #simm9]!) or post-index ([rn], #simm9) load/store. */
uint32_t em_a64_ldr_wb(uint32_t size_log2, bool is_fp, int rt, int rn, int32_t simm9, bool pre);
uint32_t em_a64_str_wb(uint32_t size_log2, bool is_fp, int rt, int rn, int32_t simm9, bool pre);

/* ---- Floating-point fused multiply-add (explicit contraction only) ---- */

/* bits in {16, 32, 64}. Emits 0 if !allow_contract. */
uint32_t em_a64_fmadd(uint32_t bits, int rd, int rn, int rm, int ra, bool allow_contract);
uint32_t em_a64_fmsub(uint32_t bits, int rd, int rn, int rm, int ra, bool allow_contract);
uint32_t em_a64_fnmadd(uint32_t bits, int rd, int rn, int rm, int ra, bool allow_contract);
uint32_t em_a64_fnmsub(uint32_t bits, int rd, int rn, int rm, int ra, bool allow_contract);

/* ---- General ARM64 instruction-stream peephole combiner ---- */

typedef struct EmPeepholeStats {
    uint32_t madd_folded;
    uint32_t msub_folded;
    uint32_t mneg_folded;
    uint32_t shifted_alu_folded;
    uint32_t ror_extr_folded;
    uint32_t bic_orn_folded;
    uint32_t bfx_bfi_folded;
    uint32_t pair_ldp_stp_folded;
    uint32_t addr_mode_folded;
    uint32_t redundant_mov_removed;
    uint32_t divrem_reused;
    uint32_t fma_contracted;
} EmPeepholeStats;

/* In-place peephole combiner on a contiguous block of `count` ARM64 instruction words.
 * Never folds across any index `i` where `protected_mask[i]` is true (e.g. branch targets,
 * relocation sites, labels). Returns the new word count (<= count).
 * If `allow_fp_contract` is false (default for strict IEEE-754), FP fmul+fadd/fsub are untouched. */
size_t em_peephole_combine_buf(uint32_t *words, size_t count,
                               const uint8_t *protected_mask,
                               bool allow_fp_contract,
                               EmPeepholeStats *stats);

/* Live-pair folding helper for two adjacent single-word ARM64 instructions (prev, cur).
 * Returns true and sets *out_word if (prev, cur) combine into a single semantically equivalent
 * instruction assuming `prev`'s destination register is dead after `cur` (i.e. dead_tmp == true
 * when prev_rd == cur_rd or the caller proves prev_rd is dead). */
bool em_peephole_fold_pair(uint32_t prev, uint32_t cur, bool prev_rd_dead,
                           bool allow_fp_contract, uint32_t *out_word,
                           EmPeepholeStats *stats);

/* Returns true if (a, b) is an adjacent compatible GPR/FP LDR or STR pair that can merge
 * into LDP/STP with offset/pre/post addressing. */
bool em_peephole_fold_ldst_pair(uint32_t first, uint32_t second, uint32_t *out_word);

/* Returns true if (addr_op, ldst) can fold into scaled register-offset [rn, rm, lsl #s]. */
bool em_peephole_fold_scaled_addr(uint32_t addr_op, uint32_t ldst, bool addr_rd_dead,
                                  uint32_t *out_word);

/* Returns true if (ldst, ptr_add_imm) can fold into post-index [rn], #imm. */
bool em_peephole_fold_post_index(uint32_t ldst, uint32_t add_imm, uint32_t *out_word);

/* Returns true if (ptr_add_imm, ldst) can fold into pre-index [rn, #imm]!. */
bool em_peephole_fold_pre_index(uint32_t add_imm, uint32_t ldst, uint32_t *out_word);

/* Returns true if (lsl_w, lsr_w, orr_w) forms a constant rotate right (ROR/EXTR). */
bool em_peephole_fold_ror3(uint32_t w0, uint32_t w1, uint32_t w2,
                           bool temps_dead, uint32_t *out_word);

/* Returns true if (div_w, mul_w, sub_w) is a DivRem pair that folds into (div_w, msub_w). */
bool em_peephole_fold_divrem(uint32_t w_div, uint32_t w_mul, uint32_t w_sub,
                             bool mul_rd_dead, uint32_t *out_msub);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_EM_PEEPHOLE_H */
