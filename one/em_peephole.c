/*
 * em_peephole.c: general ARM64 instruction encoders and peephole combiners.
 */
#include "em_peephole.h"

#include <string.h>

static inline uint32_t r5(int r) { return (uint32_t)r & 31u; }
static inline uint32_t bits(uint32_t w, uint32_t hi, uint32_t lo) {
    return (w >> lo) & ((1u << (hi - lo + 1u)) - 1u);
}
static inline uint32_t fp_type_bits(uint32_t width) {
    return (width == 64u ? 1u : width == 32u ? 0u : 3u) << 22;
}

/* ---- Immediate encoders ---- */

bool em_a64_enc_addsub_imm(uint64_t val, uint32_t *enc) {
    if (val <= 0xFFFu) {
        *enc = (uint32_t)val << 10;
        return true;
    }
    if ((val & 0xFFFu) == 0u && (val >> 12) <= 0xFFFu) {
        *enc = (1u << 22) | ((uint32_t)(val >> 12) << 10);
        return true;
    }
    return false;
}

bool em_a64_enc_log_imm(bool is64, uint64_t val, uint32_t *enc) {
    uint32_t width = is64 ? 64u : 32u;
    if (!is64) val &= UINT32_MAX;
    if (val == 0u || (is64 ? val == ~UINT64_C(0) : val == UINT32_MAX))
        return false;
    uint32_t size = width;
    while (size > 2u) {
        uint32_t half = size >> 1;
        uint64_t hm = (UINT64_C(1) << half) - 1u;
        if ((val & hm) != ((val >> half) & hm)) break;
        size = half;
    }
    uint64_t sm = size == 64u ? ~UINT64_C(0) : ((UINT64_C(1) << size) - 1u);
    uint64_t elem = val & sm;
    uint32_t ones = (uint32_t)__builtin_popcountll(elem);
    if (!ones || ones >= size) return false;
    uint32_t immr;
    if ((elem & 1u) == 0u) {
        uint32_t tz = (uint32_t)__builtin_ctzll(elem);
        if ((elem >> tz) != ((UINT64_C(1) << ones) - 1u)) return false;
        immr = (size - tz) & (size - 1u);
    } else {
        uint64_t inv = (~elem) & sm;
        uint32_t tz0 = (uint32_t)__builtin_ctzll(inv);
        uint32_t zeros = size - ones;
        if ((inv >> tz0) != ((UINT64_C(1) << zeros) - 1u)) return false;
        immr = (size - (tz0 + zeros)) & (size - 1u);
    }
    uint32_t n = size == 64u ? 1u : 0u;
    uint32_t imms = ((0u - (size << 1)) & 0x3Fu) | (ones - 1u);
    *enc = (n << 22) | (immr << 16) | (imms << 10);
    return true;
}

/* ---- Multiply-accumulate ---- */

uint32_t em_a64_madd(bool is64, int rd, int rn, int rm, int ra) {
    return (is64 ? 0x9B000000u : 0x1B000000u) |
           (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_msub(bool is64, int rd, int rn, int rm, int ra) {
    return (is64 ? 0x9B008000u : 0x1B008000u) |
           (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_mneg(bool is64, int rd, int rn, int rm) {
    return em_a64_msub(is64, rd, rn, rm, 31);
}

uint32_t em_a64_smaddl(int rd, int rn, int rm, int ra) {
    return 0x9B200000u | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_smsubl(int rd, int rn, int rm, int ra) {
    return 0x9B208000u | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_umaddl(int rd, int rn, int rm, int ra) {
    return 0x9BA00000u | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_umsubl(int rd, int rn, int rm, int ra) {
    return 0x9BA08000u | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

/* ---- Shifted-register ALU ---- */

uint32_t em_a64_addsub_shifted(bool is64, bool sub, bool setflags,
                               int rd, int rn, int rm, EmA64Shift shift, uint32_t amt) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t op = sub ? (1u << 30) : 0u;
    uint32_t s = setflags ? (1u << 29) : 0u;
    return sf | op | s | 0x0B000000u |
           (((uint32_t)shift & 3u) << 22) | (r5(rm) << 16) |
           ((amt & (is64 ? 63u : 31u)) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_log_shifted(bool is64, uint32_t opc, bool neg_rm,
                            int rd, int rn, int rm, EmA64Shift shift, uint32_t amt) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    return sf | ((opc & 3u) << 29) | 0x0A000000u |
           (((uint32_t)shift & 3u) << 22) | (neg_rm ? (1u << 21) : 0u) |
           (r5(rm) << 16) | ((amt & (is64 ? 63u : 31u)) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_bic(bool is64, int rd, int rn, int rm) {
    return em_a64_log_shifted(is64, 0u, true, rd, rn, rm, EM_SH_LSL, 0u);
}

uint32_t em_a64_orn(bool is64, int rd, int rn, int rm) {
    return em_a64_log_shifted(is64, 1u, true, rd, rn, rm, EM_SH_LSL, 0u);
}

uint32_t em_a64_eon(bool is64, int rd, int rn, int rm) {
    return em_a64_log_shifted(is64, 2u, true, rd, rn, rm, EM_SH_LSL, 0u);
}

/* ---- Bitfield, extract, rotate ---- */

uint32_t em_a64_extr(bool is64, int rd, int rn, int rm, uint32_t lsb) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n = is64 ? (1u << 22) : 0u;
    uint32_t mask = is64 ? 63u : 31u;
    return sf | 0x13800000u | n | (r5(rm) << 16) | ((lsb & mask) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_ror_imm(bool is64, int rd, int rn, uint32_t ror) {
    return em_a64_extr(is64, rd, rn, rn, ror);
}

static uint32_t a64_bfm(bool is64, uint32_t opc, int rd, int rn, uint32_t immr, uint32_t imms) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n = is64 ? (1u << 22) : 0u;
    return sf | ((opc & 3u) << 29) | 0x13000000u | n |
           ((immr & 63u) << 16) | ((imms & 63u) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_ubfx(bool is64, int rd, int rn, uint32_t lsb, uint32_t width) {
    return a64_bfm(is64, 2u, rd, rn, lsb, lsb + width - 1u);
}

uint32_t em_a64_sbfx(bool is64, int rd, int rn, uint32_t lsb, uint32_t width) {
    return a64_bfm(is64, 0u, rd, rn, lsb, lsb + width - 1u);
}

uint32_t em_a64_bfi(bool is64, int rd, int rn, uint32_t lsb, uint32_t width) {
    uint32_t w = is64 ? 64u : 32u;
    uint32_t immr = (w - (lsb & (w - 1u))) & (w - 1u);
    return a64_bfm(is64, 1u, rd, rn, immr, width - 1u);
}

uint32_t em_a64_bfxil(bool is64, int rd, int rn, uint32_t lsb, uint32_t width) {
    return a64_bfm(is64, 1u, rd, rn, lsb, lsb + width - 1u);
}

/* ---- Load/store pairing & addressing modes ---- */

bool em_a64_pair_off_ok(uint32_t scale_log2, int64_t byte_off) {
    int64_t scale = INT64_C(1) << scale_log2;
    if ((byte_off & (scale - 1)) != 0) return false;
    int64_t scaled = byte_off >> scale_log2;
    return scaled >= -64 && scaled <= 63;
}

bool em_a64_simm9_ok(int64_t byte_off) {
    return byte_off >= -256 && byte_off <= 255;
}

uint32_t em_a64_ldp_gpr(bool is64, int rt1, int rt2, int rn, int32_t byte_off, EmA64AddrMode mode) {
    uint32_t scale = is64 ? 3u : 2u;
    uint32_t imm7 = (uint32_t)(byte_off >> scale) & 0x7Fu;
    uint32_t opc = is64 ? 2u : 0u;
    return (opc << 30) | 0x28400000u | (((uint32_t)mode & 3u) << 23) |
           (imm7 << 15) | (r5(rt2) << 10) | (r5(rn) << 5) | r5(rt1);
}

uint32_t em_a64_stp_gpr(bool is64, int rt1, int rt2, int rn, int32_t byte_off, EmA64AddrMode mode) {
    uint32_t scale = is64 ? 3u : 2u;
    uint32_t imm7 = (uint32_t)(byte_off >> scale) & 0x7Fu;
    uint32_t opc = is64 ? 2u : 0u;
    return (opc << 30) | 0x28000000u | (((uint32_t)mode & 3u) << 23) |
           (imm7 << 15) | (r5(rt2) << 10) | (r5(rn) << 5) | r5(rt1);
}

static uint32_t fp_pair_opc(uint32_t width, uint32_t *scale_out) {
    if (width == 128u) { *scale_out = 4u; return 2u; }
    if (width == 64u) { *scale_out = 3u; return 1u; }
    *scale_out = 2u;
    return 0u;
}

uint32_t em_a64_ldp_fp(uint32_t width, int vt1, int vt2, int rn, int32_t byte_off, EmA64AddrMode mode) {
    uint32_t scale = 3u;
    uint32_t opc = fp_pair_opc(width, &scale);
    uint32_t imm7 = (uint32_t)(byte_off >> scale) & 0x7Fu;
    return (opc << 30) | 0x2C400000u | (((uint32_t)mode & 3u) << 23) |
           (imm7 << 15) | (r5(vt2) << 10) | (r5(rn) << 5) | r5(vt1);
}

uint32_t em_a64_stp_fp(uint32_t width, int vt1, int vt2, int rn, int32_t byte_off, EmA64AddrMode mode) {
    uint32_t scale = 3u;
    uint32_t opc = fp_pair_opc(width, &scale);
    uint32_t imm7 = (uint32_t)(byte_off >> scale) & 0x7Fu;
    return (opc << 30) | 0x2C000000u | (((uint32_t)mode & 3u) << 23) |
           (imm7 << 15) | (r5(vt2) << 10) | (r5(rn) << 5) | r5(vt1);
}

uint32_t em_a64_ldr_scaled(uint32_t size_log2, bool is_fp, int rt, int rn, int rm, bool scale) {
    uint32_t size = (is_fp && size_log2 == 4u) ? 0u : (size_log2 & 3u);
    uint32_t opc = (is_fp && size_log2 == 4u) ? 3u : 1u;
    return (size << 30) | (is_fp ? 0x3C206800u : 0x38206800u) |
           (opc << 22) | (r5(rm) << 16) | (scale ? (1u << 12) : 0u) |
           (r5(rn) << 5) | r5(rt);
}

uint32_t em_a64_str_scaled(uint32_t size_log2, bool is_fp, int rt, int rn, int rm, bool scale) {
    uint32_t size = (is_fp && size_log2 == 4u) ? 0u : (size_log2 & 3u);
    uint32_t opc = (is_fp && size_log2 == 4u) ? 2u : 0u;
    return (size << 30) | (is_fp ? 0x3C206800u : 0x38206800u) |
           (opc << 22) | (r5(rm) << 16) | (scale ? (1u << 12) : 0u) |
           (r5(rn) << 5) | r5(rt);
}

uint32_t em_a64_ldr_wb(uint32_t size_log2, bool is_fp, int rt, int rn, int32_t simm9, bool pre) {
    uint32_t size = (is_fp && size_log2 == 4u) ? 0u : (size_log2 & 3u);
    uint32_t opc = (is_fp && size_log2 == 4u) ? 3u : 1u;
    return (size << 30) | (is_fp ? 0x3C000400u : 0x38000400u) |
           (opc << 22) | (((uint32_t)simm9 & 0x1FFu) << 12) |
           (pre ? (1u << 11) : 0u) | (r5(rn) << 5) | r5(rt);
}

uint32_t em_a64_str_wb(uint32_t size_log2, bool is_fp, int rt, int rn, int32_t simm9, bool pre) {
    uint32_t size = (is_fp && size_log2 == 4u) ? 0u : (size_log2 & 3u);
    uint32_t opc = (is_fp && size_log2 == 4u) ? 2u : 0u;
    return (size << 30) | (is_fp ? 0x3C000400u : 0x38000400u) |
           (opc << 22) | (((uint32_t)simm9 & 0x1FFu) << 12) |
           (pre ? (1u << 11) : 0u) | (r5(rn) << 5) | r5(rt);
}

/* ---- Floating-point fused multiply-add (explicit contraction only) ---- */

uint32_t em_a64_fmadd(uint32_t width, int rd, int rn, int rm, int ra, bool allow_contract) {
    if (!allow_contract) return 0u;
    return 0x1F000000u | fp_type_bits(width) | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_fmsub(uint32_t width, int rd, int rn, int rm, int ra, bool allow_contract) {
    if (!allow_contract) return 0u;
    return 0x1F008000u | fp_type_bits(width) | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_fnmadd(uint32_t width, int rd, int rn, int rm, int ra, bool allow_contract) {
    if (!allow_contract) return 0u;
    return 0x1F200000u | fp_type_bits(width) | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

uint32_t em_a64_fnmsub(uint32_t width, int rd, int rn, int rm, int ra, bool allow_contract) {
    if (!allow_contract) return 0u;
    return 0x1F208000u | fp_type_bits(width) | (r5(rm) << 16) | (r5(ra) << 10) | (r5(rn) << 5) | r5(rd);
}

/* ---- Instruction decoders for peephole matching ---- */

static bool is_mul(uint32_t w, bool *is64, uint32_t *rd, uint32_t *rn, uint32_t *rm) {
    if ((w & 0x7FE0FC00u) != 0x1B007C00u) return false;
    *is64 = (w >> 31) != 0u;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *rm = bits(w, 20, 16);
    return true;
}

static bool is_addsub_reg(uint32_t w, bool *is64, bool *sub, bool *setflags,
                          uint32_t *shift, uint32_t *amt,
                          uint32_t *rd, uint32_t *rn, uint32_t *rm) {
    if ((w & 0x1F200000u) != 0x0B000000u) return false;
    uint32_t sh = bits(w, 23, 22);
    if (sh == 3u) return false;
    *is64 = (w >> 31) != 0u;
    *sub = bits(w, 30, 30) != 0u;
    *setflags = bits(w, 29, 29) != 0u;
    *shift = sh;
    *amt = bits(w, 15, 10);
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *rm = bits(w, 20, 16);
    return true;
}

static bool is_log_reg(uint32_t w, bool *is64, uint32_t *opc, bool *neg_rm,
                       uint32_t *shift, uint32_t *amt,
                       uint32_t *rd, uint32_t *rn, uint32_t *rm) {
    if ((w & 0x1F000000u) != 0x0A000000u) return false;
    *is64 = (w >> 31) != 0u;
    *opc = bits(w, 30, 29);
    *shift = bits(w, 23, 22);
    *neg_rm = bits(w, 21, 21) != 0u;
    *amt = bits(w, 15, 10);
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *rm = bits(w, 20, 16);
    return true;
}

static bool is_shift_imm(uint32_t w, bool *is64, EmA64Shift *kind, uint32_t *amt,
                         uint32_t *rd, uint32_t *rn) {
    if ((w & 0x1F800000u) != 0x13000000u) return false;
    bool sf = (w >> 31) != 0u;
    uint32_t opc = bits(w, 30, 29);
    uint32_t n = bits(w, 22, 22);
    if (n != (uint32_t)sf || (opc != 0u && opc != 2u)) return false;
    uint32_t width = sf ? 64u : 32u;
    uint32_t immr = bits(w, 21, 16);
    uint32_t imms = bits(w, 15, 10);
    *is64 = sf;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    if (opc == 2u && imms == width - 1u) {
        *kind = EM_SH_LSR;
        *amt = immr;
        return true;
    }
    if (opc == 0u && imms == width - 1u) {
        *kind = EM_SH_ASR;
        *amt = immr;
        return true;
    }
    if (opc == 2u && imms + 1u == immr) {
        *kind = EM_SH_LSL;
        *amt = width - immr;
        return true;
    }
    return false;
}

static bool is_ubfx_zero(uint32_t w, bool *is64, uint32_t *lsb, uint32_t *width,
                         uint32_t *rd, uint32_t *rn) {
    if ((w & 0x7F800000u) != 0x53000000u) return false;
    bool sf = (w >> 31) != 0u;
    if (bits(w, 22, 22) != (uint32_t)sf) return false;
    uint32_t immr = bits(w, 21, 16);
    uint32_t imms = bits(w, 15, 10);
    if (imms < immr) return false;
    *is64 = sf;
    *lsb = immr;
    *width = imms - immr + 1u;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    return true;
}

static bool is_mvn_reg(uint32_t w, bool *is64, uint32_t *shift, uint32_t *amt,
                       uint32_t *rd, uint32_t *rm) {
    bool sf = false, neg = false;
    uint32_t opc = 0, rn = 0;
    if (!is_log_reg(w, &sf, &opc, &neg, shift, amt, rd, &rn, rm)) return false;
    if (opc != 1u || !neg || rn != 31u) return false;
    *is64 = sf;
    return true;
}

static bool is_mov_reg(uint32_t w, bool *is64, uint32_t *rd, uint32_t *rm) {
    bool sf = false, neg = false;
    uint32_t opc = 0, shift = 0, amt = 0, rn = 0;
    if (!is_log_reg(w, &sf, &opc, &neg, &shift, &amt, rd, &rn, rm)) return false;
    if (opc != 1u || neg || shift != 0u || amt != 0u || rn != 31u) return false;
    *is64 = sf;
    return true;
}

static bool is_fp_mul(uint32_t w, uint32_t *width, uint32_t *rd, uint32_t *rn, uint32_t *rm) {
    if ((w & 0xFF20FC00u) != 0x1E200800u) return false;
    uint32_t ty = bits(w, 23, 22);
    if (ty == 2u) return false;
    *width = ty == 1u ? 64u : ty == 0u ? 32u : 16u;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *rm = bits(w, 20, 16);
    return true;
}

static bool is_fp_addsub(uint32_t w, bool *sub, uint32_t *width,
                         uint32_t *rd, uint32_t *rn, uint32_t *rm) {
    if ((w & 0xFF20EC00u) != 0x1E202800u) return false;
    uint32_t ty = bits(w, 23, 22);
    if (ty == 2u) return false;
    *sub = bits(w, 12, 12) != 0u;
    *width = ty == 1u ? 64u : ty == 0u ? 32u : 16u;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *rm = bits(w, 20, 16);
    return true;
}

static bool is_div(uint32_t w, bool *is64, bool *is_signed,
                   uint32_t *rd, uint32_t *rn, uint32_t *rm) {
    if ((w & 0x7FE0F800u) != 0x1AC00800u) return false;
    *is64 = (w >> 31) != 0u;
    *is_signed = bits(w, 10, 10) != 0u;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *rm = bits(w, 20, 16);
    return true;
}

static bool is_ldst_uimm(uint32_t w, bool *is_fp, bool *is_load, uint32_t *size_log2,
                         uint32_t *rt, uint32_t *rn, int64_t *byte_off) {
    if ((w & 0x3B000000u) != 0x39000000u) return false;
    bool fp = bits(w, 26, 26) != 0u;
    uint32_t size = bits(w, 31, 30);
    uint32_t opc = bits(w, 23, 22);
    if (!fp) {
        if (opc > 1u) return false;
        *size_log2 = size;
        *is_load = opc == 1u;
    } else {
        if (size == 0u && (opc == 2u || opc == 3u)) {
            *size_log2 = 4u;
            *is_load = opc == 3u;
        } else if (opc <= 1u) {
            *size_log2 = size;
            *is_load = opc == 1u;
        } else {
            return false;
        }
    }
    *is_fp = fp;
    *rt = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    *byte_off = (int64_t)bits(w, 21, 10) * (INT64_C(1) << *size_log2);
    return true;
}

static bool is_addsub_imm(uint32_t w, bool *is64, bool *sub, uint32_t *rd, uint32_t *rn, int64_t *imm) {
    if ((w & 0x1F800000u) != 0x11000000u) return false;
    if (bits(w, 29, 29) != 0u || bits(w, 23, 23) != 0u) return false;
    *is64 = (w >> 31) != 0u;
    *sub = bits(w, 30, 30) != 0u;
    *rd = bits(w, 4, 0);
    *rn = bits(w, 9, 5);
    int64_t v = (int64_t)bits(w, 21, 10);
    if (bits(w, 22, 22)) v <<= 12;
    *imm = *sub ? -v : v;
    return true;
}

/* ---- Pairwise & multi-instruction peephole rules ---- */

bool em_peephole_fold_pair(uint32_t prev, uint32_t cur, bool prev_rd_dead,
                           bool allow_fp_contract, uint32_t *out_word,
                           EmPeepholeStats *stats) {
    bool p64 = false, c64 = false;
    uint32_t prd = 0, prn = 0, prm = 0;
    uint32_t crd = 0, crn = 0, crm = 0;

    /* 1. mul + add/sub -> madd / msub / mneg */
    bool csub = false, cset = false;
    uint32_t csh = 0, camt = 0;
    if (prev_rd_dead && is_mul(prev, &p64, &prd, &prn, &prm) &&
        prd != 31u &&
        is_addsub_reg(cur, &c64, &csub, &cset, &csh, &camt, &crd, &crn, &crm) &&
        p64 == c64 && !cset && csh == 0u && camt == 0u) {
        if (!csub && crm == prd && crn != prd) {
            *out_word = em_a64_madd(p64, (int)crd, (int)prn, (int)prm, (int)crn);
            if (stats) stats->madd_folded++;
            return true;
        }
        if (!csub && crn == prd && crm != prd) {
            *out_word = em_a64_madd(p64, (int)crd, (int)prn, (int)prm, (int)crm);
            if (stats) stats->madd_folded++;
            return true;
        }
        if (csub && crm == prd && crn != prd) {
            *out_word = em_a64_msub(p64, (int)crd, (int)prn, (int)prm, (int)crn);
            if (stats) {
                if (crn == 31u) stats->mneg_folded++;
                else stats->msub_folded++;
            }
            return true;
        }
    }

    /* 2. shift imm + add/sub/and/orr/eor -> shifted-register ALU */
    EmA64Shift psh = EM_SH_LSL;
    uint32_t pamt = 0;
    if (prev_rd_dead && is_shift_imm(prev, &p64, &psh, &pamt, &prd, &prn) &&
        prd != 31u && prd != prn) {
        if (is_addsub_reg(cur, &c64, &csub, &cset, &csh, &camt, &crd, &crn, &crm) &&
            p64 == c64 && !cset && csh == 0u && camt == 0u) {
            if (crm == prd && crn != prd) {
                *out_word = em_a64_addsub_shifted(p64, csub, false, (int)crd, (int)crn, (int)prn, psh, pamt);
                if (stats) stats->shifted_alu_folded++;
                return true;
            }
            if (!csub && crn == prd && crm != prd) {
                *out_word = em_a64_addsub_shifted(p64, false, false, (int)crd, (int)crm, (int)prn, psh, pamt);
                if (stats) stats->shifted_alu_folded++;
                return true;
            }
        }
        uint32_t copc = 0;
        bool cneg = false;
        if (is_log_reg(cur, &c64, &copc, &cneg, &csh, &camt, &crd, &crn, &crm) &&
            p64 == c64 && csh == 0u && camt == 0u && copc != 3u) {
            if (crm == prd && crn != prd) {
                *out_word = em_a64_log_shifted(p64, copc, cneg, (int)crd, (int)crn, (int)prn, psh, pamt);
                if (stats) stats->shifted_alu_folded++;
                return true;
            }
            if (!cneg && crn == prd && crm != prd) {
                *out_word = em_a64_log_shifted(p64, copc, false, (int)crd, (int)crm, (int)prn, psh, pamt);
                if (stats) stats->shifted_alu_folded++;
                return true;
            }
        }
    }
    /* Same-register shift (e.g. lsr x9, x19, #30; eor x19, x19, x9) is valid because
     * `prn` is read at the same time as `crn` before `crd` is written. */
    if (prev_rd_dead && is_shift_imm(prev, &p64, &psh, &pamt, &prd, &prn) &&
        prd != 31u && prd == prn) {
        if (is_addsub_reg(cur, &c64, &csub, &cset, &csh, &camt, &crd, &crn, &crm) &&
            p64 == c64 && !cset && csh == 0u && camt == 0u && crm == prd && crn != prd) {
            *out_word = em_a64_addsub_shifted(p64, csub, false, (int)crd, (int)crn, (int)prn, psh, pamt);
            if (stats) stats->shifted_alu_folded++;
            return true;
        }
        uint32_t copc = 0;
        bool cneg = false;
        if (is_log_reg(cur, &c64, &copc, &cneg, &csh, &camt, &crd, &crn, &crm) &&
            p64 == c64 && csh == 0u && camt == 0u && copc != 3u && crm == prd && crn != prd) {
            *out_word = em_a64_log_shifted(p64, copc, cneg, (int)crd, (int)crn, (int)prn, psh, pamt);
            if (stats) stats->shifted_alu_folded++;
            return true;
        }
    }

    /* 2b. shift + shifted-orr complementary pair -> ROR/EXTR (e.g. lsl d0, n, #13; orr d1, d0, n, lsr #51) */
    if (prev_rd_dead && is_shift_imm(prev, &p64, &psh, &pamt, &prd, &prn) &&
        prd != 31u && prd != prn && (psh == EM_SH_LSL || psh == EM_SH_LSR)) {
        uint32_t copc = 0;
        bool cneg = false;
        if (is_log_reg(cur, &c64, &copc, &cneg, &csh, &camt, &crd, &crn, &crm) &&
            p64 == c64 && copc == 1u && !cneg) {
            uint32_t width = p64 ? 64u : 32u;
            if (psh == EM_SH_LSL && csh == EM_SH_LSR &&
                crn == prd && crm == prn && pamt + camt == width) {
                *out_word = em_a64_ror_imm(p64, (int)crd, (int)prn, camt);
                if (stats) stats->ror_extr_folded++;
                return true;
            }
            if (psh == EM_SH_LSR && csh == EM_SH_LSL &&
                crn == prd && crm == prn && pamt + camt == width) {
                *out_word = em_a64_ror_imm(p64, (int)crd, (int)prn, pamt);
                if (stats) stats->ror_extr_folded++;
                return true;
            }
        }
    }

    /* 3. mvn + and/orr/eor -> bic/orn/eon */
    uint32_t psh_raw = 0, pamt_raw = 0;
    if (prev_rd_dead && is_mvn_reg(prev, &p64, &psh_raw, &pamt_raw, &prd, &prm) && prd != 31u) {
        uint32_t copc = 0;
        bool cneg = false;
        if (is_log_reg(cur, &c64, &copc, &cneg, &csh, &camt, &crd, &crn, &crm) &&
            p64 == c64 && !cneg && csh == 0u && camt == 0u && copc <= 2u) {
            if (crm == prd && crn != prd) {
                *out_word = em_a64_log_shifted(p64, copc, true, (int)crd, (int)crn, (int)prm,
                                               (EmA64Shift)psh_raw, pamt_raw);
                if (stats) stats->bic_orn_folded++;
                return true;
            }
            if (crn == prd && crm != prd) {
                *out_word = em_a64_log_shifted(p64, copc, true, (int)crd, (int)crm, (int)prm,
                                               (EmA64Shift)psh_raw, pamt_raw);
                if (stats) stats->bic_orn_folded++;
                return true;
            }
        }
    }

    /* 4. lsr + ubfx #0, #w -> ubfx #lsr, #w (when lsr + w <= width) */
    uint32_t ulsb = 0, uw = 0;
    if (prev_rd_dead && is_shift_imm(prev, &p64, &psh, &pamt, &prd, &prn) &&
        psh == EM_SH_LSR && prd != 31u &&
        is_ubfx_zero(cur, &c64, &ulsb, &uw, &crd, &crn) &&
        p64 == c64 && ulsb == 0u && crn == prd) {
        uint32_t reg_w = p64 ? 64u : 32u;
        if (pamt + uw <= reg_w) {
            *out_word = em_a64_ubfx(p64, (int)crd, (int)prn, pamt, uw);
            if (stats) stats->bfx_bfi_folded++;
            return true;
        }
    }

    /* 4b. lsr + and #(2^w - 1) -> ubfx #lsr, #w (when lsr + w <= width) */
    if (prev_rd_dead && is_shift_imm(prev, &p64, &psh, &pamt, &prd, &prn) &&
        psh == EM_SH_LSR && prd != 31u &&
        (cur & 0x7F800000u) == 0x12000000u &&
        (cur >> 31) == (uint32_t)p64 &&
        bits(cur, 21, 16) == 0u && bits(cur, 9, 5) == prd &&
        bits(cur, 22, 22) == (uint32_t)p64) {
        uint32_t imms = bits(cur, 15, 10);
        uint32_t reg_w = p64 ? 64u : 32u;
        uint32_t width = imms + 1u;
        if (width < reg_w && pamt + width <= reg_w) {
            *out_word = em_a64_ubfx(p64, (int)bits(cur, 4, 0), (int)prn, pamt, width);
            if (stats) stats->bfx_bfi_folded++;
            return true;
        }
    }

    /* 5. bfi combination: ubfx #0,#w -> lsl #k -> orr -> bfi (2-word tail: lsl + orr handled by shifted ALU) */

    /* 6. Explicitly contracted FP multiply-add/sub ONLY */
    if (allow_fp_contract && prev_rd_dead) {
        uint32_t pw = 0, cw = 0;
        bool fsub = false;
        if (is_fp_mul(prev, &pw, &prd, &prn, &prm) &&
            is_fp_addsub(cur, &fsub, &cw, &crd, &crn, &crm) && pw == cw) {
            if (!fsub && crm == prd && crn != prd) {
                *out_word = em_a64_fmadd(pw, (int)crd, (int)prn, (int)prm, (int)crn, true);
                if (stats) stats->fma_contracted++;
                return true;
            }
            if (!fsub && crn == prd && crm != prd) {
                *out_word = em_a64_fmadd(pw, (int)crd, (int)prn, (int)prm, (int)crm, true);
                if (stats) stats->fma_contracted++;
                return true;
            }
            if (fsub && crm == prd && crn != prd) {
                *out_word = em_a64_fmsub(pw, (int)crd, (int)prn, (int)prm, (int)crn, true);
                if (stats) stats->fma_contracted++;
                return true;
            }
            if (fsub && crn == prd && crm != prd) {
                *out_word = em_a64_fnmsub(pw, (int)crd, (int)prn, (int)prm, (int)crm, true);
                if (stats) stats->fma_contracted++;
                return true;
            }
        }
    }

    /* 6b. Bit-exact FNEG fold on an existing explicit FMA instruction:
     *     fmadd <-> fnmadd, fmsub <-> fnmsub (toggling bit 21). */
    if (prev_rd_dead &&
        (prev & 0xFF000000u) == 0x1F000000u && bits(prev, 23, 22) != 2u &&
        (cur & 0xFF3FFC00u) == 0x1E214000u && bits(cur, 23, 22) != 2u &&
        bits(prev, 23, 22) == bits(cur, 23, 22) &&
        bits(prev, 4, 0) == bits(cur, 9, 5)) {
        *out_word = ((prev ^ (1u << 21)) & ~0x1Fu) | bits(cur, 4, 0);
        if (stats) stats->fma_contracted++;
        return true;
    }

    return false;
}

bool em_peephole_fold_ror3(uint32_t w0, uint32_t w1, uint32_t w2,
                           bool temps_dead, uint32_t *out_word) {
    if (!temps_dead) return false;
    bool s0 = false, s1 = false, s2 = false, neg = false;
    EmA64Shift k0 = EM_SH_LSL, k1 = EM_SH_LSL;
    uint32_t a0 = 0, a1 = 0, d0 = 0, n0 = 0, d1 = 0, n1 = 0;
    uint32_t opc = 0, sh2 = 0, a2 = 0, d2 = 0, n2 = 0, m2 = 0;
    if (!is_shift_imm(w0, &s0, &k0, &a0, &d0, &n0) ||
        !is_shift_imm(w1, &s1, &k1, &a1, &d1, &n1) ||
        !is_log_reg(w2, &s2, &opc, &neg, &sh2, &a2, &d2, &n2, &m2))
        return false;
    if (s0 != s1 || s1 != s2 || opc != 1u || neg || sh2 != 0u || a2 != 0u) return false;
    if (n0 != n1 || d0 == 31u || d1 == 31u || d0 == d1 || d0 == n0) return false;
    if (!((n2 == d0 && m2 == d1) || (n2 == d1 && m2 == d0))) return false;
    uint32_t width = s0 ? 64u : 32u;
    if (a0 + a1 != width) return false;
    if (k0 == EM_SH_LSL && k1 == EM_SH_LSR) {
        *out_word = em_a64_ror_imm(s0, (int)d2, (int)n0, a1);
        return true;
    }
    if (k0 == EM_SH_LSR && k1 == EM_SH_LSL) {
        *out_word = em_a64_ror_imm(s0, (int)d2, (int)n0, a0);
        return true;
    }
    return false;
}

bool em_peephole_fold_divrem(uint32_t w_div, uint32_t w_mul, uint32_t w_sub,
                             bool mul_rd_dead, uint32_t *out_msub) {
    if (!mul_rd_dead) return false;
    bool d64 = false, dsgn = false, m64 = false, s64 = false, ssub = false, sset = false;
    uint32_t drd = 0, drn = 0, drm = 0;
    uint32_t mrd = 0, mrn = 0, mrm = 0;
    uint32_t ssh = 0, samt = 0, srd = 0, srn = 0, srm = 0;
    if (!is_div(w_div, &d64, &dsgn, &drd, &drn, &drm) ||
        !is_mul(w_mul, &m64, &mrd, &mrn, &mrm) ||
        !is_addsub_reg(w_sub, &s64, &ssub, &sset, &ssh, &samt, &srd, &srn, &srm))
        return false;
    if (d64 != m64 || m64 != s64 || !ssub || sset || ssh != 0u || samt != 0u) return false;
    if (srm != mrd || srn != drn) return false;
    if (!((mrn == drd && mrm == drm) || (mrn == drm && mrm == drd))) return false;
    *out_msub = em_a64_msub(d64, (int)srd, (int)drd, (int)drm, (int)drn);
    return true;
}

bool em_peephole_fold_ldst_pair(uint32_t first, uint32_t second, uint32_t *out_word) {
    bool fp1 = false, fp2 = false, ld1 = false, ld2 = false;
    uint32_t sz1 = 0, sz2 = 0, rt1 = 0, rt2 = 0, rn1 = 0, rn2 = 0;
    int64_t off1 = 0, off2 = 0;
    if (!is_ldst_uimm(first, &fp1, &ld1, &sz1, &rt1, &rn1, &off1) ||
        !is_ldst_uimm(second, &fp2, &ld2, &sz2, &rt2, &rn2, &off2))
        return false;
    if (fp1 != fp2 || ld1 != ld2 || sz1 != sz2 || rn1 != rn2) return false;
    if (!fp1 && (sz1 != 2u && sz1 != 3u)) return false;
    if (fp1 && (sz1 != 2u && sz1 != 3u && sz1 != 4u)) return false;
    int64_t elem = INT64_C(1) << sz1;
    /* Require consecutive offsets; for GPR loads also disallow overlapping rt1==rt2 or rt==rn1. */
    if (ld1 && (rt1 == rt2 || (!fp1 && (rt1 == rn1 || rt2 == rn1)))) return false;
    if (off2 == off1 + elem && em_a64_pair_off_ok(sz1, off1)) {
        if (!fp1) {
            *out_word = ld1 ? em_a64_ldp_gpr(sz1 == 3u, (int)rt1, (int)rt2, (int)rn1, (int32_t)off1, EM_ADDR_OFFSET)
                            : em_a64_stp_gpr(sz1 == 3u, (int)rt1, (int)rt2, (int)rn1, (int32_t)off1, EM_ADDR_OFFSET);
        } else {
            uint32_t w = (uint32_t)elem * 8u;
            *out_word = ld1 ? em_a64_ldp_fp(w, (int)rt1, (int)rt2, (int)rn1, (int32_t)off1, EM_ADDR_OFFSET)
                            : em_a64_stp_fp(w, (int)rt1, (int)rt2, (int)rn1, (int32_t)off1, EM_ADDR_OFFSET);
        }
        return true;
    }
    if (off1 == off2 + elem && em_a64_pair_off_ok(sz1, off2)) {
        if (!fp1) {
            *out_word = ld1 ? em_a64_ldp_gpr(sz1 == 3u, (int)rt2, (int)rt1, (int)rn1, (int32_t)off2, EM_ADDR_OFFSET)
                            : em_a64_stp_gpr(sz1 == 3u, (int)rt2, (int)rt1, (int)rn1, (int32_t)off2, EM_ADDR_OFFSET);
        } else {
            uint32_t w = (uint32_t)elem * 8u;
            *out_word = ld1 ? em_a64_ldp_fp(w, (int)rt2, (int)rt1, (int)rn1, (int32_t)off2, EM_ADDR_OFFSET)
                            : em_a64_stp_fp(w, (int)rt2, (int)rt1, (int)rn1, (int32_t)off2, EM_ADDR_OFFSET);
        }
        return true;
    }
    return false;
}

bool em_peephole_fold_scaled_addr(uint32_t addr_op, uint32_t ldst, bool addr_rd_dead,
                                  uint32_t *out_word) {
    if (!addr_rd_dead) return false;
    bool a64 = false, asub = false, aset = false;
    uint32_t ash = 0, aamt = 0, ard = 0, arn = 0, arm = 0;
    if (!is_addsub_reg(addr_op, &a64, &asub, &aset, &ash, &aamt, &ard, &arn, &arm))
        return false;
    if (!a64 || asub || aset || ard == 31u || arn == 31u || arm == 31u || (ash != EM_SH_LSL)) return false;

    bool fp = false, is_load = false;
    uint32_t sz = 0, rt = 0, rn = 0;
    int64_t off = 0;
    if (!is_ldst_uimm(ldst, &fp, &is_load, &sz, &rt, &rn, &off)) return false;
    if (rn != ard || off != 0) return false;
    if (!is_load && !fp && rt == ard) return false;
    if (aamt != 0u && aamt != sz) return false;
    bool scale = (aamt == sz && sz != 0u);
    *out_word = is_load ? em_a64_ldr_scaled(sz, fp, (int)rt, (int)arn, (int)arm, scale)
                        : em_a64_str_scaled(sz, fp, (int)rt, (int)arn, (int)arm, scale);
    return true;
}

bool em_peephole_fold_post_index(uint32_t ldst, uint32_t add_imm, uint32_t *out_word) {
    bool fp = false, is_load = false, a64 = false, sub = false;
    uint32_t sz = 0, rt = 0, rn = 0, ard = 0, arn = 0;
    int64_t off = 0, imm = 0;
    if (!is_ldst_uimm(ldst, &fp, &is_load, &sz, &rt, &rn, &off) ||
        !is_addsub_imm(add_imm, &a64, &sub, &ard, &arn, &imm))
        return false;
    if (!a64 || off != 0 || rn == 31u || rn == 29u || ard != rn || arn != rn) return false;
    if (!fp && rt == rn) return false; /* unpredictable writeback collision */
    if (!em_a64_simm9_ok(imm) || imm == 0) return false;
    *out_word = is_load ? em_a64_ldr_wb(sz, fp, (int)rt, (int)rn, (int32_t)imm, false)
                        : em_a64_str_wb(sz, fp, (int)rt, (int)rn, (int32_t)imm, false);
    return true;
}

bool em_peephole_fold_pre_index(uint32_t add_imm, uint32_t ldst, uint32_t *out_word) {
    bool fp = false, is_load = false, a64 = false, sub = false;
    uint32_t sz = 0, rt = 0, rn = 0, ard = 0, arn = 0;
    int64_t off = 0, imm = 0;
    if (!is_addsub_imm(add_imm, &a64, &sub, &ard, &arn, &imm) ||
        !is_ldst_uimm(ldst, &fp, &is_load, &sz, &rt, &rn, &off))
        return false;
    if (!a64 || off != 0 || rn == 31u || rn == 29u || ard != rn || arn != rn) return false;
    if (!fp && rt == rn) return false;
    if (!em_a64_simm9_ok(imm) || imm == 0) return false;
    *out_word = is_load ? em_a64_ldr_wb(sz, fp, (int)rt, (int)rn, (int32_t)imm, true)
                        : em_a64_str_wb(sz, fp, (int)rt, (int)rn, (int32_t)imm, true);
    return true;
}

static bool is_protected(const uint8_t *mask, size_t idx) {
    return mask && mask[idx] != 0u;
}

size_t em_peephole_combine_buf(uint32_t *words, size_t count,
                               const uint8_t *protected_mask,
                               bool allow_fp_contract,
                               EmPeepholeStats *stats) {
    if (!words || count == 0u) return 0u;
    size_t out = 0u;
    size_t i = 0u;
    bool prev_foldable = false;
    while (i < count) {
        uint32_t w = words[i];
        bool cur_prot = is_protected(protected_mask, i);

        /* Drop redundant self-move: mov xD, xD (only 64-bit; 32-bit mov wD, wD zero-extends!). */
        bool m64 = false;
        uint32_t mrd = 0, mrm = 0;
        if (!cur_prot && is_mov_reg(w, &m64, &mrd, &mrm) && m64 && mrd == mrm) {
            if (stats) stats->redundant_mov_removed++;
            prev_foldable = false;
            i++;
            continue;
        }

        /* 2-word folding where prev_rd == cur_rd (always dead after cur!) */
        if (out > 0u && prev_foldable && !cur_prot) {
            uint32_t prev = words[out - 1u];
            uint32_t prd = bits(prev, 4, 0);
            uint32_t crd = bits(w, 4, 0);
            uint32_t folded = 0u;

            if (prd == crd && prd != 31u &&
                em_peephole_fold_pair(prev, w, true, allow_fp_contract, &folded, stats)) {
                words[out - 1u] = folded;
                i++;
                continue;
            }
            bool lfp = false, lload = false;
            uint32_t lsz = 0, lrt = 0, lrn = 0;
            int64_t loff = 0;
            if (prd != 31u && is_ldst_uimm(w, &lfp, &lload, &lsz, &lrt, &lrn, &loff) &&
                !lfp && lload && lrt == prd &&
                em_peephole_fold_scaled_addr(prev, w, true, &folded)) {
                words[out - 1u] = folded;
                if (stats) stats->addr_mode_folded++;
                prev_foldable = false;
                i++;
                continue;
            }
            if (em_peephole_fold_ldst_pair(prev, w, &folded)) {
                words[out - 1u] = folded;
                if (stats) stats->pair_ldp_stp_folded++;
                prev_foldable = false;
                i++;
                continue;
            }
            if (em_peephole_fold_post_index(prev, w, &folded)) {
                words[out - 1u] = folded;
                if (stats) stats->addr_mode_folded++;
                prev_foldable = false;
                i++;
                continue;
            }
            if (em_peephole_fold_pre_index(prev, w, &folded)) {
                words[out - 1u] = folded;
                if (stats) stats->addr_mode_folded++;
                prev_foldable = false;
                i++;
                continue;
            }
        }

        words[out++] = w;
        prev_foldable = !cur_prot;
        i++;
    }
    return out;
}
