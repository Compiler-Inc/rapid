/*
 * em_sched.c: post-emission ARM64 peephole, branch fusion, if-conversion,
 * hot/cold block placement, loop-header alignment, and latency-aware
 * basic-block list scheduler.
 *
 * Operates strictly on the emitted ARM64 instruction words of a completed
 * synchronous function body inside em_patch_branches(), before final branch
 * displacement patching. Every transformation preserves exact observable
 * semantics, frame/ABI invariants, NZCV liveness, memory aliasing, trap
 * order, Mach-O relocations, and jump-table integrity.
 */
#include "em_sched.h"
#include "em_peephole.h"
#include "abi_internal.h"

#include <limits.h>
#include <string.h>

#define NOP_WORD 0xd503201fu
#define RET_WORD 0xd65f03c0u
#define BRK_MASK 0xffe0001fu
#define BRK_VAL  0xd4200000u

/* ---- Bitfield / encoding helpers ---- */

static inline uint32_t bits(uint32_t w, unsigned hi, unsigned lo) {
    return (w >> lo) & ((1u << (hi - lo + 1u)) - 1u);
}

static inline bool is_b(uint32_t w) { return (w & 0xfc000000u) == 0x14000000u; }
static inline bool is_bl(uint32_t w) { return (w & 0xfc000000u) == 0x94000000u; }
static inline bool is_bcond(uint32_t w) { return (w & 0xff000010u) == 0x54000000u; }
static inline bool is_cb(uint32_t w) { return (w & 0x7e000000u) == 0x34000000u; }
static inline bool is_tb(uint32_t w) { return (w & 0x7e000000u) == 0x36000000u; }
static inline bool is_br(uint32_t w) { return (w & 0xfffffc1fu) == 0xd61f0000u; }
static inline bool is_ret(uint32_t w) { return w == RET_WORD; }
static inline bool is_brk(uint32_t w) { return (w & BRK_MASK) == BRK_VAL; }
static inline bool is_nop(uint32_t w) { return w == NOP_WORD; }
static inline bool is_adr(uint32_t w) { return (w & 0x9f000000u) == 0x10000000u; }
static inline bool is_adrp(uint32_t w) { return (w & 0x9f000000u) == 0x90000000u; }

static inline int64_t adr_offset(uint32_t w) {
    uint32_t imm = (bits(w, 23, 5) << 2) | bits(w, 30, 29);
    return (int64_t)((int32_t)(imm << 11) >> 11);
}

static inline bool is_cond_branch(uint32_t w) {
    return is_bcond(w) || is_cb(w) || is_tb(w);
}

static inline bool is_any_branch_or_term(uint32_t w) {
    return is_b(w) || is_bl(w) || is_cond_branch(w) || is_br(w) || is_ret(w) || is_brk(w);
}

static inline uint32_t encode_bcond(uint32_t cond) {
    return 0x54000000u | (cond & 0xfu);
}

static inline uint32_t encode_cb(bool is64, bool nz, uint32_t rt) {
    return (is64 ? 0xb4000000u : 0x34000000u) | (nz ? 0x01000000u : 0u) | (rt & 0x1fu);
}

static inline uint32_t encode_tb(uint32_t bit, bool nz, uint32_t rt) {
    return (nz ? 0x37000000u : 0x36000000u) | ((bit & 32u) << 26) | ((bit & 31u) << 19) | (rt & 0x1fu);
}

static inline uint32_t encode_csel(bool is64, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t cond) {
    return (is64 ? 0x9a800000u : 0x1a800000u) | ((rm & 31u) << 16) | ((cond & 15u) << 12) |
           ((rn & 31u) << 5) | (rd & 31u);
}

static inline uint32_t encode_csinc(bool is64, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t cond) {
    return (is64 ? 0x9a800400u : 0x1a800400u) | ((rm & 31u) << 16) | ((cond & 15u) << 12) |
           ((rn & 31u) << 5) | (rd & 31u);
}

static inline uint32_t encode_csinv(bool is64, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t cond) {
    return (is64 ? 0xda800000u : 0x5a800000u) | ((rm & 31u) << 16) | ((cond & 15u) << 12) |
           ((rn & 31u) << 5) | (rd & 31u);
}

static inline uint32_t encode_csneg(bool is64, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t cond) {
    return (is64 ? 0xda800400u : 0x5a800400u) | ((rm & 31u) << 16) | ((cond & 15u) << 12) |
           ((rn & 31u) << 5) | (rd & 31u);
}

static inline uint32_t encode_ccmp_imm(bool is64, uint32_t rn, uint32_t imm5, uint32_t nzcv, uint32_t cond) {
    return (is64 ? 0xfa400800u : 0x7a400800u) | ((imm5 & 31u) << 16) | ((cond & 15u) << 12) |
           ((rn & 31u) << 5) | (nzcv & 15u);
}

static inline uint32_t encode_ccmp_reg(bool is64, uint32_t rn, uint32_t rm, uint32_t nzcv, uint32_t cond) {
    return (is64 ? 0xfa400000u : 0x7a400000u) | ((rm & 31u) << 16) | ((cond & 15u) << 12) |
           ((rn & 31u) << 5) | (nzcv & 15u);
}

/* NZCV value that makes condition `cond` evaluate FALSE (N=8, Z=4, C=2, V=1). */
static const uint8_t k_nzcv_fail[14] = {
    0, /* EQ: Z==1 -> Z=0 */
    4, /* NE: Z==0 -> Z=1 */
    0, /* CS: C==1 -> C=0 */
    2, /* CC: C==0 -> C=1 */
    0, /* MI: N==1 -> N=0 */
    8, /* PL: N==0 -> N=1 */
    0, /* VS: V==1 -> V=0 */
    1, /* VC: V==0 -> V=1 */
    0, /* HI: C==1 && Z==0 -> C=0,Z=0 */
    2, /* LS: !(C==1 && Z==0) -> C=1,Z=0 */
    1, /* GE: N==V -> N=0,V=1 */
    0, /* LT: N!=V -> N=0,V=0 */
    4, /* GT: Z==0 && N==V -> Z=1,N=0,V=0 */
    0, /* LE: !(Z==0 && N==V) -> Z=0,N=0,V=0 */
};

static inline bool is_cset(uint32_t w, uint32_t *rd_out, uint32_t *cond_out) {
    /* csinc rd, wzr/xzr, wzr/xzr, inv_cond */
    if ((w & 0x7fff0fe0u) != 0x1a9f07e0u) return false;
    uint32_t cond = bits(w, 15, 12);
    if (cond >= 14u) return false;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (cond_out) *cond_out = cond ^ 1u;
    return true;
}

static inline bool is_ubfx_bit0_1(uint32_t w, uint32_t *rd_out, uint32_t *rn_out) {
    /* ubfm rd, rn, #0, #0 (with sf=1,N=1: 0xd3400000 or sf=0,N=0: 0x53000000) */
    if ((w & 0x7fbffc00u) != 0x53000000u) return false;
    if (bits(w, 31, 31) != bits(w, 22, 22)) return false;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (rn_out) *rn_out = bits(w, 9, 5);
    return true;
}

static inline bool is_uxtb(uint32_t w, uint32_t *rd_out, uint32_t *rn_out) {
    /* ubfm rd, rn, #0, #7 (with sf=1,N=1: 0xd3401c00 or sf=0,N=0: 0x53001c00) */
    if ((w & 0x7fbffc00u) != 0x53001c00u) return false;
    if (bits(w, 31, 31) != bits(w, 22, 22)) return false;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (rn_out) *rn_out = bits(w, 9, 5);
    return true;
}

static inline bool is_mov_reg(uint32_t w, bool *is64_out, uint32_t *rd_out, uint32_t *rm_out) {
    /* orr rd, wzr/xzr, rm (shift=0, imm6=0) */
    if ((w & 0x7fe0ffe0u) == 0x2a0003e0u) {
        if (is64_out) *is64_out = bits(w, 31, 31) != 0;
        if (rd_out) *rd_out = bits(w, 4, 0);
        if (rm_out) *rm_out = bits(w, 20, 16);
        return true;
    }
    return false;
}

static inline bool is_movz_imm16(uint32_t w, bool *is64_out, uint32_t *rd_out, uint32_t *imm_out) {
    /* movz rd, #imm16, lsl #0 */
    if ((w & 0x7fe00000u) == 0x52800000u) {
        if (is64_out) *is64_out = bits(w, 31, 31) != 0;
        if (rd_out) *rd_out = bits(w, 4, 0);
        if (imm_out) *imm_out = bits(w, 20, 5);
        return true;
    }
    return false;
}

static inline bool is_movz_any(uint32_t w, bool *is64_out, uint32_t *rd_out,
                               uint32_t *hw_out, uint32_t *imm_out) {
    if ((w & 0x7f800000u) != 0x52800000u) return false;
    bool sf = bits(w, 31, 31) != 0;
    uint32_t hw = bits(w, 22, 21);
    if (!sf && hw >= 2u) return false;
    if (is64_out) *is64_out = sf;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (hw_out) *hw_out = hw;
    if (imm_out) *imm_out = bits(w, 20, 5);
    return true;
}

static inline bool is_movn_any(uint32_t w, bool *is64_out, uint32_t *rd_out,
                               uint32_t *hw_out, uint32_t *imm_out) {
    if ((w & 0x7f800000u) != 0x12800000u) return false;
    bool sf = bits(w, 31, 31) != 0;
    uint32_t hw = bits(w, 22, 21);
    if (!sf && hw >= 2u) return false;
    if (is64_out) *is64_out = sf;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (hw_out) *hw_out = hw;
    if (imm_out) *imm_out = bits(w, 20, 5);
    return true;
}

static inline bool is_movk_any(uint32_t w, bool *is64_out, uint32_t *rd_out,
                               uint32_t *hw_out, uint32_t *imm_out) {
    if ((w & 0x7f800000u) != 0x72800000u) return false;
    bool sf = bits(w, 31, 31) != 0;
    uint32_t hw = bits(w, 22, 21);
    if (!sf && hw >= 2u) return false;
    if (is64_out) *is64_out = sf;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (hw_out) *hw_out = hw;
    if (imm_out) *imm_out = bits(w, 20, 5);
    return true;
}

/* Decode ARM64 logical bitmask immediate (N, immr, imms). */
static inline bool decode_log_imm_val(bool is64, uint32_t n, uint32_t immr, uint32_t imms,
                                      uint64_t *out) {
    uint32_t width = is64 ? 64u : 32u;
    if (!is64 && n != 0u) return false;
    uint32_t v = (n << 6) | ((~imms) & 0x3fu);
    if (v == 0u) return false;
    uint32_t len = 31u - (uint32_t)__builtin_clz(v);
    if (len < 1u) return false;
    uint32_t esize = 1u << len;
    if (esize > width) return false;
    uint32_t levels = esize - 1u;
    uint32_t s = imms & levels;
    uint32_t r = immr & levels;
    if (s == levels) return false;
    uint64_t welem = (s + 1u == 64u) ? ~UINT64_C(0) : ((UINT64_C(1) << (s + 1u)) - 1u);
    if (r != 0u) {
        uint64_t emask = (esize == 64u) ? ~UINT64_C(0) : ((UINT64_C(1) << esize) - 1u);
        welem = ((welem >> r) | (welem << (esize - r))) & emask;
    }
    uint64_t res = 0u;
    for (uint32_t sh = 0u; sh < width; sh += esize) res |= (welem << sh);
    if (!is64) res &= 0xffffffffULL;
    *out = res;
    return true;
}

/* Update constant-GPR table for movz/movn/movk and orr rd, xzr/wzr, #log_imm.
 * Returns true if w was handled. */
static inline bool track_mov_const(uint32_t w, bool cvalid[32], uint64_t cval[32]) {
    bool sf = false;
    uint32_t rd = 0, hw = 0, imm = 0;
    if (is_movz_any(w, &sf, &rd, &hw, &imm)) {
        if (rd < 31u) {
            cval[rd] = (uint64_t)imm << (hw * 16u);
            cvalid[rd] = true;
        }
        return true;
    }
    if (is_movn_any(w, &sf, &rd, &hw, &imm)) {
        if (rd < 31u) {
            uint64_t v = ~((uint64_t)imm << (hw * 16u));
            if (!sf) v &= 0xffffffffULL;
            cval[rd] = v;
            cvalid[rd] = true;
        }
        return true;
    }
    if (is_movk_any(w, &sf, &rd, &hw, &imm)) {
        if (rd < 31u && cvalid[rd]) {
            uint32_t sh = hw * 16u;
            uint64_t v = (cval[rd] & ~(UINT64_C(0xffff) << sh)) | ((uint64_t)imm << sh);
            if (!sf) v &= 0xffffffffULL;
            cval[rd] = v;
        } else if (rd < 31u) {
            cvalid[rd] = false;
        }
        return true;
    }
    /* orr rd, xzr/wzr, #log_imm (canonical mov rd, #bitmask) */
    if ((w & 0x7f8003e0u) == 0x320003e0u) {
        bool is64 = bits(w, 31, 31) != 0;
        uint32_t ord = bits(w, 4, 0);
        uint64_t v = 0u;
        if (ord < 31u &&
            decode_log_imm_val(is64, bits(w, 22, 22), bits(w, 21, 16), bits(w, 15, 10), &v)) {
            cval[ord] = v;
            cvalid[ord] = true;
            return true;
        }
    }
    return false;
}

static inline bool is_add_imm1(uint32_t w, bool *is64_out, uint32_t *rd_out, uint32_t *rn_out) {
    /* add rd, rn, #1 (S=0, sh=0, imm12=1, not sp) */
    if ((w & 0x7ffffc00u) == 0x11000400u) {
        uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
        if (rd == 31u || rn == 31u) return false;
        if (is64_out) *is64_out = bits(w, 31, 31) != 0;
        if (rd_out) *rd_out = rd;
        if (rn_out) *rn_out = rn;
        return true;
    }
    return false;
}

static inline bool is_neg_reg(uint32_t w, bool *is64_out, uint32_t *rd_out, uint32_t *rm_out) {
    /* sub rd, xzr/wzr, rm (S=0, shift=0, imm6=0) */
    if ((w & 0x7fe0ffe0u) == 0x4b0003e0u) {
        if (is64_out) *is64_out = bits(w, 31, 31) != 0;
        if (rd_out) *rd_out = bits(w, 4, 0);
        if (rm_out) *rm_out = bits(w, 20, 16);
        return true;
    }
    return false;
}

static inline bool is_mvn_reg(uint32_t w, bool *is64_out, uint32_t *rd_out, uint32_t *rm_out) {
    /* orn rd, xzr/wzr, rm (shift=0, imm6=0) */
    if ((w & 0x7fe0ffe0u) == 0x2a2003e0u) {
        if (is64_out) *is64_out = bits(w, 31, 31) != 0;
        if (rd_out) *rd_out = bits(w, 4, 0);
        if (rm_out) *rm_out = bits(w, 20, 16);
        return true;
    }
    return false;
}

static inline bool is_cmp_imm0(uint32_t w, bool *is64_out, uint32_t *rn_out) {
    /* subs wzr/xzr, rn, #0 (sh=0, imm12=0) */
    if ((w & 0x7ffffc1fu) == 0x7100001fu) {
        uint32_t rn = bits(w, 9, 5);
        if (rn == 31u) return false;
        if (is64_out) *is64_out = bits(w, 31, 31) != 0;
        if (rn_out) *rn_out = rn;
        return true;
    }
    return false;
}

/* Decode logical immediate bitmask for AND/ORR/EOR/ANDS. */
static bool decode_log_imm(uint32_t n, uint32_t imms, uint32_t immr, int w, uint64_t *out) {
    uint32_t top = (n << 6) | (~imms & 63u);
    if (!top) return false;
    int len = 31 - __builtin_clz(top);
    if (len < 1) return false;
    int size = 1 << len;
    if (size > w) return false;
    uint32_t s = imms & (uint32_t)(size - 1);
    uint32_t r = immr & (uint32_t)(size - 1);
    if (s == (uint32_t)size - 1) return false;
    uint64_t welem = (UINT64_C(1) << (s + 1)) - 1;
    uint64_t mask = size == 64 ? ~UINT64_C(0) : (UINT64_C(1) << size) - 1;
    if (r) welem = ((welem >> r) | (welem << ((uint32_t)size - r))) & mask;
    uint64_t v = 0;
    for (int i = 0; i < w; i += size) v |= welem << i;
    *out = v;
    return true;
}

static inline bool is_and_single_bit(uint32_t w, uint32_t *rd_out, uint32_t *rn_out, uint32_t *bit_out) {
    if ((w & 0x7f800000u) != 0x12000000u) return false;
    bool sf = bits(w, 31, 31) != 0;
    if (!sf && bits(w, 22, 22)) return false;
    uint64_t mask = 0;
    if (!decode_log_imm(bits(w, 22, 22), bits(w, 15, 10), bits(w, 21, 16), sf ? 64 : 32, &mask))
        return false;
    if (mask == 0 || (mask & (mask - 1u)) != 0) return false;
    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
    if (rd == 31u || rn == 31u) return false;
    if (rd_out) *rd_out = rd;
    if (rn_out) *rn_out = rn;
    if (bit_out) *bit_out = (uint32_t)__builtin_ctzll(mask);
    return true;
}

/* Decode `cmp rn, #imm5` (unsigned 0..31) or `cmp rn, rm` (no shift) for ccmp folding. */
static bool is_cmp_for_ccmp(uint32_t w, bool *is64_out, uint32_t *rn_out,
                            bool *is_imm_out, uint32_t *op2_out) {
    bool sf = bits(w, 31, 31) != 0;
    if ((w & 0x7f80001fu) == 0x7100001fu) {
        /* subs wzr/xzr, rn, #imm12[, lsl #12] */
        if (bits(w, 22, 22)) return false;
        uint32_t rn = bits(w, 9, 5);
        uint32_t imm = bits(w, 21, 10);
        if (rn == 31u || imm > 31u) return false;
        *is64_out = sf; *rn_out = rn; *is_imm_out = true; *op2_out = imm;
        return true;
    }
    if ((w & 0x7fe0fc1fu) == 0x6b00001fu) {
        /* subs wzr/xzr, rn, rm (shift=0, imm6=0) */
        uint32_t rn = bits(w, 9, 5), rm = bits(w, 20, 16);
        if (rn == 31u || rm == 31u) return false;
        *is64_out = sf; *rn_out = rn; *is_imm_out = false; *op2_out = rm;
        return true;
    }
    return false;
}

/* ---- Conservative ARM64 instruction descriptor for scheduling & liveness ---- */

typedef struct InsnDesc {
    uint64_t gpr_read;   /* bits 0..30 = x0..x30 */
    uint64_t gpr_write;  /* bits 0..30 = x0..x30 */
    uint32_t fpr_read;   /* bits 0..31 = v0..v31 */
    uint32_t fpr_write;  /* bits 0..31 = v0..v31 */
    bool reads_nzcv;
    bool writes_nzcv;
    bool writes_sp;
    bool reads_sp;
    bool mem_load;
    bool mem_store;
    bool mem_known;      /* true if frame-offset interval [mem_off, mem_off+mem_size) is exact */
    bool mem_base_sp;    /* true if mem_off is relative to sp, false if relative to x29 */
    int64_t mem_off;
    uint32_t mem_size;
    bool barrier;        /* control flow, call, atomic, system, or unknown encoding */
    bool may_trap;       /* div/brk/load from unknown pointer */
    uint8_t latency;     /* cycles until result is ready */
} InsnDesc;

static inline void r_gpr(InsnDesc *d, uint32_t r) {
    if (r < 31u) d->gpr_read |= UINT64_C(1) << r;
}
static inline void w_gpr(InsnDesc *d, uint32_t r) {
    if (r < 31u) d->gpr_write |= UINT64_C(1) << r;
}
static inline void r_fpr(InsnDesc *d, uint32_t r) {
    if (r < 32u) d->fpr_read |= UINT32_C(1) << r;
}
static inline void w_fpr(InsnDesc *d, uint32_t r) {
    if (r < 32u) d->fpr_write |= UINT32_C(1) << r;
}

static InsnDesc describe_insn(uint32_t w, bool dynamic_sp) {
    InsnDesc d = {.latency = 1};
    if (is_nop(w)) return d;

    /* Branches, calls, traps, ret, adr -> hard barriers */
    if (is_any_branch_or_term(w) || is_adr(w)) {
        d.barrier = true;
        if (is_bcond(w)) d.reads_nzcv = true;
        else if (is_cb(w) || is_tb(w)) r_gpr(&d, bits(w, 4, 0));
        else if (is_br(w)) r_gpr(&d, bits(w, 9, 5));
        else if (is_brk(w)) d.may_trap = true;
        return d;
    }

    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16), ra = bits(w, 14, 10);

    /* Add/sub immediate */
    if ((w & 0x1f800000u) == 0x11000000u) {
        bool set = bits(w, 29, 29) != 0;
        if (rn == 31u) d.reads_sp = true;
        else r_gpr(&d, rn);
        if (set) d.writes_nzcv = true;
        if (!set && rd == 31u) { d.writes_sp = true; d.barrier = true; }
        else w_gpr(&d, rd);
        if (rd == 29u && !set) d.barrier = true;
        return d;
    }

    /* Add/sub shifted or extended register */
    if ((w & 0x1f200000u) == 0x0b000000u || (w & 0x1fe00000u) == 0x0b200000u) {
        bool set = bits(w, 29, 29) != 0;
        bool ext = bits(w, 21, 21) != 0;
        if (ext && rn == 31u) d.reads_sp = true;
        else r_gpr(&d, rn);
        r_gpr(&d, rm);
        if (set) d.writes_nzcv = true;
        if (ext && !set && rd == 31u) { d.writes_sp = true; d.barrier = true; }
        else w_gpr(&d, rd);
        if (rd == 29u && !set) d.barrier = true;
        return d;
    }

    /* ADC/ADCS/SBC/SBCS */
    if ((w & 0x1fe0fc00u) == 0x1a000000u) {
        d.reads_nzcv = true;
        if (bits(w, 29, 29)) d.writes_nzcv = true;
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        return d;
    }

    /* Logical shifted register */
    if ((w & 0x1f000000u) == 0x0a000000u) {
        if (bits(w, 30, 29) == 3u) d.writes_nzcv = true;
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        if (rd == 29u && bits(w, 30, 29) != 3u) d.barrier = true;
        return d;
    }

    /* Logical immediate */
    if ((w & 0x1f800000u) == 0x12000000u) {
        if (bits(w, 30, 29) == 3u) d.writes_nzcv = true;
        r_gpr(&d, rn);
        if (bits(w, 30, 29) != 3u && rd == 31u) { d.writes_sp = true; d.barrier = true; }
        else w_gpr(&d, rd);
        if (rd == 29u && bits(w, 30, 29) != 3u) d.barrier = true;
        return d;
    }

    /* MOVN/MOVZ/MOVK */
    if ((w & 0x1f800000u) == 0x12800000u) {
        if (bits(w, 30, 29) == 3u) r_gpr(&d, rd); /* movk reads old rd */
        w_gpr(&d, rd);
        if (rd == 29u) d.barrier = true;
        return d;
    }

    /* SBFM/BFM/UBFM */
    if ((w & 0x1f800000u) == 0x13000000u) {
        if (bits(w, 30, 29) == 1u) r_gpr(&d, rd); /* bfm reads old rd */
        r_gpr(&d, rn); w_gpr(&d, rd);
        if (rd == 29u) d.barrier = true;
        return d;
    }

    /* EXTR */
    if ((w & 0x7fa00000u) == 0x13800000u) {
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        return d;
    }

    /* MADD/MSUB/SMADDL/UMADDL/SMSUBL/UMSUBL */
    if ((w & 0x7fe00000u) == 0x1b000000u || (w & 0xff600000u) == 0x9b200000u) {
        r_gpr(&d, rn); r_gpr(&d, rm); r_gpr(&d, ra); w_gpr(&d, rd);
        d.latency = 3;
        return d;
    }

    /* SMULH/UMULH */
    if ((w & 0xff60fc00u) == 0x9b407c00u) {
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        d.latency = 4;
        return d;
    }

    /* SDIV/UDIV */
    if ((w & 0x7fe0f800u) == 0x1ac00800u) {
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        d.latency = 12;
        return d;
    }

    /* Variable shifts */
    if ((w & 0x7fe0f000u) == 0x1ac02000u) {
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        return d;
    }

    /* CSEL/CSINC/CSINV/CSNEG */
    if ((w & 0x3fe00800u) == 0x1a800000u) {
        d.reads_nzcv = true;
        r_gpr(&d, rn); r_gpr(&d, rm); w_gpr(&d, rd);
        return d;
    }

    /* CCMP/CCMN */
    if ((w & 0x3fe00410u) == 0x3a400000u) {
        d.reads_nzcv = true;
        d.writes_nzcv = true;
        r_gpr(&d, rn);
        if (!bits(w, 11, 11)) r_gpr(&d, rm);
        return d;
    }

    /* RBIT/REV/REV16/CLZ */
    if ((w & 0x7ffff000u) == 0x5ac00000u || (w & 0x7ffff800u) == 0x5ac01000u) {
        r_gpr(&d, rn); w_gpr(&d, rd);
        return d;
    }

    /* Scalar FP arithmetic (fadd/fsub/fmul/fdiv/fneg/fabs/fsqrt/fmadd/fmsub) */
    if ((w & 0x5f000000u) == 0x1f000000u && bits(w, 23, 22) != 2u) {
        /* 3-source FP FMA: fmadd/fmsub/fnmadd/fnmsub */
        r_fpr(&d, rn); r_fpr(&d, rm); r_fpr(&d, ra); w_fpr(&d, rd);
        d.latency = 4;
        return d;
    }
    if ((w & 0x5f200c00u) == 0x1e200800u) {
        /* 2-source FP: fmul/fdiv/fadd/fsub/fmax/fmin/fnmul */
        uint32_t op = bits(w, 15, 12);
        r_fpr(&d, rn); r_fpr(&d, rm); w_fpr(&d, rd);
        d.latency = (op == 1u /* fdiv */) ? 10 : 4;
        return d;
    }
    if ((w & 0x5f200c00u) == 0x1e200c00u && bits(w, 23, 22) != 2u) {
        /* fcsel */
        r_fpr(&d, rn); r_fpr(&d, rm); w_fpr(&d, rd);
        d.reads_nzcv = true;
        d.latency = 2;
        return d;
    }
    if ((w & 0x5f201fe0u) == 0x1e201000u && bits(w, 23, 22) != 2u) {
        /* fmov (scalar, immediate) */
        w_fpr(&d, rd);
        d.latency = 2;
        return d;
    }
    if ((w & 0x5f200c10u) == 0x1e200400u && bits(w, 23, 22) != 2u) {
        /* fccmp */
        r_fpr(&d, rn); r_fpr(&d, rm);
        d.reads_nzcv = true; d.writes_nzcv = true; d.latency = 2;
        return d;
    }
    if ((w & 0x5f207c00u) == 0x1e204000u) {
        /* 1-source FP: fmov/fabs/fneg/fsqrt */
        r_fpr(&d, rn); w_fpr(&d, rd);
        d.latency = (bits(w, 20, 15) == 3u /* fsqrt */) ? 10 : 2;
        return d;
    }
    if ((w & 0x5f20fc00u) == 0x1e202000u) {
        /* fcmp */
        r_fpr(&d, rn);
        if (!bits(w, 3, 3)) r_fpr(&d, rm);
        d.writes_nzcv = true;
        d.latency = 3;
        return d;
    }

    /* GPR <-> FPR fmov */
    if ((w & 0xfffffc00u) == 0x9e670000u || (w & 0xfffffc00u) == 0x1e270000u) {
        r_gpr(&d, rn); w_fpr(&d, rd);
        d.latency = 2;
        return d;
    }
    if ((w & 0xfffffc00u) == 0x9e660000u || (w & 0xfffffc00u) == 0x1e260000u) {
        r_fpr(&d, rn); w_gpr(&d, rd);
        d.latency = 2;
        return d;
    }
    /* Scalar integer <-> FP conversions: scvtf, ucvtf, fcvtzs, fcvtzu */
    if ((w & 0x7f3efc00u) == 0x1e220000u && bits(w, 23, 22) != 2u) {
        r_gpr(&d, rn); w_fpr(&d, rd);
        d.latency = 4;
        return d;
    }
    if ((w & 0x7f3efc00u) == 0x1e380000u && bits(w, 23, 22) != 2u) {
        r_fpr(&d, rn); w_gpr(&d, rd);
        d.latency = 4;
        return d;
    }
    /* Scalar FP resize: fcvt */
    if ((w & 0xff3e7c00u) == 0x1e224000u && bits(w, 23, 22) != 2u && bits(w, 16, 15) != 2u) {
        r_fpr(&d, rn); w_fpr(&d, rd);
        d.latency = 3;
        return d;
    }

    /* LDR/STR GP unsigned offset, unscaled, pre/post-index writeback, register offset */
    if ((w & 0x3f000000u) == 0x39000000u || (w & 0x3f200c00u) == 0x38000000u ||
        (w & 0x3f200400u) == 0x38000400u || (w & 0x3f20ec00u) == 0x38206800u) {
        uint32_t size = 1u << bits(w, 31, 30);
        uint32_t opc = bits(w, 23, 22);
        if (opc > 1u && size == 8u) { d.barrier = true; return d; } /* prefetch */
        bool is_load = opc != 0u;
        bool is_wb = !bits(w, 24, 24) && !bits(w, 21, 21) && bits(w, 10, 10);
        if (rn == 31u) d.reads_sp = true;
        else r_gpr(&d, rn);
        if (is_wb) {
            if (rn == 31u) d.writes_sp = true;
            else w_gpr(&d, rn);
        }
        if (is_load) {
            w_gpr(&d, rd);
            d.mem_load = true;
            d.latency = 4;
        } else {
            r_gpr(&d, rd);
            d.mem_store = true;
        }
        if (bits(w, 24, 24)) {
            int64_t off = (int64_t)bits(w, 21, 10) * (int64_t)size;
            if ((rn == 29u) || (rn == 31u && !dynamic_sp)) {
                d.mem_known = true;
                d.mem_base_sp = (rn == 31u);
                d.mem_off = off;
                d.mem_size = size;
            } else {
                d.may_trap = true;
            }
        } else if (!bits(w, 21, 21)) {
            int64_t off = (int64_t)((int32_t)(w << 11) >> 23);
            if (!is_wb && ((rn == 29u) || (rn == 31u && !dynamic_sp))) {
                d.mem_known = true;
                d.mem_base_sp = (rn == 31u);
                d.mem_off = off;
                d.mem_size = size;
            } else {
                d.may_trap = true;
            }
        } else {
            r_gpr(&d, rm);
            d.may_trap = true;
        }
        return d;
    }

    /* LDR/STR FP unsigned offset, unscaled, pre/post-index writeback, register offset */
    if ((w & 0x3f000000u) == 0x3d000000u || (w & 0x3f200c00u) == 0x3c000000u ||
        (w & 0x3f200400u) == 0x3c000400u || (w & 0x3f20ec00u) == 0x3c206800u) {
        uint32_t sz_bits = bits(w, 31, 30);
        uint32_t opc = bits(w, 23, 22);
        uint32_t size = 0;
        bool is_load = false;
        if (opc < 2u) {
            size = 1u << sz_bits;
            is_load = (opc == 1u);
        } else if (sz_bits == 0u) {
            size = 16u;
            is_load = (opc == 3u);
        } else {
            d.barrier = true;
            return d;
        }
        bool is_wb = !bits(w, 24, 24) && !bits(w, 21, 21) && bits(w, 10, 10);
        if (rn == 31u) d.reads_sp = true;
        else r_gpr(&d, rn);
        if (is_wb) {
            if (rn == 31u) d.writes_sp = true;
            else w_gpr(&d, rn);
        }
        if (is_load) {
            w_fpr(&d, rd);
            d.mem_load = true;
            d.latency = 4;
        } else {
            r_fpr(&d, rd);
            d.mem_store = true;
        }
        if (bits(w, 24, 24)) {
            int64_t off = (int64_t)bits(w, 21, 10) * (int64_t)size;
            if ((rn == 29u) || (rn == 31u && !dynamic_sp)) {
                d.mem_known = true;
                d.mem_base_sp = (rn == 31u);
                d.mem_off = off;
                d.mem_size = size;
            } else {
                d.may_trap = true;
            }
        } else if (!bits(w, 21, 21)) {
            int64_t off = (int64_t)((int32_t)(w << 11) >> 23);
            if (!is_wb && ((rn == 29u) || (rn == 31u && !dynamic_sp))) {
                d.mem_known = true;
                d.mem_base_sp = (rn == 31u);
                d.mem_off = off;
                d.mem_size = size;
            } else {
                d.may_trap = true;
            }
        } else {
            r_gpr(&d, rm);
            d.may_trap = true;
        }
        return d;
    }

    /* LDP/STP GP signed offset (mode == 2, no writeback) */
    if ((w & 0x7f800000u) == 0x29000000u) {
        bool is_load = bits(w, 22, 22) != 0;
        uint32_t size = bits(w, 31, 31) ? 8u : 4u;
        int64_t off = (int64_t)((int32_t)(w << 10) >> 25) * (int64_t)size;
        if (rn == 31u) d.reads_sp = true;
        else r_gpr(&d, rn);
        if (is_load) {
            w_gpr(&d, rd); w_gpr(&d, ra);
            d.mem_load = true;
            d.latency = 4;
        } else {
            r_gpr(&d, rd); r_gpr(&d, ra);
            d.mem_store = true;
        }
        if ((rn == 29u) || (rn == 31u && !dynamic_sp)) {
            d.mem_known = true;
            d.mem_base_sp = (rn == 31u);
            d.mem_off = off;
            d.mem_size = size * 2u;
        } else {
            d.may_trap = true;
        }
        return d;
    }

    /* LDP/STP FP signed offset (mode == 2, no writeback) */
    if ((w & 0x3f800000u) == 0x2d000000u) {
        uint32_t opc = bits(w, 31, 30);
        if (opc == 3u) { d.barrier = true; return d; }
        bool is_load = bits(w, 22, 22) != 0;
        uint32_t size = opc == 2u ? 16u : opc == 1u ? 8u : 4u;
        int64_t off = (int64_t)((int32_t)(w << 10) >> 25) * (int64_t)size;
        if (rn == 31u) d.reads_sp = true;
        else r_gpr(&d, rn);
        if (is_load) {
            w_fpr(&d, rd); w_fpr(&d, ra);
            d.mem_load = true;
            d.latency = 4;
        } else {
            r_fpr(&d, rd); r_fpr(&d, ra);
            d.mem_store = true;
        }
        if ((rn == 29u) || (rn == 31u && !dynamic_sp)) {
            d.mem_known = true;
            d.mem_base_sp = (rn == 31u);
            d.mem_off = off;
            d.mem_size = size * 2u;
        } else {
            d.may_trap = true;
        }
        return d;
    }

    /* LDR/STR GP pre/post-index writeback (keep barrier=true, populate exact reg/mem masks) */
    if ((w & 0x3f200400u) == 0x38000400u) {
        uint32_t size = 1u << bits(w, 31, 30);
        uint32_t opc = bits(w, 23, 22);
        d.barrier = true;
        if (opc > 1u && size >= 4u && !(opc == 2u && size == 4u)) return d;
        bool is_load = opc != 0u;
        if (rn == 31u) { d.reads_sp = true; d.writes_sp = true; }
        else { r_gpr(&d, rn); w_gpr(&d, rn); }
        if (is_load) {
            w_gpr(&d, rd);
            d.mem_load = true;
            d.latency = 4;
        } else {
            r_gpr(&d, rd);
            d.mem_store = true;
        }
        d.may_trap = true;
        return d;
    }

    /* LDR/STR FP pre/post-index writeback (keep barrier=true, populate exact reg/mem masks) */
    if ((w & 0x3f200400u) == 0x3c000400u) {
        uint32_t sz_bits = bits(w, 31, 30);
        uint32_t opc = bits(w, 23, 22);
        d.barrier = true;
        bool is_load = false;
        if (opc < 2u) {
            is_load = (opc == 1u);
        } else if (sz_bits == 0u) {
            is_load = (opc == 3u);
        } else {
            return d;
        }
        if (rn == 31u) { d.reads_sp = true; d.writes_sp = true; }
        else { r_gpr(&d, rn); w_gpr(&d, rn); }
        if (is_load) {
            w_fpr(&d, rd);
            d.mem_load = true;
            d.latency = 4;
        } else {
            r_fpr(&d, rd);
            d.mem_store = true;
        }
        d.may_trap = true;
        return d;
    }

    /* Anything else (atomics, SIMD loads/stores, sys, etc.): barrier */
    d.barrier = true;
    return d;
}

static bool mem_may_alias(const InsnDesc *a, const InsnDesc *b) {
    if (!a->mem_load && !a->mem_store) return false;
    if (!b->mem_load && !b->mem_store) return false;
    if (!a->mem_store && !b->mem_store) return false; /* load-load never aliases */
    if (a->mem_known && b->mem_known && a->mem_base_sp == b->mem_base_sp) {
        int64_t a_end = a->mem_off + (int64_t)a->mem_size;
        int64_t b_end = b->mem_off + (int64_t)b->mem_size;
        return a->mem_off < b_end && b->mem_off < a_end;
    }
    return true;
}

static int find_jump_at(const EmJumpEntry *jumps, uint32_t jump_count, uint32_t pc) {
    for (uint32_t i = 0; i < jump_count; ++i)
        if (jumps[i].at == pc) return (int)i;
    return -1;
}

static _Thread_local EmFn *g_dead_fn = NULL;
static _Thread_local const MeSec *g_dead_sec = NULL;

static bool is_local_meta_stub_bl(const EmFn *e, const MeSec *sec, uint32_t pc);

static bool known_bl_kills_reg(const EmFn *e, const MeSec *sec, uint32_t pc, uint32_t r) {
    if (!e || !e->em || !e->em->me || !sec) return false;
    if (r > 7u) return false;
    /* Verified module-local metadata access stubs (l_ma_<N>) overwrite x0..x2 and tail-call
     * ___rapidc_instantiate_concrete_type(cache, mangled, len); they never read x0..x7. */
    if (is_local_meta_stub_bl(e, sec, pc)) return true;
    const MeBuilder *me = e->em->me;
    for (size_t i = 0; i < sec->nrels; ++i) {
        const struct relocation_info *rel = &sec->rels[i];
        if ((uint32_t)rel->r_address != pc) continue;
        if (rel->r_type != ARM64_RELOC_BRANCH26 || !rel->r_extern) return false;
        if (rel->r_symbolnum >= me->nsyms) return false;
        const char *name = me->syms[rel->r_symbolnum].name;
        if (!name) return false;
        /* Exact C-ABI argument counts for standard runtime helpers (caller-saved xN with N >= arity). */
        if (r >= 1u) {
            if (strcmp(name, "_swift_isUniquelyReferenced_nonNull_bridgeObject") == 0 ||
                strcmp(name, "_swift_isUniquelyReferenced_nonNull_native") == 0 ||
                strcmp(name, "_swift_bridgeObjectRelease") == 0 ||
                strcmp(name, "_swift_bridgeObjectRetain") == 0 ||
                strcmp(name, "_swift_retain") == 0 ||
                strcmp(name, "_swift_release") == 0 ||
                strcmp(name, "_swift_unknownObjectRetain") == 0 ||
                strcmp(name, "_swift_unknownObjectRelease") == 0 ||
                strcmp(name, "_swift_endAccess") == 0)
                return true;
        }
        if (r >= 2u) {
            if (strcmp(name, "_swift_bridgeObjectRelease_n") == 0 ||
                strcmp(name, "_swift_bridgeObjectRetain_n") == 0 ||
                strcmp(name, "_swift_retain_n") == 0 ||
                strcmp(name, "_swift_release_n") == 0 ||
                strcmp(name, "_$sSa5countSivg") == 0 ||
                strcmp(name, "_$sSa6appendyyxnF") == 0)
                return true;
        }
        if (r >= 3u) {
            if (strcmp(name, "_swift_allocObject") == 0 ||
                strcmp(name, "_swift_deallocObject") == 0 ||
                strcmp(name, "_$sSayxSicig") == 0 ||
                strcmp(name, "_$sSayxSiciM") == 0 ||
                strcmp(name, "_$sSa9repeating5countSayxGx_SitcfC") == 0 ||
                strcmp(name, "_$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC") == 0 ||
                strcmp(name, "_$sSh15minimumCapacityShyxGSi_tcfC") == 0 ||
                strcmp(name, "_$sSh5countSivg") == 0 ||
                strcmp(name, "_$sS2hyxGycfC") == 0)
                return true;
        }
        if (r >= 4u) {
            if (strcmp(name, "_swift_beginAccess") == 0 ||
                strcmp(name, "_swift_getTypeByMangledNameInContext") == 0)
                return true;
        }
        return false;
    }
    return false;
}

static uint32_t abi_ret_live_x0_x7_mask(const EmFn *e) {
    if (!e || !e->abi) return 0xffu; /* conservative when no ABI metadata is attached */
    const AbiCall *abi = e->abi;
    uint32_t mask = 0u;
    if (!abi->results.indirect) {
        for (uint32_t j = 0; j < abi->results.piece_count; ++j) {
            AbiSpot s = abi->results.spots[j];
            if (s.where == ABI_X && s.reg < 8u) {
                mask |= 1u << s.reg;
                if (abi->results.pieces[j].cls == ABI_PAIR && s.reg + 1u < 8u)
                    mask |= 1u << (s.reg + 1u);
            }
        }
    }
    if (abi->may_throw) {
        if (!abi->error.indirect) {
            if (abi->error.piece_count && (!abi->error.spots || !abi->error.pieces)) return 0xffu;
            for (uint32_t j = 0; j < abi->error.piece_count; ++j) {
                AbiSpot s = abi->error.spots[j];
                if (s.where == ABI_X && s.reg < 8u) {
                    mask |= 1u << s.reg;
                    if (abi->error.pieces[j].cls == ABI_PAIR && s.reg + 1u < 8u)
                        mask |= 1u << (s.reg + 1u);
                }
            }
        }
        if (abi->status == ABI_STATUS_NONZERO &&
            abi->status_spot.where == ABI_X && abi->status_spot.reg < 8u) {
            mask |= 1u << abi->status_spot.reg;
        }
    }
    return mask;
}

/* Most liveness walks visit only a few adjacent instructions. Reset
 * one word per 4096 instructions and initialize each 64-bit group on
 * first use. The walks capped at 8192 words fit in two stack blocks. */
enum { VISIT_BLOCK_WORDS = 64 * 64 };
typedef struct VisitBlock {
    uint64_t active, seen[64];
} VisitBlock;

static void reset_visits(VisitBlock *blocks, uint32_t nw) {
    for (uint32_t i = 0; i < nw; i += VISIT_BLOCK_WORDS)
        blocks[i / VISIT_BLOCK_WORDS].active = 0;
}

static VisitBlock *new_visits(Arena *scratch, uint32_t nw) {
    return ONE_NEW_N(scratch, VisitBlock, (nw + VISIT_BLOCK_WORDS - 1u) / VISIT_BLOCK_WORDS);
}

static inline bool test_and_set_visited(VisitBlock *blocks, uint32_t p) {
    VisitBlock *block = &blocks[p / VISIT_BLOCK_WORDS];
    uint32_t group = (p / 64u) % 64u;
    uint64_t active = UINT64_C(1) << group;
    uint64_t bit = UINT64_C(1) << (p % 64u);
    if (!(block->active & active)) {
        block->active |= active;
        block->seen[group] = bit;
        return false;
    }
    if (block->seen[group] & bit) return true;
    block->seen[group] |= bit;
    return false;
}

static bool reg_dead_dfs(const uint32_t *code, uint32_t base_pc, uint32_t end_idx, uint32_t idx,
                         uint32_t r, const EmLabelTarget *targets, uint32_t target_count,
                         const EmJumpEntry *jumps, uint32_t jump_count,
                         bool dynamic_sp, VisitBlock *visited, uint32_t *steps_left) {
    uint64_t mask = UINT64_C(1) << r;
    uint32_t p = idx;
    while (p < end_idx) {
        if (visited && test_and_set_visited(visited, p)) return true;
        if (*steps_left == 0u) return false;
        (*steps_left)--;
        uint32_t w = code[p];
        if (is_nop(w)) { p++; continue; }
        if ((w & 0xbf8003ffu) == 0x910003ffu) { p++; continue; } /* add/sub sp, sp, #imm */
        if (w == 0x910003bfu || w == 0xa8c17bfdu) { p++; continue; } /* epilogue mov sp, x29 / ldp x29, x30, [sp], #16 */
        if (is_brk(w)) return true;
        if (is_ret(w)) {
            if (r >= 9u && r <= 17u) return true;
            if (r == 8u && g_dead_fn && g_dead_fn->abi && !g_dead_fn->abi->results.indirect)
                return true;
            if (r <= 7u && !(abi_ret_live_x0_x7_mask(g_dead_fn) & (1u << r))) return true;
            return false;
        }
        if (is_bl(w)) {
            if (r >= 9u && r <= 17u) return true;
            if (r >= 19u && r <= 28u && r != 20u && r != 21u) { p++; continue; }
            if (r <= 7u && known_bl_kills_reg(g_dead_fn, g_dead_sec, base_pc + p * 4u, r))
                return true;
            return false;
        }
        if ((w & 0xfffffc1fu) == 0xd63f0000u) { /* blr rn */
            uint32_t rn = bits(w, 9, 5);
            /* AAPCS64: x16/x17 are caller-saved IP scratch registers, never live args into blr. */
            if (r >= 9u && r <= 17u && r != rn) return true;
            if (r >= 19u && r <= 28u && r != 20u && r != 21u && r != rn) { p++; continue; }
            return false;
        }
        if (is_b(w)) {
            uint32_t tidx = end_idx;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + p * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
                if (delta == 0) return false;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx < end_idx) {
                p = tidx;
                continue;
            }
            return false;
        }
        if ((w & 0x1f000000u) == 0x10000000u) {
            if (bits(w, 4, 0) == r) return true;
            p++;
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.gpr_read & mask) return false;
        if (d.gpr_write & mask) return true;
        if (is_cond_branch(w)) {
            if (!visited) return false;
            uint32_t tidx = end_idx;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + p * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= end_idx) return false;
            if (!reg_dead_dfs(code, base_pc, end_idx, tidx, r, targets, target_count,
                              jumps, jump_count, dynamic_sp, visited, steps_left))
                return false;
            p++;
            continue;
        }
        if (is_br(w)) {
            /* Look through inline PC-relative jump-table sleds:
             *   adr  xT, #12
             *   add  xT, xT, xIdx, lsl #2
             *   br   xT
             *   b    L0 ; b L1 ; ...
             */
            if (!visited || p < 2u) return false;
            uint32_t rt = bits(w, 9, 5);
            uint32_t w_adr = code[p - 2u];
            uint32_t w_add = code[p - 1u];
            if ((w_adr & 0x9fffffe0u) != 0x10000060u || bits(w_adr, 4, 0) != rt) return false;
            if ((w_add & 0xffe0fc00u) != 0x8b000800u ||
                bits(w_add, 4, 0) != rt || bits(w_add, 9, 5) != rt)
                return false;
            uint32_t sled_start = p + 1u;
            uint32_t sled_end = sled_start;
            while (sled_end < end_idx && is_b(code[sled_end])) sled_end++;
            if (sled_end - sled_start < 2u) return false;
            uint32_t seen_tgt[32];
            uint32_t nseen = 0u;
            for (uint32_t q = sled_start; q < sled_end; ++q) {
                uint32_t bw = code[q];
                uint32_t tidx = end_idx;
                int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + q * 4u) : -1;
                if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                    uint32_t tpc = targets[jumps[ji].label].pc;
                    if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
                } else {
                    int64_t delta = (int64_t)((int32_t)(bw << 6) >> 6) * 4;
                    if (delta == 0) return false;
                    int64_t dest = (int64_t)q * 4 + delta;
                    if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
                }
                if (tidx >= end_idx) return false;
                bool dup = false;
                for (uint32_t s = 0; s < nseen; ++s) {
                    if (seen_tgt[s] == tidx) { dup = true; break; }
                }
                if (dup) continue;
                if (nseen < 32u) seen_tgt[nseen++] = tidx;
                if (!reg_dead_dfs(code, base_pc, end_idx, tidx, r, targets, target_count,
                                  jumps, jump_count, dynamic_sp, visited, steps_left))
                    return false;
            }
            return true;
        }
        if (is_adrp(w)) {
            if (bits(w, 4, 0) == r) return true;
            p++;
            continue;
        }
        if (d.barrier) return false;
        p++;
    }
    return false;
}

/* Returns true if `r` is definitely overwritten/dead before being read on all reachable paths from `idx`. */
static bool reg_dead_from(const uint32_t *code, uint32_t base_pc, uint32_t end_idx, uint32_t idx,
                          uint32_t r, const bool *is_label,
                          const EmLabelTarget *targets, uint32_t target_count,
                          const EmJumpEntry *jumps, uint32_t jump_count,
                          bool dynamic_sp, int depth) {
    (void)is_label;
    (void)depth;
    if (r >= 29u || r == 18u || idx >= end_idx) return false;
    VisitBlock buffer[2];
    VisitBlock *visited = end_idx <= 8192u ? buffer : NULL;
    if (visited) reset_visits(visited, end_idx);
    uint32_t steps = 2048u;
    return reg_dead_dfs(code, base_pc, end_idx, idx, r, targets, target_count,
                        jumps, jump_count, dynamic_sp, visited, &steps);
}

static uint32_t abi_ret_live_v0_v7_mask(const EmFn *e) {
    if (!e || !e->abi) return 0xffu; /* conservative when no ABI metadata is attached */
    const AbiCall *abi = e->abi;
    uint32_t mask = 0u;
    if (!abi->results.indirect) {
        for (uint32_t j = 0; j < abi->results.piece_count; ++j) {
            AbiSpot s = abi->results.spots[j];
            if (s.where == ABI_D && s.reg < 8u) {
                mask |= 1u << s.reg;
                if (abi->results.pieces[j].cls == ABI_PAIR && s.reg + 1u < 8u)
                    mask |= 1u << (s.reg + 1u);
            }
        }
    }
    return mask;
}

static bool fpr_dead_dfs(const uint32_t *code, uint32_t base_pc, uint32_t end_idx, uint32_t idx,
                         uint32_t fr, const EmLabelTarget *targets, uint32_t target_count,
                         const EmJumpEntry *jumps, uint32_t jump_count,
                         bool dynamic_sp, VisitBlock *visited, uint32_t *steps_left) {
    uint32_t mask = 1u << fr;
    uint32_t p = idx;
    while (p < end_idx) {
        if (*steps_left == 0u) return false;
        (*steps_left)--;
        if (visited && test_and_set_visited(visited, p)) return true;
        uint32_t w = code[p];
        if (is_nop(w)) { p++; continue; }
        if (w == 0x910003bfu || w == 0xa8c17bfdu) { p++; continue; }
        if (is_brk(w)) return true;
        if (is_ret(w)) {
            if (fr >= 16u) return true;
            if (fr < 8u && !(abi_ret_live_v0_v7_mask(g_dead_fn) & (1u << fr))) return true;
            return false;
        }
        if (is_b(w)) {
            if (!visited) return false;
            uint32_t tidx = end_idx;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + p * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
                if (delta == 0) return false;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= end_idx) return false;
            p = tidx;
            continue;
        }
        /* v0..v7 carry FP/SIMD arguments across calls; only v16..v31 are dead on bl/blr. */
        if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) return fr >= 16u;
        if (is_adrp(w)) { p++; continue; }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.fpr_read & mask) return false;
        if (d.fpr_write & mask) return true;
        if (is_cond_branch(w)) {
            if (!visited) return false;
            uint32_t tidx = end_idx;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + p * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= end_idx) return false;
            if (!fpr_dead_dfs(code, base_pc, end_idx, tidx, fr, targets, target_count,
                              jumps, jump_count, dynamic_sp, visited, steps_left))
                return false;
            p++;
            continue;
        }
        if (d.barrier) return false;
        p++;
    }
    return false;
}

static bool fpr_dead_from(const uint32_t *code, uint32_t base_pc, uint32_t end_idx, uint32_t idx,
                          uint32_t fr, const EmLabelTarget *targets, uint32_t target_count,
                          const EmJumpEntry *jumps, uint32_t jump_count,
                          bool dynamic_sp) {
    if (fr >= 32u || idx >= end_idx) return false;
    VisitBlock buffer[2];
    VisitBlock *visited = end_idx <= 8192u ? buffer : NULL;
    if (visited) reset_visits(visited, end_idx);
    uint32_t steps = 512u;
    return fpr_dead_dfs(code, base_pc, end_idx, idx, fr, targets, target_count,
                        jumps, jump_count, dynamic_sp, visited, &steps);
}

static inline bool is_fmov_reg_scalar(uint32_t w, bool *is64_out, uint32_t *rd_out, uint32_t *rn_out) {
    if ((w & 0xfffffc00u) == 0x1e604000u) {
        if (is64_out) *is64_out = true;
    } else if ((w & 0xfffffc00u) == 0x1e204000u) {
        if (is64_out) *is64_out = false;
    } else {
        return false;
    }
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (rn_out) *rn_out = bits(w, 9, 5);
    return true;
}

static inline bool is_safe_gpr_rd_rewrite(uint32_t w) {
    uint32_t rd = bits(w, 4, 0);
    if (rd >= 31u) return false;
    /* Non-flag-setting add/sub shifted reg or imm (exclude SP forms). */
    if ((w & 0x1f200000u) == 0x0b000000u && !bits(w, 29, 29)) return true;
    if ((w & 0x1f800000u) == 0x11000000u && !bits(w, 29, 29) && bits(w, 9, 5) != 31u) return true;
    /* Non-flag-setting logical shifted reg (and/orr/eor/bic/orn/eon). */
    if ((w & 0x1f000000u) == 0x0a000000u && bits(w, 30, 29) != 3u) return true;
    /* mul/madd/msub (32/64-bit). */
    if ((w & 0x7fe00000u) == 0x1b000000u) return true;
    /* ubfm/sbfm (exclude bfm/bfi/bfxil which read rd). */
    if ((w & 0x1f800000u) == 0x13000000u && bits(w, 30, 29) != 1u) return true;
    /* GPR unsigned-offset or register-offset load (opc == 1 or signed load). */
    if (((w & 0x3f800000u) == 0x39000000u || (w & 0x3f20ec00u) == 0x38206800u) &&
        bits(w, 23, 22) != 0u && !(bits(w, 31, 30) == 3u && bits(w, 23, 22) >= 2u))
        return true;
    return false;
}

static inline bool is_safe_fpr_rd_rewrite(uint32_t w, bool is64) {
    uint32_t want_type = is64 ? 1u : 0u;
    /* Scalar 2-source FP (fmul/fdiv/fadd/fsub/fmax/fmin). */
    if ((w & 0x5f200c00u) == 0x1e200800u && bits(w, 23, 22) == want_type) return true;
    /* Scalar 3-source FMA. */
    if ((w & 0x5f200000u) == 0x1f000000u && bits(w, 23, 22) == want_type) return true;
    /* Scalar 1-source FP (fmov/fabs/fneg/fsqrt). */
    if ((w & 0x5f207c00u) == 0x1e204000u && bits(w, 23, 22) == want_type) return true;
    /* Scalar fmov #imm. */
    if ((w & 0x5f201fe0u) == 0x1e201000u && bits(w, 23, 22) == want_type) return true;
    /* Scalar FP ldr (uimm or register offset, size 4 or 8). */
    uint32_t want_sz = is64 ? 3u : 2u;
    if (((w & 0x3f800000u) == 0x3d000000u || (w & 0x3f20ec00u) == 0x3c206800u) &&
        bits(w, 23, 22) == 1u && bits(w, 31, 30) == want_sz)
        return true;
    return false;
}

/* ---- Pass 1: Peephole & Branch Fusion ---- */

static bool nzcv_dead_dfs(const uint32_t *code, uint32_t base_pc, uint32_t end_idx, uint32_t idx,
                          const EmLabelTarget *targets, uint32_t target_count,
                          const EmJumpEntry *jumps, uint32_t jump_count,
                          bool dynamic_sp, VisitBlock *visited, uint32_t *steps_left) {
    uint32_t p = idx;
    while (p < end_idx) {
        if (visited && test_and_set_visited(visited, p)) return true;
        if (*steps_left == 0u) return false;
        (*steps_left)--;
        uint32_t w = code[p];
        if (is_nop(w)) { p++; continue; }
        if (is_ret(w) || is_brk(w) || is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) return true;
        if (is_b(w)) {
            int jb = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            if (jb >= 0 && jumps[jb].label < target_count && targets[jumps[jb].label].placed &&
                targets[jumps[jb].label].pc >= base_pc) {
                p = (targets[jumps[jb].label].pc - base_pc) / 4u;
                continue;
            }
            int64_t delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
            int64_t dest = (int64_t)p * 4 + delta;
            if (delta != 0 && dest >= 0 && (dest & 3) == 0 && (uint32_t)dest / 4u < end_idx) {
                p = (uint32_t)dest / 4u;
                continue;
            }
            return false;
        }
        if (is_tb(w) || is_cb(w)) {
            uint32_t tidx = end_idx;
            int jb = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            if (jb >= 0 && jumps[jb].label < target_count && targets[jumps[jb].label].placed &&
                targets[jumps[jb].label].pc >= base_pc) {
                tidx = (targets[jumps[jb].label].pc - base_pc) / 4u;
            } else {
                int64_t delta = is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= end_idx) return false;
            return nzcv_dead_dfs(code, base_pc, end_idx, p + 1u, targets, target_count,
                                 jumps, jump_count, dynamic_sp, visited, steps_left) &&
                   nzcv_dead_dfs(code, base_pc, end_idx, tidx, targets, target_count,
                                 jumps, jump_count, dynamic_sp, visited, steps_left);
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.reads_nzcv) return false;
        if (d.writes_nzcv) return true;
        if (d.barrier) return false;
        p++;
    }
    return true;
}

static bool is_label_set_NZCV_dead(uint32_t w_idx, uint32_t end_idx, const uint32_t *code,
                                   const bool *is_label, bool dynamic_sp) {
    for (uint32_t p = w_idx; p < end_idx; ++p) {
        if (p > w_idx && is_label[p]) return true; /* IR block boundary: flags not live across blocks */
        uint32_t w = code[p];
        if (is_ret(w) || is_brk(w) || is_bl(w) || is_b(w)) return true;
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.reads_nzcv) return false;
        if (d.writes_nzcv) return true;
        if (d.barrier) return false;
    }
    return true;
}

static bool check_dead_on_branch_and_fall(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                          const bool *is_label,
                                          const EmLabelTarget *targets, uint32_t target_count,
                                          const EmJumpEntry *jumps, uint32_t jump_count,
                                          bool dynamic_sp,
                                          uint32_t br_idx, uint32_t target_idx, uint32_t r) {
    if (r >= 29u || r == 18u) return false;
    return reg_dead_from(code, base_pc, nw, br_idx + 1u, r, is_label,
                         targets, target_count, jumps, jump_count, dynamic_sp, 0) &&
           reg_dead_from(code, base_pc, nw, target_idx, r, is_label,
                         targets, target_count, jumps, jump_count, dynamic_sp, 0);
}

static bool slot_is_strictly_home(const EmFn *e, int64_t sp_off, uint32_t sz,
                                  const uint8_t *home_mask, const uint8_t *unsafe_mask,
                                  uint32_t fb);

/* Frame layout is fixed across scheduling, but the instructions taking
 * addresses can change in every pass. Index the layout once and rebuild
 * only the escape mask. All offsets fit the 16 KiB frame limit below. */
typedef struct FrameSpan {
    uint16_t lo, hi;
} FrameSpan;

typedef struct FrameSlots {
    uint32_t size;
    bool has_slots;
    FrameSpan *values;  /* explicitly sized slots and addresses */
    FrameSpan *objects; /* also default-sized address homes */
    FrameSpan *forward; /* includes argument and metadata homes */
    uint16_t *slot_end;
    uint16_t *escape_end; /* reused by successive escape analyses */
    uint8_t *home, *addr, *reserved, *reserved_or_addr;
    uint8_t *unsafe; /* private to the current pass */
} FrameSlots;

static void record_span(FrameSpan *spans, uint32_t start, uint32_t end) {
    if (spans[start].hi < end) spans[start].hi = (uint16_t)end;
}

/* Initially hi is the farthest end among spans starting at this byte.
 * Both the first still-active start and the farthest end move only
 * forward. The resulting interval covers precisely the homes containing
 * the queried byte, even when different lifetimes share frame space. */
static void index_spans(FrameSpan *spans, uint32_t fb) {
    uint32_t first = 0, end = 0;
    for (uint32_t b = 0; b < fb; ++b) {
        if (spans[b].hi > end) end = spans[b].hi;
        if (end <= b) continue;
        while (spans[first].hi <= b) ++first;
        spans[b] = (FrameSpan){(uint16_t)first, (uint16_t)end};
    }
}

static void record_metadata(FrameSlots *frame, FrameSpan *spans, uint32_t top,
                            uint32_t off, bool reserved) {
    if (!off || (off & EM_BUFFER) || off > top) return;
    uint32_t start = top - off, end = start + 8u;
    if (end > frame->size) end = frame->size;
    if (reserved) memset(frame->reserved + start, 1, end - start);
    if (spans) record_span(spans, start, end);
}

static FrameSlots index_frame_slots(const EmFn *e, Arena *scratch) {
    const EmPlan *p = e->plan;
    if (!p || p->dynamic_sp || p->frame_bytes > 16384u || p->save_bytes >= p->frame_bytes)
        return (FrameSlots){0};
    uint32_t fb = p->frame_bytes, top = fb - p->save_bytes;
    FrameSlots frame = {
        .size = fb,
        .values = ONE_NEW_N(scratch, FrameSpan, fb),
        .objects = ONE_NEW_N(scratch, FrameSpan, fb),
        .forward = ONE_NEW_N(scratch, FrameSpan, fb),
        .slot_end = ONE_NEW_N(scratch, uint16_t, fb),
        .home = ONE_NEW_N(scratch, uint8_t, fb),
        .addr = ONE_NEW_N(scratch, uint8_t, fb),
        .reserved = ONE_NEW_N(scratch, uint8_t, fb),
        .reserved_or_addr = ONE_NEW_N(scratch, uint8_t, fb),
        .unsafe = ONE_NEW_N(scratch, uint8_t, fb),
    };
    uint16_t *addr_end = ONE_NEW_N(scratch, uint16_t, fb);
    frame.escape_end = addr_end; /* available once the address mask is built */
    FrameSpan *metadata = ONE_NEW_N(scratch, FrameSpan, fb);
    for (uint32_t v = 0; v < e->f->value_count; ++v) {
        const EmHome *h = &e->homes[v];
        bool buffered = (h->offset & EM_BUFFER) != 0;
        if (h->kind == EM_HOME_SLOT || h->kind == EM_HOME_FRAME_ADDR) {
            if (buffered) {
                uint32_t start = h->offset & ~EM_BUFFER;
                if (start < fb && h->size) {
                    uint32_t end = h->size < fb - start ? start + h->size : fb;
                    record_span(frame.forward, start, end);
                }
            } else if (h->offset && h->offset <= top && (h->size || h->kind == EM_HOME_FRAME_ADDR)) {
                uint32_t start = top - h->offset;
                uint32_t size = h->size ? h->size : 8u;
                uint32_t end = size < fb - start ? start + size : fb;
                uint16_t *ends = h->kind == EM_HOME_SLOT ? frame.slot_end : addr_end;
                if (ends[start] < end) ends[start] = (uint16_t)end;
                /* Only frame-store elimination assigns a default span to
                 * an address without an explicit size. */
                if (h->size) record_span(frame.values, start, end);
                record_span(frame.objects, start, end);
            }
        }
        if (p->owners) record_metadata(&frame, metadata, top, p->owners[v], !buffered);
        if (p->accesses) record_metadata(&frame, metadata, top, p->accesses[v], !buffered);
        if (p->lent_arguments) record_metadata(&frame, metadata, top, p->lent_arguments[v], !buffered);
    }
    record_metadata(&frame, frame.forward, top, p->result_address, true);
    record_metadata(&frame, frame.forward, top, p->error_address, true);
    record_metadata(&frame, frame.forward, top, p->yielded, true);
    if (p->arguments && e->abi) {
        for (uint32_t i = 0; i < e->abi->arg_count; ++i)
            record_metadata(&frame, frame.forward, top, p->arguments[i], true);
    }
    for (uint32_t i = 0; i < p->opened_count; ++i)
        record_metadata(&frame, NULL, top, p->opened[i].offset, true);

    uint16_t slot = 0, addr = 0;
    for (uint32_t b = 0; b < fb; ++b) {
        if (frame.slot_end[b] > slot) slot = frame.slot_end[b];
        if (addr_end[b] > addr) addr = addr_end[b];
        frame.slot_end[b] = b < slot ? slot : 0;
        frame.home[b] = b < slot;
        frame.addr[b] = b < addr;
        frame.reserved_or_addr[b] = frame.reserved[b] || frame.addr[b];
        record_span(frame.forward, b, frame.values[b].hi);
    }
    frame.has_slots = slot != 0;
    index_spans(frame.values, fb);
    index_spans(frame.objects, fb);
    index_spans(frame.forward, fb);
    index_spans(metadata, fb);
    /* Forwarding consults ownership records only outside known objects,
     * argument homes and result slots. */
    for (uint32_t b = 0; b < fb; ++b) {
        if (!frame.forward[b].hi) frame.forward[b] = metadata[b];
    }
    return frame;
}

/* A pass can expose many overlapping homes or suffixes of the same
 * frame. Accumulate the furthest end at each start, then take their
 * union once. Without escapes the fixed mask can be used directly. */
static void expose_bytes(const FrameSlots *frame, uint16_t **ends, uint32_t lo, uint32_t hi) {
    if (!*ends) {
        *ends = frame->escape_end;
        memset(*ends, 0, frame->size * sizeof(uint16_t));
    }
    if ((*ends)[lo] < hi) (*ends)[lo] = (uint16_t)hi;
}

static const uint8_t *escape_mask(const FrameSlots *frame, const uint16_t *ends, const uint8_t *fixed) {
    if (!ends) return fixed;
    uint32_t end = 0;
    for (uint32_t b = 0; b < frame->size; ++b) {
        if (ends[b] > end) end = ends[b];
        frame->unsafe[b] = fixed[b] || b < end;
    }
    return frame->unsafe;
}

static bool build_stlf_home_masks(const EmFn *e, const uint32_t *code, uint32_t nw,
                                  const FrameSlots *frame, const uint8_t **home_out,
                                  const uint8_t **unsafe_out, uint32_t *fb_out) {
    if (!frame->size || e->plan->base != 29) return false;
    uint32_t fb = frame->size;
    uint16_t *escapes = NULL;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (w == 0x910003bfu) continue;
        /* SP writes have either SP as destination or a writeback base. */
        if ((bits(w, 4, 0) == 31u || bits(w, 9, 5) == 31u) && describe_insn(w, false).writes_sp)
            return false;
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) == 29u) return false;
        if (bits(w, 9, 5) != 31u) continue;
        int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) imm = -imm;
        if (imm < 0 || imm >= (int64_t)fb) return false;
        FrameSpan span = frame->forward[imm];
        if (span.hi) expose_bytes(frame, &escapes, span.lo, span.hi);
        else expose_bytes(frame, &escapes, (uint32_t)imm, fb);
    }
    *home_out = frame->home;
    *unsafe_out = escape_mask(frame, escapes, frame->reserved_or_addr);
    *fb_out = fb;
    return true;
}

static void pass_gpr_stlf(uint32_t *code, uint32_t nw,
                          const bool *is_br_target, const bool *has_reloc,
                          bool dynamic_sp, const FrameSlots *frame, bool bypass_src,
                          const uint32_t *prologue, uint32_t prologue_len) {
    const uint8_t *home_mask = NULL, *unsafe_mask = NULL;
    uint32_t fb = 0u;
    bool have_home = build_stlf_home_masks(g_dead_fn, code, nw, frame,
                                           &home_mask, &unsafe_mask, &fb);
    typedef struct GprSlot {
        bool valid;
        bool base_sp;
        int64_t off;
        uint32_t size;
        uint32_t src_reg;   /* 0..28, 30, or 31 (xzr/wzr) */
        uint32_t vid;       /* non-zero value id for slot-to-slot alias tracking */
        bool src_valid;     /* true if slot mirrors non-frame [src_base + src_off] */
        uint32_t src_base;  /* 0..28 (excluding 18, 29) */
        int64_t src_off;
    } GprSlot;
    typedef struct RegSrc {
        bool valid;
        uint32_t base;
        int64_t off;
        uint32_t size;
    } RegSrc;
    typedef struct FpSlot {
        bool valid;
        bool base_sp;
        int64_t off;
        uint32_t size;      /* 4 or 8 */
        uint32_t fp_reg;    /* 0..31 */
    } FpSlot;
    typedef struct FramePtr {
        bool valid;
        bool base_sp;
        int64_t off;
    } FramePtr;
    enum { MAX_SLOTS = 32, MAX_FP_SLOTS = 16 };
    GprSlot slots[MAX_SLOTS];
    FpSlot fp_slots[MAX_FP_SLOTS];
    RegSrc reg_src[32];
    FramePtr ptrs[32];
    bool cvalid[32];
    uint64_t cval[32];
    uint32_t reg_vid[32];
    uint32_t next_vid = 2u; /* 1u reserved for constant zero (xzr/wzr) */
    uint32_t next_evict = 0;
    uint32_t fp_next_evict = 0;
    uint32_t zext8_mask = (1u << 31); /* regs known to have bits 63..8 == 0 */
    memset(slots, 0, sizeof(slots));
    memset(fp_slots, 0, sizeof(fp_slots));
    memset(reg_src, 0, sizeof(reg_src));
    memset(ptrs, 0, sizeof(ptrs));
    memset(cvalid, 0, sizeof(cvalid));
    memset(cval, 0, sizeof(cval));
    memset(reg_vid, 0, sizeof(reg_vid));
    reg_vid[31] = 1u;

    /* Pre-pass: rename short-lived scratch register copies (`ldr xT, src; ...; str xT, [slot];
     * ... (xT clobbered) ...; ldr xD, [slot]`) directly into `xD` when `xD` is untouched across
     * the window, so STLF immediately eliminates the redundant reload. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i] || is_br_target[i]) continue;
        uint32_t wi = code[i];
        bool is_ld_uimm = (wi & 0x3f800000u) == 0x39000000u && bits(wi, 23, 22) == 1u;
        bool is_ld_unsc = (wi & 0x3f200c00u) == 0x38000000u && bits(wi, 23, 22) == 1u;
        if (!is_ld_uimm && !is_ld_unsc) continue;
        uint32_t sz_bits = bits(wi, 31, 30);
        if (sz_bits != 3u) continue; /* 64-bit scalar loads only */
        uint32_t rt = bits(wi, 4, 0), rn_ld = bits(wi, 9, 5);
        if (rt >= 29u || rt == 18u || rt == rn_ld) continue;
        uint64_t tmask = UINT64_C(1) << rt;
        /* Locate matching `str rt, [sp/x29, #off]` within the next 3 real instructions. */
        uint32_t j = UINT32_MAX;
        int64_t st_off = 0;
        bool st_base_sp = false;
        uint32_t st_rn = 31u;
        bool ok_ij = true;
        for (uint32_t p = i + 1u, seen = 0u; p < nw && seen < 3u; ++p) {
            if (is_br_target[p] || has_reloc[p]) { ok_ij = false; break; }
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            seen++;
            InsnDesc dp = describe_insn(wp, dynamic_sp);
            if (dp.barrier || dp.writes_sp || is_cond_branch(wp)) { ok_ij = false; break; }
            if ((wp & 0xffc00000u) == 0xf9000000u && bits(wp, 4, 0) == rt && dp.mem_known &&
                dp.mem_store && dp.mem_size == 8u && bits(wp, 9, 5) != rt) {
                j = p;
                st_off = dp.mem_off;
                st_base_sp = dp.mem_base_sp;
                st_rn = bits(wp, 9, 5);
                break;
            }
            if ((dp.gpr_read | dp.gpr_write) & tmask) { ok_ij = false; break; }
        }
        if (!ok_ij || j == UINT32_MAX) continue;
        /* Verify `rt` is NOT read after `j` before being overwritten (or clobbered),
         * and find `ldr rd, [sp/x29, #off]` (same slot) after `rt` is clobbered. */
        uint32_t k = UINT32_MAX;
        uint32_t rd_dst = 31u;
        bool rt_clobbered = false, ok_jk = true;
        for (uint32_t p = j + 1u, seen = 0u; p < nw && seen < 6u; ++p) {
            if (is_br_target[p] || has_reloc[p]) { ok_jk = false; break; }
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            seen++;
            InsnDesc dp = describe_insn(wp, dynamic_sp);
            if (dp.barrier || dp.writes_sp || is_cond_branch(wp)) { ok_jk = false; break; }
            if ((wp & 0xffc00000u) == 0xf9400000u && dp.mem_known && dp.mem_load &&
                dp.mem_size == 8u && dp.mem_base_sp == st_base_sp && dp.mem_off == st_off) {
                uint32_t cand = bits(wp, 4, 0);
                if (rt_clobbered && cand < 29u && cand != 18u && cand != rt) {
                    k = p;
                    rd_dst = cand;
                    break;
                }
                ok_jk = false;
                break;
            }
            if (dp.mem_store) {
                if (!dp.mem_known || (dp.mem_base_sp == st_base_sp &&
                    dp.mem_off < st_off + 8 && st_off < dp.mem_off + (int64_t)dp.mem_size)) {
                    ok_jk = false;
                    break;
                }
            }
            if (!rt_clobbered) {
                if (dp.gpr_read & tmask) { ok_jk = false; break; }
                if (dp.gpr_write & tmask) rt_clobbered = true;
            }
            if (!st_base_sp && (dp.gpr_write & (UINT64_C(1) << 29u))) { ok_jk = false; break; }
        }
        if (!ok_jk || k == UINT32_MAX || rd_dst == rn_ld || rd_dst == st_rn) continue;
        /* Verify `rd_dst` is completely unused across [i+1 .. k-1] and is not read at `i`. */
        uint64_t dmask = UINT64_C(1) << rd_dst;
        bool d_clean = true;
        for (uint32_t p = i + 1u; p < k; ++p) {
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            InsnDesc dp = describe_insn(wp, dynamic_sp);
            if ((dp.gpr_read | dp.gpr_write) & dmask) { d_clean = false; break; }
        }
        if (!d_clean) continue;
        code[i] = (code[i] & ~0x1fu) | rd_dst;
        code[j] = (code[j] & ~0x1fu) | rd_dst;
    }

    if (prologue && prologue_len > 0u && nw > 0u && !is_br_target[0] && !has_reloc[0] && !dynamic_sp) {
        for (uint32_t p = 0; p < prologue_len; ++p) {
            uint32_t wp = prologue[p];
            if (is_nop(wp)) continue;
            InsnDesc dp = describe_insn(wp, false);
            /* An argument move or the next indirect piece can reuse the
             * register that held an earlier parameter. */
            if (dp.gpr_write) {
                for (unsigned k = 0; k < MAX_SLOTS; ++k)
                    if (slots[k].valid && (dp.gpr_write & (UINT64_C(1) << slots[k].src_reg)))
                        slots[k].valid = false;
                for (uint64_t wr = dp.gpr_write; wr; wr &= wr - 1)
                    reg_vid[__builtin_ctzll(wr)] = 0;
            }
            if (!dp.mem_store || !dp.mem_known || !dp.mem_base_sp || dp.mem_off < 0) continue;
            for (unsigned k = 0; k < MAX_SLOTS; ++k)
                if (slots[k].valid && dp.mem_off < slots[k].off + slots[k].size &&
                    slots[k].off < dp.mem_off + dp.mem_size) slots[k].valid = false;
            for (unsigned k = 0; k < MAX_FP_SLOTS; ++k)
                if (fp_slots[k].valid && dp.mem_off < fp_slots[k].off + fp_slots[k].size &&
                    fp_slots[k].off < dp.mem_off + dp.mem_size) fp_slots[k].valid = false;
            if ((wp & 0x3fc00000u) == 0x39000000u) {
                uint32_t rt = bits(wp, 4, 0);
                if (rt < 29u || rt == 30u || rt == 31u) {
                    if (rt != 31u && reg_vid[rt] == 0u) reg_vid[rt] = next_vid++;
                    uint32_t pick = MAX_SLOTS;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (!slots[s].valid) { pick = s; break; }
                    }
                    if (pick == MAX_SLOTS) { pick = next_evict; next_evict = (next_evict + 1u) % MAX_SLOTS; }
                    slots[pick] = (GprSlot){
                        .valid = true, .base_sp = true, .off = dp.mem_off, .size = dp.mem_size,
                        .src_reg = rt, .vid = (rt == 31u) ? 1u : (dp.mem_size == 8u ? reg_vid[rt] : 0u),
                    };
                }
            } else if ((wp & 0x7fc00000u) == 0x29000000u) {
                uint32_t rt1 = bits(wp, 4, 0), rt2 = bits(wp, 14, 10);
                uint32_t hsz = dp.mem_size / 2u;
                for (uint32_t half = 0; half < 2u; ++half) {
                    uint32_t hr = half ? rt2 : rt1;
                    if (hr >= 29u && hr != 30u && hr != 31u) continue;
                    if (hr != 31u && reg_vid[hr] == 0u) reg_vid[hr] = next_vid++;
                    uint32_t pick = MAX_SLOTS;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (!slots[s].valid) { pick = s; break; }
                    }
                    if (pick == MAX_SLOTS) { pick = next_evict; next_evict = (next_evict + 1u) % MAX_SLOTS; }
                    slots[pick] = (GprSlot){
                        .valid = true, .base_sp = true, .off = dp.mem_off + (int64_t)(half * hsz),
                        .size = hsz, .src_reg = hr,
                        .vid = (hr == 31u) ? 1u : (hsz == 8u ? reg_vid[hr] : 0u),
                    };
                }
            } else if ((wp & 0x3fc00000u) == 0x3d000000u &&
                       (bits(wp, 31, 30) == 2u || bits(wp, 31, 30) == 3u)) {
                uint32_t vt = bits(wp, 4, 0);
                uint32_t fpick = MAX_FP_SLOTS;
                for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                    if (!fp_slots[s].valid) { fpick = s; break; }
                }
                if (fpick == MAX_FP_SLOTS) { fpick = fp_next_evict; fp_next_evict = (fp_next_evict + 1u) % MAX_FP_SLOTS; }
                fp_slots[fpick] = (FpSlot){true, true, dp.mem_off, dp.mem_size, vt};
            }
        }
    }

    /* A run of labels, branches, or relocations needs only one reset,
     * just before the next instruction that consults the tables. */
    bool reset = false;
    for (uint32_t i = 0; i < nw; ++i) {
        uint32_t w = code[i];
        if (is_br_target[i]) reset = true;
        if (has_reloc[i]) {
            /* Safe relocated single-GPR defs (adrp, add imm, 64-bit non-SP ldr)
             * cannot modify stack memory, branch, or touch sp. Invalidate only rd
             * so live stack-slot forwarding survives across global/GOT loads. */
            if (!reset) {
                bool is_adrp_r = (w & 0x9f000000u) == 0x90000000u;
                bool is_add_r = (w & 0xff800000u) == 0x91000000u && bits(w, 9, 5) != 31u;
                bool is_ldr_r = (w & 0xffc00000u) == 0xf9400000u && bits(w, 9, 5) != 31u;
                uint32_t rd = bits(w, 4, 0);
                if ((is_adrp_r || is_add_r || is_ldr_r) && rd < 31u && rd != 29u) {
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].src_reg == rd && slots[s].vid == 0u)
                            slots[s].valid = false;
                        if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rd)
                            slots[s].src_valid = false;
                    }
                    for (uint32_t r = 0; r < 31u; ++r) {
                        if (reg_src[r].valid && reg_src[r].base == rd) reg_src[r].valid = false;
                    }
                    ptrs[rd].valid = false;
                    cvalid[rd] = false;
                    reg_vid[rd] = 0u;
                    reg_src[rd].valid = false;
                    zext8_mask &= ~(1u << rd);
                    continue;
                }
            }
            reset = true;
            continue;
        }
        if (is_nop(w) || is_cond_branch(w)) continue;
        if (is_bl(w) || is_br(w) || is_b(w) || is_ret(w) || is_brk(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            reset = true;
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier || d.writes_sp) {
            reset = true;
            continue;
        }
        if (reset) {
            memset(slots, 0, sizeof(slots));
            memset(fp_slots, 0, sizeof(fp_slots));
            memset(reg_src, 0, sizeof(reg_src));
            memset(ptrs, 0, sizeof(ptrs));
            memset(cvalid, 0, sizeof(cvalid));
            memset(reg_vid, 0, sizeof(reg_vid));
            reg_vid[31] = 1u;
            zext8_mask = (1u << 31);
            reset = false;
        }

        /* Track `add/sub rd, sp/x29/#ptr, #imm` and `mov rd, ptr` for non-aliasing frame accesses. */
        if ((w & 0xff800000u) == 0x91000000u || (w & 0xff800000u) == 0xd1000000u) {
            bool is_sub = (w & 0xff800000u) == 0xd1000000u;
            uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
            int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
            if (is_sub) imm = -imm;
            if (rd < 29u) {
                if (rn == 31u && !dynamic_sp) {
                    ptrs[rd] = (FramePtr){true, true, imm};
                } else if (rn == 29u) {
                    ptrs[rd] = (FramePtr){true, false, imm};
                } else if (rn < 29u && ptrs[rn].valid) {
                    ptrs[rd] = (FramePtr){true, ptrs[rn].base_sp, ptrs[rn].off + imm};
                } else {
                    ptrs[rd].valid = false;
                }
                cvalid[rd] = false;
                reg_vid[rd] = 0u;
                reg_src[rd].valid = false;
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].src_reg == rd && slots[s].vid == 0u)
                        slots[s].valid = false;
                    if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rd)
                        slots[s].src_valid = false;
                }
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (reg_src[r].valid && reg_src[r].base == rd) reg_src[r].valid = false;
                }
                zext8_mask &= ~(1u << rd);
                continue;
            }
        }
        {
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(w, &m64, &mrd, &mrn) && m64 && mrd < 29u && mrn < 29u && ptrs[mrn].valid) {
                ptrs[mrd] = ptrs[mrn];
                cvalid[mrd] = false;
                reg_vid[mrd] = reg_vid[mrn];
                reg_src[mrd] = reg_src[mrn];
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].src_reg == mrd && slots[s].vid == 0u)
                        slots[s].valid = false;
                    if (slots[s].valid && slots[s].src_valid && slots[s].src_base == mrd)
                        slots[s].src_valid = false;
                }
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (reg_src[r].valid && reg_src[r].base == mrd) reg_src[r].valid = false;
                }
                zext8_mask &= ~(1u << mrd);
                continue;
            }
        }

        /* Single GPR unsigned-offset, unscaled, or const-register UXTX load/store (exclude signed loads opc >= 2). */
        bool is_gpr_uimm = (w & 0x3f800000u) == 0x39000000u;
        bool is_gpr_unsc = (w & 0x3f200c00u) == 0x38000000u;
        bool is_gpr_reg = (w & 0x3f20fc00u) == 0x38206800u;
        bool eff_known = d.mem_known;
        bool eff_base_sp = d.mem_base_sp;
        int64_t eff_off = d.mem_off;
        uint32_t eff_size = d.mem_size;
        if ((is_gpr_uimm || is_gpr_unsc) && !eff_known) {
            uint32_t rn = bits(w, 9, 5);
            if (rn < 29u && ptrs[rn].valid) {
                uint32_t sz_bits = bits(w, 31, 30);
                uint32_t sz = 1u << sz_bits;
                int64_t raw_off = is_gpr_uimm
                    ? (int64_t)bits(w, 21, 10) * (int64_t)sz
                    : (int64_t)((int32_t)(w << 11) >> 23);
                eff_known = true;
                eff_base_sp = ptrs[rn].base_sp;
                eff_off = ptrs[rn].off + raw_off;
                eff_size = sz;
            }
        } else if (is_gpr_reg && !eff_known) {
            uint32_t rn = bits(w, 9, 5), rm = bits(w, 20, 16);
            if (rm < 31u && cvalid[rm]) {
                int64_t roff = (int64_t)cval[rm];
                if (roff >= -16777216 && roff <= 16777216) {
                    uint32_t sz = 1u << bits(w, 31, 30);
                    if (rn == 31u && !dynamic_sp) {
                        eff_known = true;
                        eff_base_sp = true;
                        eff_off = roff;
                        eff_size = sz;
                    } else if (rn == 29u) {
                        eff_known = true;
                        eff_base_sp = false;
                        eff_off = roff;
                        eff_size = sz;
                    } else if (rn < 29u && ptrs[rn].valid) {
                        eff_known = true;
                        eff_base_sp = ptrs[rn].base_sp;
                        eff_off = ptrs[rn].off + roff;
                        eff_size = sz;
                    }
                }
            }
        }
        if ((is_gpr_uimm || is_gpr_unsc || is_gpr_reg) && eff_known &&
            (eff_size == 1u || eff_size == 2u || eff_size == 4u || eff_size == 8u)) {
            uint32_t opc = bits(w, 23, 22);
            uint32_t rt = bits(w, 4, 0);
            if (d.mem_store && opc == 0u) {
                /* Redundant store elimination: if [eff_base_sp, eff_off, eff_size] already holds the
                 * exact same value id (e.g. A -> B -> A round-trip stack copies), this store is a no-op. */
                bool redundant = false;
                uint32_t rt_vid = (rt == 31u) ? 1u : (rt < 31u ? reg_vid[rt] : 0u);
                if (eff_size == 8u && rt_vid != 0u) {
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].base_sp == eff_base_sp &&
                            slots[s].off == eff_off && slots[s].size == eff_size &&
                            slots[s].vid == rt_vid) {
                            redundant = true;
                            break;
                        }
                    }
                } else if (rt == 31u) {
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].base_sp == eff_base_sp &&
                            slots[s].off == eff_off && slots[s].size == eff_size &&
                            slots[s].vid == 1u) {
                            redundant = true;
                            break;
                        }
                    }
                }
                if (redundant) {
                    code[i] = NOP_WORD;
                    /* If the immediately preceding non-NOP load only fed this redundant store
                     * (its dest reg is killed before any read in the same block), drop it too. */
                    if (rt < 29u && rt != 18u) {
                        uint64_t rtm = UINT64_C(1) << rt;
                        uint32_t ld_idx = UINT32_MAX;
                        for (uint32_t k = i; k > 0u;) {
                            k--;
                            if (is_br_target[k + 1u] || has_reloc[k]) break;
                            if (is_nop(code[k])) continue;
                            uint32_t wk = code[k];
                            bool lk_uimm = (wk & 0x3fc00000u) == 0x39400000u;
                            bool lk_unsc = (wk & 0x3fe00c00u) == 0x38400000u;
                            if ((lk_uimm || lk_unsc) && bits(wk, 4, 0) == rt &&
                                (bits(wk, 9, 5) == 31u || bits(wk, 9, 5) == 29u))
                                ld_idx = k;
                            break;
                        }
                        if (ld_idx != UINT32_MAX) {
                            bool dead = false;
                            for (uint32_t m = i + 1u, seen = 0u; m < nw && seen < 12u; ++m) {
                                if (is_br_target[m] || has_reloc[m]) break;
                                uint32_t wm = code[m];
                                if (is_nop(wm)) continue;
                                seen++;
                                if (is_bl(wm) || is_ret(wm) || is_brk(wm)) {
                                    if (rt >= 9u && rt <= 17u) dead = true;
                                    break;
                                }
                                if (is_b(wm) || is_br(wm) || is_cond_branch(wm)) break;
                                InsnDesc dm = describe_insn(wm, dynamic_sp);
                                if (dm.barrier) break;
                                if (dm.gpr_read & rtm) break;
                                if (dm.gpr_write & rtm) { dead = true; break; }
                            }
                            if (dead) {
                                code[ld_idx] = NOP_WORD;
                                reg_vid[rt] = 0u;
                                cvalid[rt] = false;
                                ptrs[rt].valid = false;
                                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                                    if (slots[s].valid && slots[s].src_reg == rt && slots[s].vid == 0u)
                                        slots[s].valid = false;
                                }
                            }
                        }
                    }
                    continue;
                }
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].base_sp == eff_base_sp &&
                        eff_off < slots[s].off + (int64_t)slots[s].size &&
                        slots[s].off < eff_off + (int64_t)eff_size)
                        slots[s].valid = false;
                }
                if (rt < 29u || rt == 30u || rt == 31u) {
                    uint32_t pick = MAX_SLOTS;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (!slots[s].valid) { pick = s; break; }
                    }
                    if (pick == MAX_SLOTS) {
                        pick = next_evict;
                        next_evict = (next_evict + 1u) % MAX_SLOTS;
                    }
                    if (rt != 31u && reg_vid[rt] == 0u) {
                        reg_vid[rt] = next_vid++;
                        if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                    }
                    bool st_src_ok = (rt < 31u && eff_size == 8u && reg_src[rt].valid &&
                                      reg_src[rt].size == 8u && have_home &&
                                      eff_base_sp && eff_off >= 0 &&
                                      eff_off + (int64_t)eff_size <= (int64_t)fb);
                    if (st_src_ok) {
                        for (uint32_t k = 0; k < eff_size; ++k) {
                            if (unsafe_mask[(uint32_t)eff_off + k]) { st_src_ok = false; break; }
                        }
                    }
                    slots[pick] = (GprSlot){
                        .valid = true,
                        .base_sp = eff_base_sp,
                        .off = eff_off,
                        .size = eff_size,
                        .src_reg = rt,
                        .vid = (rt == 31u) ? 1u : reg_vid[rt],
                        .src_valid = st_src_ok,
                        .src_base = st_src_ok ? reg_src[rt].base : 31u,
                        .src_off = st_src_ok ? reg_src[rt].off : 0,
                    };
                    for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                        if (fp_slots[s].valid && fp_slots[s].base_sp == eff_base_sp &&
                            eff_off < fp_slots[s].off + (int64_t)fp_slots[s].size &&
                            fp_slots[s].off < eff_off + (int64_t)eff_size)
                            fp_slots[s].valid = false;
                    }
                }
                continue;
            }
            if (d.mem_load && opc == 1u && rt < 31u) {
                bool forwarded = false;
                uint32_t sr = 0;
                uint32_t svid = 0;
                uint32_t sz = eff_size;
                RegSrc fsrc = {0};
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].base_sp == eff_base_sp &&
                        slots[s].off == eff_off && slots[s].size == sz) {
                        svid = slots[s].vid;
                        if (slots[s].src_valid)
                            fsrc = (RegSrc){true, slots[s].src_base, slots[s].src_off, sz};
                        if (slots[s].src_reg == 31u) {
                            sr = 31u;
                            forwarded = true;
                        } else if (slots[s].src_reg < 31u &&
                                   (svid == 0u || reg_vid[slots[s].src_reg] == svid)) {
                            sr = slots[s].src_reg;
                            forwarded = true;
                        } else if (svid != 0u) {
                            /* Check any live GPR carrying the same value id (slot-to-slot alias). */
                            for (uint32_t r = 0; r < 31u; ++r) {
                                if (r == 29u) continue;
                                if (reg_vid[r] == svid) {
                                    sr = r;
                                    forwarded = true;
                                    break;
                                }
                            }
                        }
                        break;
                    }
                }
                if (!fsrc.valid && svid != 0u && sz == 8u) {
                    for (uint32_t s2 = 0; s2 < MAX_SLOTS; ++s2) {
                        if (slots[s2].valid && slots[s2].vid == svid && slots[s2].src_valid) {
                            fsrc = (RegSrc){true, slots[s2].src_base, slots[s2].src_off, 8u};
                            break;
                        }
                    }
                }
                if (forwarded) {
                    bool sr_zext8 = (zext8_mask & (1u << sr)) != 0;
                    bool is_nop_fwd = false;
                    if (sr == 31u) {
                        code[i] = (sz == 8u) ? (0xd2800000u | rt) : (0x52800000u | rt);
                        zext8_mask |= 1u << rt;
                    } else if (sz == 8u) {
                        if (sr == rt) {
                            code[i] = NOP_WORD;
                            is_nop_fwd = true;
                        } else {
                            code[i] = 0xaa0003e0u | (sr << 16) | rt;
                            if (sr_zext8) zext8_mask |= 1u << rt;
                            else zext8_mask &= ~(1u << rt);
                            if (sr < 29u) ptrs[rt] = ptrs[sr];
                            else ptrs[rt].valid = false;
                        }
                    } else if (sz == 4u) {
                        code[i] = 0x2a0003e0u | (sr << 16) | rt;
                        if (sr_zext8) zext8_mask |= 1u << rt;
                        else zext8_mask &= ~(1u << rt);
                        ptrs[rt].valid = false;
                    } else if (sz == 2u) {
                        code[i] = 0x53003c00u | (sr << 5) | rt;
                        zext8_mask &= ~(1u << rt);
                        ptrs[rt].valid = false;
                    } else { /* sz == 1 */
                        if (sr_zext8) {
                            if (sr == rt) {
                                code[i] = NOP_WORD;
                                is_nop_fwd = true;
                            } else {
                                code[i] = 0x2a0003e0u | (sr << 16) | rt;
                            }
                        } else {
                            code[i] = 0x53001c00u | (sr << 5) | rt;
                        }
                        zext8_mask |= 1u << rt;
                        ptrs[rt].valid = false;
                    }
                    if (!is_nop_fwd) {
                        if (sr == 31u) {
                            cval[rt] = 0u;
                            cvalid[rt] = true;
                        } else if (sz == 8u && sr < 31u && cvalid[sr]) {
                            cval[rt] = cval[sr];
                            cvalid[rt] = true;
                        } else {
                            cvalid[rt] = false;
                        }
                        for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                            if (slots[s].valid && slots[s].src_reg == rt && slots[s].vid == 0u)
                                slots[s].valid = false;
                            if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rt)
                                slots[s].src_valid = false;
                        }
                        for (uint32_t r = 0; r < 31u; ++r) {
                            if (reg_src[r].valid && reg_src[r].base == rt) reg_src[r].valid = false;
                        }
                    }
                    reg_vid[rt] = (sr == 31u) ? 1u : (sz == 8u ? svid : 0u);
                    reg_src[rt] = (sz == 8u) ? fsrc : (RegSrc){0};
                    continue;
                }
                /* Sub-word extraction forwarding: narrow load strictly inside a wider
                 * tracked store (e.g. `strh w17, [sp,#x]; ldrb w3, [sp,#x+1]`) avoids
                 * partial-store STLF replay stalls via 1-cycle ubfx/mov. */
                if (sz < 8u && eff_size == sz) {
                    uint32_t sub_sr = 32u, sub_ssz = 0u, sub_boff = 0u;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (!slots[s].valid || slots[s].base_sp != eff_base_sp) continue;
                        if (slots[s].size <= sz || (slots[s].size != 2u && slots[s].size != 4u && slots[s].size != 8u))
                            continue;
                        if (eff_off < slots[s].off || eff_off + (int64_t)sz > slots[s].off + (int64_t)slots[s].size)
                            continue;
                        uint32_t cand_sr = 32u;
                        uint32_t cvid = slots[s].vid;
                        if (slots[s].src_reg == 31u) {
                            cand_sr = 31u;
                        } else if (slots[s].src_reg < 31u &&
                                   (cvid == 0u || reg_vid[slots[s].src_reg] == cvid)) {
                            cand_sr = slots[s].src_reg;
                        } else if (cvid != 0u) {
                            for (uint32_t r = 0; r < 31u; ++r) {
                                if (r == 29u) continue;
                                if (reg_vid[r] == cvid) { cand_sr = r; break; }
                            }
                        }
                        if (cand_sr <= 31u) {
                            sub_sr = cand_sr;
                            sub_ssz = slots[s].size;
                            sub_boff = (uint32_t)(eff_off - slots[s].off) * 8u;
                            break;
                        }
                    }
                    if (sub_sr <= 31u) {
                        /* If a narrow load into sub_sr at byte 0 immediately precedes a narrow load
                         * into a different register from a higher byte of the same slot (e.g.
                         * `strh w17, [sp,#x]; ldrb w17, [sp,#x]; ldrb w3, [sp,#x+1]`), swap them
                         * so the higher byte is extracted before sub_sr is truncated. */
                        if (sub_sr == rt && sub_boff == 0u && i + 1u < nw &&
                            !is_br_target[i + 1u] && !has_reloc[i + 1u]) {
                            uint32_t wn = code[i + 1u];
                            if ((wn & 0x3fc00000u) == 0x39400000u) {
                                uint32_t nsz = 1u << bits(wn, 31, 30);
                                uint32_t nrt = bits(wn, 4, 0), nrn = bits(wn, 9, 5);
                                if (nsz < 8u && nrt < 31u && nrt != rt && nrn == 31u && !dynamic_sp) {
                                    int64_t noff = (int64_t)bits(wn, 21, 10) * (int64_t)nsz;
                                    if (noff >= eff_off + (int64_t)sz && noff + (int64_t)nsz <= eff_off + 8) {
                                        code[i] = wn;
                                        code[i + 1u] = w;
                                        i--;
                                        continue;
                                    }
                                }
                            }
                        }
                        uint32_t bw = sz * 8u;
                        if (sub_sr == 31u) {
                            code[i] = 0x52800000u | rt;
                        } else if (sub_boff == 0u && sz == 1u && (zext8_mask & (1u << sub_sr))) {
                            code[i] = (sub_sr == rt) ? NOP_WORD : (0x2a0003e0u | (sub_sr << 16) | rt);
                        } else if (sub_boff == 0u && sz == 4u) {
                            code[i] = 0x2a0003e0u | (sub_sr << 16) | rt;
                        } else if (sub_boff + bw <= 32u && sub_ssz <= 8u) {
                            code[i] = 0x53000000u | (sub_boff << 16) | ((sub_boff + bw - 1u) << 10) |
                                      (sub_sr << 5) | rt;
                        } else {
                            code[i] = 0xd3400000u | (sub_boff << 16) | ((sub_boff + bw - 1u) << 10) |
                                      (sub_sr << 5) | rt;
                        }
                        if (code[i] != NOP_WORD) {
                            cvalid[rt] = false;
                            ptrs[rt].valid = false;
                            reg_vid[rt] = 0u;
                            reg_src[rt].valid = false;
                            if (sz == 1u || sub_sr == 31u) zext8_mask |= 1u << rt;
                            else zext8_mask &= ~(1u << rt);
                            for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                                if (slots[s].valid && slots[s].src_reg == rt && slots[s].vid == 0u)
                                    slots[s].valid = false;
                                if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rt)
                                    slots[s].src_valid = false;
                            }
                            for (uint32_t r = 0; r < 31u; ++r) {
                                if (reg_src[r].valid && reg_src[r].base == rt) reg_src[r].valid = false;
                            }
                        }
                        continue;
                    }
                }
                if (!forwarded) {
                    for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                        if (fp_slots[s].valid && fp_slots[s].base_sp == eff_base_sp &&
                            fp_slots[s].off == eff_off && fp_slots[s].size == sz &&
                            (sz == 8u || sz == 4u)) {
                            /* Forward FP-stored frame slot directly to GPR via fmov xD/wD, dS/sS. */
                            uint32_t fsr = fp_slots[s].fp_reg;
                            code[i] = (sz == 8u ? 0x9e660000u : 0x1e260000u) | (fsr << 5) | rt;
                            if (sz == 8u) reg_vid[rt] = next_vid++;
                            else reg_vid[rt] = 0u;
                            if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                            reg_src[rt].valid = false;
                            ptrs[rt].valid = false;
                            cvalid[rt] = false;
                            zext8_mask &= ~(1u << rt);
                            for (uint32_t gs = 0; gs < MAX_SLOTS; ++gs) {
                                if (slots[gs].valid && slots[gs].src_reg == rt && slots[gs].vid == 0u)
                                    slots[gs].valid = false;
                                if (slots[gs].valid && slots[gs].src_valid && slots[gs].src_base == rt)
                                    slots[gs].src_valid = false;
                            }
                            for (uint32_t r = 0; r < 31u; ++r) {
                                if (reg_src[r].valid && reg_src[r].base == rt) reg_src[r].valid = false;
                            }
                            forwarded = true;
                            break;
                        }
                    }
                    if (forwarded) continue;
                }
                if (bypass_src && !forwarded && sz == 8u && fsrc.valid && fsrc.base < 29u && fsrc.base != 18u &&
                    fsrc.off >= 0 && (fsrc.off & 7) == 0 && fsrc.off / 8 <= 0xfff) {
                    /* Bypass frame copy buffer and read directly from unmodified source base. */
                    code[i] = 0xf9400000u | ((uint32_t)(fsrc.off / 8) << 10) | (fsrc.base << 5) | rt;
                }
                if (sz == 8u) {
                    reg_vid[rt] = svid ? svid : next_vid++;
                    if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                } else {
                    reg_vid[rt] = 0u;
                }
                reg_src[rt] = (sz == 8u) ? fsrc : (RegSrc){0};
                ptrs[rt].valid = false;
                cvalid[rt] = false;
                if (sz == 1u) zext8_mask |= 1u << rt;
                else zext8_mask &= ~(1u << rt);
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].src_reg == rt && slots[s].vid == 0u)
                        slots[s].valid = false;
                    if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rt)
                        slots[s].src_valid = false;
                }
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (reg_src[r].valid && reg_src[r].base == rt) reg_src[r].valid = false;
                }
                /* Record loaded frame slot for subsequent same-BB load-to-load reuse. */
                if (rt < 29u && rt != 18u) {
                    uint32_t pick = MAX_SLOTS;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].base_sp == eff_base_sp &&
                            slots[s].off == eff_off && slots[s].size == sz) { pick = s; break; }
                    }
                    if (pick == MAX_SLOTS) {
                        for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                            if (!slots[s].valid) { pick = s; break; }
                        }
                    }
                    if (pick == MAX_SLOTS) {
                        pick = next_evict;
                        next_evict = (next_evict + 1u) % MAX_SLOTS;
                    }
                    if (reg_vid[rt] == 0u) {
                        reg_vid[rt] = next_vid++;
                        if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                    }
                    slots[pick] = (GprSlot){
                        .valid = true,
                        .base_sp = eff_base_sp,
                        .off = eff_off,
                        .size = sz,
                        .src_reg = rt,
                        .vid = reg_vid[rt],
                        .src_valid = fsrc.valid,
                        .src_base = fsrc.base,
                        .src_off = fsrc.off,
                    };
                }
                continue;
            }
        }

        /* Non-frame 64-bit GPR unsigned-offset load: reuse matching live reg_src
         * (eliminates duplicate loads like `ldr x20, [x1]; ldr x0, [x1]`) and
         * record reg_src for home-copy source forwarding. */
        if ((w & 0xffc00000u) == 0xf9400000u && !eff_known) {
            uint32_t rt = bits(w, 4, 0), rn = bits(w, 9, 5);
            int64_t off = (int64_t)bits(w, 21, 10) * 8;
            if (rt < 31u && rt != 29u && rn < 29u && rn != 18u && !ptrs[rn].valid) {
                uint32_t dup_r = 32u;
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (r == 29u || r == 18u) continue;
                    if (reg_src[r].valid && reg_src[r].base == rn &&
                        reg_src[r].off == off && reg_src[r].size == 8u) {
                        dup_r = r;
                        break;
                    }
                }
                if (dup_r < 31u) {
                    if (dup_r == rt) {
                        code[i] = NOP_WORD;
                        continue;
                    }
                    code[i] = 0xaa0003e0u | (dup_r << 16) | rt;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].src_reg == rt && slots[s].vid == 0u)
                            slots[s].valid = false;
                        if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rt)
                            slots[s].src_valid = false;
                    }
                    for (uint32_t r = 0; r < 31u; ++r) {
                        if (r != rt && reg_src[r].valid && reg_src[r].base == rt)
                            reg_src[r].valid = false;
                    }
                    reg_src[rt] = (dup_r != rt && reg_src[dup_r].base != rt)
                        ? reg_src[dup_r] : (RegSrc){0};
                    reg_vid[rt] = reg_vid[dup_r];
                    ptrs[rt].valid = false;
                    cvalid[rt] = cvalid[dup_r];
                    cval[rt] = cval[dup_r];
                    if (zext8_mask & (1u << dup_r)) zext8_mask |= 1u << rt;
                    else zext8_mask &= ~(1u << rt);
                    continue;
                }
                if (rt != rn) {
                    reg_src[rt] = (RegSrc){true, rn, off, 8u};
                } else {
                    reg_src[rt].valid = false;
                }
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].src_reg == rt && slots[s].vid == 0u)
                        slots[s].valid = false;
                    if (slots[s].valid && slots[s].src_valid && slots[s].src_base == rt)
                        slots[s].src_valid = false;
                }
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (r != rt && reg_src[r].valid && reg_src[r].base == rt) reg_src[r].valid = false;
                }
                reg_vid[rt] = next_vid++;
                if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                ptrs[rt].valid = false;
                cvalid[rt] = false;
                zext8_mask &= ~(1u << rt);
                continue;
            }
        }

        /* FP scalar load (d/s unsigned-offset or unscaled): forward from home copy source,
         * matching GPR slot via fmov, or matching FP slot via fmov. */
        {
            bool is_fp_uimm = (w & 0x3fc00000u) == 0x3d400000u;
            bool is_fp_unsc = (w & 0x3fe00c00u) == 0x3c400000u;
            uint32_t sz_bits = bits(w, 31, 30);
            if ((is_fp_uimm || is_fp_unsc) && (sz_bits == 2u || sz_bits == 3u)) {
                uint32_t fsz = 1u << sz_bits;
                uint32_t vt = bits(w, 4, 0);
                uint32_t rn = bits(w, 9, 5);
                bool fknown = d.mem_known, fbase_sp = d.mem_base_sp;
                int64_t foff = d.mem_off;
                if (!fknown && rn < 29u && ptrs[rn].valid) {
                    fknown = true;
                    fbase_sp = ptrs[rn].base_sp;
                    foff = ptrs[rn].off + (is_fp_uimm
                        ? (int64_t)bits(w, 21, 10) * (int64_t)fsz
                        : (int64_t)((int32_t)(w << 11) >> 23));
                }
                if (fknown) {
                    bool handled = false;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (!slots[s].valid || slots[s].base_sp != fbase_sp ||
                            slots[s].off != foff || slots[s].size != fsz)
                            continue;
                        if (fsz == 8u && slots[s].src_valid && slots[s].src_off >= 0 &&
                            (slots[s].src_off % 8) == 0 && slots[s].src_off / 8 <= 0xfff) {
                            /* Forward directly to unmodified non-frame source pointer! */
                            code[i] = 0xfd400000u | ((uint32_t)(slots[s].src_off / 8) << 10) |
                                      (slots[s].src_base << 5) | vt;
                            handled = true;
                        } else {
                            uint32_t svid = slots[s].vid;
                            if (fsz == 8u && svid != 0u) {
                                for (uint32_t s2 = 0; s2 < MAX_SLOTS; ++s2) {
                                    if (slots[s2].valid && slots[s2].vid == svid &&
                                        slots[s2].src_valid && slots[s2].src_off >= 0 &&
                                        (slots[s2].src_off % 8) == 0 && slots[s2].src_off / 8 <= 0xfff) {
                                        code[i] = 0xfd400000u | ((uint32_t)(slots[s2].src_off / 8) << 10) |
                                                  (slots[s2].src_base << 5) | vt;
                                        handled = true;
                                        break;
                                    }
                                }
                            }
                            if (!handled) {
                                uint32_t sr = 32u;
                                if (slots[s].src_reg == 31u) sr = 31u;
                                else if (slots[s].src_reg < 31u &&
                                         (svid == 0u || reg_vid[slots[s].src_reg] == svid))
                                    sr = slots[s].src_reg;
                                else if (svid != 0u) {
                                    for (uint32_t r = 0; r < 31u; ++r) {
                                        if (r != 29u && reg_vid[r] == svid) { sr = r; break; }
                                    }
                                }
                                if (sr < 31u && fsz == 8u && reg_src[sr].valid &&
                                    reg_src[sr].size == 8u && reg_src[sr].off >= 0 &&
                                    (reg_src[sr].off % 8) == 0 && reg_src[sr].off / 8 <= 0xfff) {
                                    code[i] = 0xfd400000u | ((uint32_t)(reg_src[sr].off / 8) << 10) |
                                              (reg_src[sr].base << 5) | vt;
                                    handled = true;
                                } else if (sr <= 31u) {
                                    code[i] = (fsz == 8u ? 0x9e670000u : 0x1e270000u) | (sr << 5) | vt;
                                    handled = true;
                                }
                            }
                        }
                        break;
                    }
                    if (!handled) {
                        for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                            if (fp_slots[s].valid && fp_slots[s].base_sp == fbase_sp &&
                                fp_slots[s].off == foff && fp_slots[s].size == fsz) {
                                uint32_t fsr = fp_slots[s].fp_reg;
                                if (fsr == vt) code[i] = NOP_WORD;
                                else code[i] = (fsz == 8u ? 0x1e604000u : 0x1e204000u) | (fsr << 5) | vt;
                                handled = true;
                                break;
                            }
                        }
                    }
                    for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                        if (fp_slots[s].valid && fp_slots[s].fp_reg == vt)
                            fp_slots[s].valid = false;
                    }
                    uint32_t fpick = MAX_FP_SLOTS;
                    for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                        if (!fp_slots[s].valid) { fpick = s; break; }
                    }
                    if (fpick == MAX_FP_SLOTS) {
                        fpick = fp_next_evict;
                        fp_next_evict = (fp_next_evict + 1u) % MAX_FP_SLOTS;
                    }
                    fp_slots[fpick] = (FpSlot){true, fbase_sp, foff, fsz, vt};
                    continue;
                }
            }
            bool is_fp_suimm = (w & 0x3fc00000u) == 0x3d000000u;
            bool is_fp_sunsc = (w & 0x3fe00c00u) == 0x3c000000u;
            if ((is_fp_suimm || is_fp_sunsc) && (sz_bits == 2u || sz_bits == 3u)) {
                uint32_t fsz = 1u << sz_bits;
                uint32_t vt = bits(w, 4, 0);
                uint32_t rn = bits(w, 9, 5);
                bool fknown = d.mem_known, fbase_sp = d.mem_base_sp;
                int64_t foff = d.mem_off;
                if (!fknown && rn < 29u && ptrs[rn].valid) {
                    fknown = true;
                    fbase_sp = ptrs[rn].base_sp;
                    foff = ptrs[rn].off + (is_fp_suimm
                        ? (int64_t)bits(w, 21, 10) * (int64_t)fsz
                        : (int64_t)((int32_t)(w << 11) >> 23));
                }
                if (fknown) {
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].base_sp == fbase_sp &&
                            foff < slots[s].off + (int64_t)slots[s].size &&
                            slots[s].off < foff + (int64_t)fsz)
                            slots[s].valid = false;
                    }
                    for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                        if (fp_slots[s].valid && fp_slots[s].base_sp == fbase_sp &&
                            foff < fp_slots[s].off + (int64_t)fp_slots[s].size &&
                            fp_slots[s].off < foff + (int64_t)fsz)
                            fp_slots[s].valid = false;
                    }
                    uint32_t fpick = MAX_FP_SLOTS;
                    for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                        if (!fp_slots[s].valid) { fpick = s; break; }
                    }
                    if (fpick == MAX_FP_SLOTS) {
                        fpick = fp_next_evict;
                        fp_next_evict = (fp_next_evict + 1u) % MAX_FP_SLOTS;
                    }
                    fp_slots[fpick] = (FpSlot){true, fbase_sp, foff, fsz, vt};
                    continue;
                }
            }
        }

        /* LDP GP signed offset: track vids and copy sources for both halves. */
        if ((w & 0x7fc00000u) == 0x29400000u) {
            uint32_t esz = bits(w, 31, 31) ? 8u : 4u;
            uint32_t rt1 = bits(w, 4, 0), rt2 = bits(w, 14, 10), rn = bits(w, 9, 5);
            int64_t raw_off = (int64_t)((int32_t)(w << 10) >> 25) * (int64_t)esz;
            bool ldp_known = d.mem_known, ldp_base_sp = d.mem_base_sp;
            int64_t ldp_off = d.mem_off;
            if (!ldp_known && rn < 29u && ptrs[rn].valid) {
                ldp_known = true;
                ldp_base_sp = ptrs[rn].base_sp;
                ldp_off = ptrs[rn].off + raw_off;
            }
            if (rt1 < 31u && rt2 < 31u && rt1 != 29u && rt2 != 29u && rt1 != rt2) {
                uint32_t hvid[2] = {0u, 0u};
                RegSrc hsrc[2] = {{0}, {0}};
                if (ldp_known && esz == 8u) {
                    for (uint32_t half = 0; half < 2u; ++half) {
                        int64_t hoff = ldp_off + (int64_t)(half * 8u);
                        for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                            if (slots[s].valid && slots[s].base_sp == ldp_base_sp &&
                                slots[s].off == hoff && slots[s].size == 8u) {
                                hvid[half] = slots[s].vid;
                                if (slots[s].src_valid)
                                    hsrc[half] = (RegSrc){true, slots[s].src_base, slots[s].src_off, 8u};
                                break;
                            }
                        }
                        if (!hsrc[half].valid && hvid[half] != 0u) {
                            for (uint32_t s2 = 0; s2 < MAX_SLOTS; ++s2) {
                                if (slots[s2].valid && slots[s2].vid == hvid[half] &&
                                    slots[s2].src_valid) {
                                    hsrc[half] = (RegSrc){true, slots[s2].src_base, slots[s2].src_off, 8u};
                                    break;
                                }
                            }
                        }
                    }
                } else if (!ldp_known && esz == 8u && rn < 29u && rn != 18u && !ptrs[rn].valid &&
                           rt1 != rn && rt2 != rn) {
                    hsrc[0] = (RegSrc){true, rn, raw_off, 8u};
                    hsrc[1] = (RegSrc){true, rn, raw_off + 8, 8u};
                }
                if (ldp_known && esz == 8u && hvid[0] != 0u && hvid[1] != 0u &&
                    reg_vid[rt1] == hvid[0] && reg_vid[rt2] == hvid[1]) {
                    /* Both halves already live in exact destination regs: drop redundant LDP. */
                    code[i] = NOP_WORD;
                    continue;
                }
                if (bypass_src && ldp_known && esz == 8u && hsrc[0].valid && hsrc[1].valid &&
                    hsrc[0].base == hsrc[1].base && hsrc[0].base < 29u && hsrc[0].base != 18u &&
                    hsrc[1].off == hsrc[0].off + 8 && em_a64_pair_off_ok(3u, hsrc[0].off)) {
                    /* Bypass frame copy buffer and read directly from unmodified source base. */
                    uint32_t imm7 = (uint32_t)(hsrc[0].off >> 3) & 0x7fu;
                    code[i] = 0xa9400000u | (imm7 << 15) | (rt2 << 10) | (hsrc[0].base << 5) | rt1;
                }
                for (uint32_t half = 0; half < 2u; ++half) {
                    uint32_t hr = half ? rt2 : rt1;
                    if (esz == 8u) {
                        reg_vid[hr] = hvid[half] ? hvid[half] : next_vid++;
                        if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                        reg_src[hr] = hsrc[half];
                    } else {
                        reg_vid[hr] = 0u;
                        reg_src[hr].valid = false;
                    }
                    ptrs[hr].valid = false;
                    cvalid[hr] = false;
                    zext8_mask &= ~(1u << hr);
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (slots[s].valid && slots[s].src_reg == hr && slots[s].vid == 0u)
                            slots[s].valid = false;
                        if (slots[s].valid && slots[s].src_valid && slots[s].src_base == hr)
                            slots[s].src_valid = false;
                    }
                    for (uint32_t r = 0; r < 31u; ++r) {
                        if (r != rt1 && r != rt2 && reg_src[r].valid && reg_src[r].base == hr)
                            reg_src[r].valid = false;
                    }
                }
                continue;
            }
        }

        /* STP GP signed offset: eliminate redundant 64-bit pair stores, record both halves with vid & src. */
        if ((w & 0x7fc00000u) == 0x29000000u) {
            bool stp_known = d.mem_known;
            bool stp_base_sp = d.mem_base_sp;
            int64_t stp_off = d.mem_off;
            uint32_t stp_size = d.mem_size;
            if (!stp_known) {
                uint32_t rn = bits(w, 9, 5);
                if (rn < 29u && ptrs[rn].valid) {
                    uint32_t esz = bits(w, 31, 31) ? 8u : 4u;
                    stp_known = true;
                    stp_base_sp = ptrs[rn].base_sp;
                    stp_off = ptrs[rn].off + (int64_t)((int32_t)(w << 10) >> 25) * (int64_t)esz;
                    stp_size = esz * 2u;
                }
            }
            if (stp_known) {
                uint32_t rt1 = bits(w, 4, 0), rt2 = bits(w, 14, 10);
                uint32_t hsz = stp_size / 2u;
                if (hsz == 8u) {
                    uint32_t v0 = (rt1 == 31u) ? 1u : reg_vid[rt1];
                    uint32_t v1 = (rt2 == 31u) ? 1u : reg_vid[rt2];
                    if (v0 && v1) {
                        bool match0 = false, match1 = false;
                        for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                            if (!slots[s].valid || slots[s].base_sp != stp_base_sp || slots[s].size != 8u)
                                continue;
                            if (slots[s].off == stp_off && slots[s].vid == v0) match0 = true;
                            if (slots[s].off == stp_off + 8 && slots[s].vid == v1) match1 = true;
                        }
                        if (match0 && match1) {
                            code[i] = NOP_WORD;
                            continue;
                        }
                    }
                }
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                    if (slots[s].valid && slots[s].base_sp == stp_base_sp &&
                        stp_off < slots[s].off + (int64_t)slots[s].size &&
                        slots[s].off < stp_off + (int64_t)stp_size)
                        slots[s].valid = false;
                }
                for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                    if (fp_slots[s].valid && fp_slots[s].base_sp == stp_base_sp &&
                        stp_off < fp_slots[s].off + (int64_t)fp_slots[s].size &&
                        fp_slots[s].off < stp_off + (int64_t)stp_size)
                        fp_slots[s].valid = false;
                }
                for (uint32_t half = 0; half < 2u; ++half) {
                    uint32_t hr = half ? rt2 : rt1;
                    if (hr >= 29u && hr != 30u && hr != 31u) continue;
                    int64_t hoff = stp_off + (int64_t)(half * hsz);
                    if (hr != 31u && reg_vid[hr] == 0u) {
                        reg_vid[hr] = next_vid++;
                        if (next_vid == 0u) { next_vid = 2u; memset(reg_vid, 0, sizeof(reg_vid)); reg_vid[31] = 1u; }
                    }
                    bool ok_src = (hr < 31u && hsz == 8u && reg_src[hr].valid &&
                                   reg_src[hr].size == 8u && have_home && stp_base_sp &&
                                   hoff >= 0 && hoff + 8 <= (int64_t)fb);
                    if (ok_src) {
                        for (uint32_t k = 0; k < 8u; ++k) {
                            if (unsafe_mask[(uint32_t)hoff + k]) { ok_src = false; break; }
                        }
                    }
                    uint32_t pick = MAX_SLOTS;
                    for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                        if (!slots[s].valid) { pick = s; break; }
                    }
                    if (pick == MAX_SLOTS) {
                        pick = next_evict;
                        next_evict = (next_evict + 1u) % MAX_SLOTS;
                    }
                    slots[pick] = (GprSlot){
                        .valid = true,
                        .base_sp = stp_base_sp,
                        .off = hoff,
                        .size = hsz,
                        .src_reg = hr,
                        .vid = (hr == 31u) ? 1u : (hsz == 8u ? reg_vid[hr] : 0u),
                        .src_valid = ok_src,
                        .src_base = ok_src ? reg_src[hr].base : 31u,
                        .src_off = ok_src ? reg_src[hr].off : 0,
                    };
                }
                continue;
            }
        }

        /* Any other store invalidates overlapping (or all unknown) slots and copy sources. */
        if (d.mem_store) {
            bool is_safe_home_store = false;
            if (have_home && d.mem_known && d.mem_base_sp && d.mem_off >= 0 &&
                d.mem_off + (int64_t)d.mem_size <= (int64_t)fb) {
                is_safe_home_store = true;
                for (uint32_t k = 0; k < d.mem_size; ++k) {
                    if (unsafe_mask[(uint32_t)d.mem_off + k]) { is_safe_home_store = false; break; }
                }
            }
            if (!is_safe_home_store) {
                for (uint32_t s = 0; s < MAX_SLOTS; ++s) slots[s].src_valid = false;
                for (uint32_t r = 0; r < 31u; ++r) reg_src[r].valid = false;
            }
            for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                if (!slots[s].valid) continue;
                if (!d.mem_known) {
                    if (have_home && !d.reads_sp && slots[s].base_sp &&
                        slot_is_strictly_home(g_dead_fn, slots[s].off, slots[s].size,
                                              home_mask, unsafe_mask, fb))
                        continue;
                    slots[s].valid = false;
                } else if (slots[s].base_sp == d.mem_base_sp &&
                           d.mem_off < slots[s].off + (int64_t)slots[s].size &&
                           slots[s].off < d.mem_off + (int64_t)d.mem_size) {
                    slots[s].valid = false;
                }
            }
            for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                if (!fp_slots[s].valid) continue;
                if (!d.mem_known) {
                    if (have_home && !d.reads_sp && fp_slots[s].base_sp &&
                        slot_is_strictly_home(g_dead_fn, fp_slots[s].off, fp_slots[s].size,
                                              home_mask, unsafe_mask, fb))
                        continue;
                    fp_slots[s].valid = false;
                } else if (fp_slots[s].base_sp == d.mem_base_sp &&
                           d.mem_off < fp_slots[s].off + (int64_t)fp_slots[s].size &&
                           fp_slots[s].off < d.mem_off + (int64_t)d.mem_size) {
                    fp_slots[s].valid = false;
                }
            }
        }

        if (d.fpr_write) {
            for (uint32_t s = 0; s < MAX_FP_SLOTS; ++s) {
                if (fp_slots[s].valid && (d.fpr_write & (1u << fp_slots[s].fp_reg)))
                    fp_slots[s].valid = false;
            }
        }

        /* Invalidate slots and tracked frame pointers whose register is overwritten (or base x29). */
        if (d.gpr_write) {
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            bool is_m = is_mov_reg(w, &m64, &mrd, &mrn) && m64 && mrd < 31u;
            uint32_t mvid = is_m ? (mrn == 31u ? 1u : reg_vid[mrn]) : 0u;
            RegSrc msrc = (is_m && mrn < 31u && reg_src[mrn].valid &&
                           !(d.gpr_write & (UINT64_C(1) << reg_src[mrn].base)))
                ? reg_src[mrn] : (RegSrc){0};
            for (uint32_t s = 0; s < MAX_SLOTS; ++s) {
                if (!slots[s].valid) continue;
                if (slots[s].src_reg < 31u && (d.gpr_write & (UINT64_C(1) << slots[s].src_reg))) {
                    if (slots[s].vid == 0u) slots[s].valid = false;
                } else if (!slots[s].base_sp && (d.gpr_write & (UINT64_C(1) << 29u))) {
                    slots[s].valid = false;
                }
                if (slots[s].src_valid && (d.gpr_write & (UINT64_C(1) << slots[s].src_base))) {
                    slots[s].src_valid = false;
                }
            }
            for (uint32_t r = 0; r < 32u; ++r) {
                if (d.gpr_write & (UINT64_C(1) << r)) {
                    ptrs[r].valid = false;
                    if (r < 31u) {
                        reg_vid[r] = 0u;
                        reg_src[r].valid = false;
                    }
                } else if (ptrs[r].valid && !ptrs[r].base_sp && (d.gpr_write & (UINT64_C(1) << 29u))) {
                    ptrs[r].valid = false;
                }
                if (r < 31u && reg_src[r].valid && (d.gpr_write & (UINT64_C(1) << reg_src[r].base)))
                    reg_src[r].valid = false;
            }
            if (is_m) {
                reg_vid[mrd] = mvid;
                reg_src[mrd] = msrc;
            }
            zext8_mask &= ~(uint32_t)d.gpr_write;
        }

        /* Track constant GPR values for register-offset frame accesses (e.g. movz/movk x16, #off). */
        if (!track_mov_const(w, cvalid, cval)) {
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(w, &m64, &mrd, &mrn) && mrd < 31u) {
                if (mrn == 31u) {
                    cval[mrd] = 0u;
                    cvalid[mrd] = true;
                } else if (m64 && mrn < 31u && cvalid[mrn]) {
                    cval[mrd] = cval[mrn];
                    cvalid[mrd] = true;
                } else {
                    cvalid[mrd] = false;
                }
            } else if (d.gpr_write) {
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (d.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
                }
            }
        }

        /* Track newly produced zero-extended 0..255 values (cset, uxtb, and #1, ldrb, movz #0..255). */
        {
            uint32_t rd = 0, rn = 0, cond = 0, bit = 0, imm = 0;
            bool is64 = false;
            if (is_cset(w, &rd, &cond) && rd < 31u) zext8_mask |= 1u << rd;
            else if (is_uxtb(w, &rd, &rn) && rd < 31u) zext8_mask |= 1u << rd;
            else if (is_and_single_bit(w, &rd, &rn, &bit) && bit == 0u && rd < 31u) zext8_mask |= 1u << rd;
            else if (is_movz_imm16(w, &is64, &rd, &imm) && imm <= 255u && rd < 31u) zext8_mask |= 1u << rd;
            else if ((is_gpr_uimm || is_gpr_unsc || is_gpr_reg) && d.mem_load &&
                     (eff_size == 1u || d.mem_size == 1u) && bits(w, 23, 22) == 1u) {
                uint32_t lrt = bits(w, 4, 0);
                if (lrt < 31u) zext8_mask |= 1u << lrt;
            }
        }
    }
}

static uint32_t u8_transfer_insn(uint32_t mask, uint32_t w, bool dynamic_sp) {
    if (is_nop(w)) return mask;
    InsnDesc d = describe_insn(w, dynamic_sp);
    if (d.barrier) {
        if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) mask &= ~0x3ffffu;
        else if (is_br(w)) return 0u;
        return mask;
    }
    uint32_t qr = 0, qs = 0;
    bool is_m64 = false;
    if (is_uxtb(w, &qr, &qs) && qr < 31u) return mask | (1u << qr);
    if ((w & 0x7fe00000u) == 0x52800000u && bits(w, 4, 0) < 31u && bits(w, 20, 5) <= 255u)
        return mask | (1u << bits(w, 4, 0));
    if ((w & 0xffc00000u) == 0x39400000u && bits(w, 4, 0) < 31u)
        return mask | (1u << bits(w, 4, 0));
    if ((w & 0x3f20fc00u) == 0x38206800u && bits(w, 31, 30) == 0u &&
        bits(w, 23, 22) == 1u && bits(w, 4, 0) < 31u)
        return mask | (1u << bits(w, 4, 0));
    if (is_mov_reg(w, &is_m64, &qr, &qs) && qr < 31u) {
        if (qs == 31u || (qs < 31u && ((mask >> qs) & 1u))) return mask | (1u << qr);
        return mask & ~(1u << qr);
    }
    return mask & ~(uint32_t)d.gpr_write;
}

static uint32_t *compute_u8_regs_at_insn(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                         const bool *is_label,
                                         const EmLabelTarget *targets, uint32_t target_count,
                                         const EmJumpEntry *jumps, uint32_t jump_count,
                                         bool dynamic_sp, Arena *scratch) {
    if (nw == 0u || nw > 4096u || !scratch) return NULL;
    uint32_t *bb_of = ONE_NEW_N(scratch, uint32_t, nw);
    uint32_t *bb_start = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t nb = 0u;
    for (uint32_t p = 0; p < nw; ++p) {
        if (p == 0u || is_label[p] || (p > 0u && (is_b(code[p - 1u]) || is_cond_branch(code[p - 1u]) ||
                                                  is_ret(code[p - 1u]) || is_br(code[p - 1u]) ||
                                                  is_brk(code[p - 1u])))) {
            bb_start[nb++] = p;
        }
        bb_of[p] = nb - 1u;
    }
    bb_start[nb] = nw;

    /* Predecessor adjacency lists (bounded for compile time). */
    uint32_t *pcnt = ONE_NEW_N(scratch, uint32_t, nb);
    uint32_t *pcap = ONE_NEW_N(scratch, uint32_t, nb);
    uint32_t **preds = ONE_NEW_N(scratch, uint32_t *, nb);

    for (uint32_t b = 0; b < nb; ++b) {
        uint32_t end = bb_start[b + 1u];
        if (end <= bb_start[b]) continue;
        uint32_t last = end - 1u;
        uint32_t w = code[last];
        if (is_ret(w) || is_br(w) || is_brk(w)) continue;
        if (!is_b(w) && b + 1u < nb) {
            uint32_t d = b + 1u;
            if (pcnt[d] == pcap[d]) {
                uint32_t nc = pcap[d] ? pcap[d] * 2u : 4u;
                uint32_t *np = ONE_NEW_N(scratch, uint32_t, nc);
                if (pcnt[d]) memcpy(np, preds[d], sizeof(uint32_t) * pcnt[d]);
                preds[d] = np; pcap[d] = nc;
            }
            preds[d][pcnt[d]++] = b;
        }
        if (is_b(w) || is_cond_branch(w)) {
            uint32_t tidx = nw;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + last * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = is_b(w) ? (int64_t)((int32_t)(w << 6) >> 6) * 4
                              : is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)last * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx < nw) {
                uint32_t d = bb_of[tidx];
                if (pcnt[d] == pcap[d]) {
                    uint32_t nc = pcap[d] ? pcap[d] * 2u : 4u;
                    uint32_t *np = ONE_NEW_N(scratch, uint32_t, nc);
                    if (pcnt[d]) memcpy(np, preds[d], sizeof(uint32_t) * pcnt[d]);
                    preds[d] = np; pcap[d] = nc;
                }
                preds[d][pcnt[d]++] = b;
            }
        }
    }

    uint32_t *in_m = ONE_NEW_N(scratch, uint32_t, nb);
    uint32_t *out_m = ONE_NEW_N(scratch, uint32_t, nb);
    in_m[0] = 0u;
    out_m[0] = 0u;
    for (uint32_t b = 1u; b < nb; ++b) {
        in_m[b] = pcnt[b] ? 0x7fffffffu : 0u;
        out_m[b] = in_m[b];
    }
    /* Compute initial out for entry block 0. */
    {
        uint32_t cur = 0u;
        for (uint32_t p = bb_start[0]; p < bb_start[1]; ++p)
            cur = u8_transfer_insn(cur, code[p], dynamic_sp);
        out_m[0] = cur;
    }
    for (int iter = 0; iter < 16; ++iter) {
        bool ch = false;
        for (uint32_t b = 0; b < nb; ++b) {
            uint32_t nin = (b == 0u || pcnt[b] == 0u) ? 0u : 0x7fffffffu;
            for (uint32_t k = 0; k < pcnt[b]; ++k) nin &= out_m[preds[b][k]];
            uint32_t cur = nin;
            for (uint32_t p = bb_start[b]; p < bb_start[b + 1u]; ++p)
                cur = u8_transfer_insn(cur, code[p], dynamic_sp);
            if (nin != in_m[b] || cur != out_m[b]) {
                in_m[b] = nin;
                out_m[b] = cur;
                ch = true;
            }
        }
        if (!ch) break;
    }
    /* Greatest fixed point can leave self-loop-only unreachable blocks all-1s; zero them. */
    bool *reach = ONE_NEW_N(scratch, bool, nb);
    uint32_t *q = ONE_NEW_N(scratch, uint32_t, nb);
    uint32_t qh = 0u, qt = 0u;
    reach[0] = true; q[qt++] = 0u;
    while (qh < qt) {
        uint32_t b = q[qh++];
        uint32_t end = bb_start[b + 1u];
        if (end <= bb_start[b]) continue;
        uint32_t last = end - 1u;
        uint32_t w = code[last];
        if (is_ret(w) || is_br(w) || is_brk(w)) continue;
        if (!is_b(w) && b + 1u < nb && !reach[b + 1u]) { reach[b + 1u] = true; q[qt++] = b + 1u; }
        if (is_b(w) || is_cond_branch(w)) {
            uint32_t tidx = nw;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + last * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = is_b(w) ? (int64_t)((int32_t)(w << 6) >> 6) * 4
                              : is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)last * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx < nw && !reach[bb_of[tidx]]) { reach[bb_of[tidx]] = true; q[qt++] = bb_of[tidx]; }
        }
    }
    uint32_t *u8_at = ONE_NEW_N(scratch, uint32_t, nw);
    for (uint32_t b = 0; b < nb; ++b) {
        uint32_t cur = reach[b] ? in_m[b] : 0u;
        for (uint32_t p = bb_start[b]; p < bb_start[b + 1u]; ++p) {
            u8_at[p] = cur;
            cur = u8_transfer_insn(cur, code[p], dynamic_sp);
        }
    }
    return u8_at;
}

/* 2-for-2 in-place strength reduction for `movz/mov xK, #imm; mul xD, xN, xK` when
 * xK is dead after mul and imm is 10, (2^k - 1), or (2^k + 1).
 *   * 10       -> add xK, xN, xN, lsl #2; lsl xD, xK, #1
 *   * 2^k - 1  -> lsl xK, xN, #k;       sub xD, xK, xN
 *   * 2^k + 1  -> lsl xK, xN, #k;       add xD, xK, xN */
static void pass_strength_reduce_mul_const(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                           const bool *is_br_target, const bool *has_reloc,
                                           const EmLabelTarget *targets, uint32_t target_count,
                                           const EmJumpEntry *jumps, uint32_t jump_count,
                                           bool dynamic_sp) {
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i] || has_reloc[i + 1u] || is_br_target[i + 1u]) continue;
        bool m64 = false;
        uint32_t mk = 0, mimm = 0;
        if (!is_movz_imm16(code[i], &m64, &mk, &mimm) || mk >= 29u) continue;
        uint32_t wm = code[i + 1u];
        /* mul xD/wD, xN/wN, xM/wM  ==  madd rd, rn, rm, xzr/wzr */
        if ((wm & 0x7fe0fc00u) != 0x1b007c00u) continue;
        bool is64 = (wm >> 31) != 0u;
        uint32_t rd = bits(wm, 4, 0), rn = bits(wm, 9, 5), rm = bits(wm, 20, 16);
        if (rd >= 29u || rn >= 29u || rm >= 29u) continue;
        uint32_t src = 31u;
        if (rm == mk && rn != mk) src = rn;
        else if (rn == mk && rm != mk) src = rm;
        else continue;
        if (rd == mk) continue;
        if (!reg_dead_from(code, base_pc, nw, i + 2u, mk, is_br_target,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        uint32_t width = is64 ? 64u : 32u;
        uint32_t sf_bit = is64 ? 0x80000000u : 0u;
        uint32_t n_bit = is64 ? 0x00400000u : 0u;
        if (mimm == 10u) {
            /* add mk, src, src, lsl #2 ; lsl rd, mk, #1 */
            code[i] = em_a64_addsub_shifted(is64, false, false, (int)mk, (int)src, (int)src, EM_SH_LSL, 2u);
            code[i + 1u] = sf_bit | 0x53000000u | n_bit |
                           ((width - 1u) << 16) | ((width - 2u) << 10) | (mk << 5) | rd;
        } else if (mimm >= 3u && ((mimm + 1u) & mimm) == 0u) {
            uint32_t k = (uint32_t)__builtin_ctz(mimm + 1u);
            if (k >= 2u && k < width) {
                code[i] = sf_bit | 0x53000000u | n_bit |
                          ((width - k) << 16) | ((width - 1u - k) << 10) | (src << 5) | mk;
                code[i + 1u] = em_a64_addsub_shifted(is64, true, false, (int)rd, (int)mk, (int)src, EM_SH_LSL, 0u);
            }
        } else if (mimm >= 3u && ((mimm - 1u) & (mimm - 2u)) == 0u) {
            uint32_t k = (uint32_t)__builtin_ctz(mimm - 1u);
            if (k >= 1u && k < width) {
                code[i] = sf_bit | 0x53000000u | n_bit |
                          ((width - k) << 16) | ((width - 1u - k) << 10) | (src << 5) | mk;
                code[i + 1u] = em_a64_addsub_shifted(is64, false, false, (int)rd, (int)mk, (int)src, EM_SH_LSL, 0u);
            }
        }
    }
}

/* Fold known constant GPR operands into immediate forms within each basic block:
 *   - add/sub/adds/subs (shifted reg, shift=0, imm6=0) -> add/sub/adds/subs #imm12
 *   - lslv/lsrv/asrv -> ubfm/sbfm immediate shift
 *   - GPR register-offset ldr/str (option=011, S=0) -> unsigned immediate offset */
static void pass_fold_const_imm(uint32_t *code, uint32_t nw,
                                const bool *is_br_target, const bool *has_reloc,
                                bool dynamic_sp) {
    bool cvalid[32];
    uint64_t cval[32];
    uint32_t fp_zero_mask = 0u;
    memset(cvalid, 0, sizeof(cvalid));
    memset(cval, 0, sizeof(cval));
    cvalid[31] = true;
    cval[31] = 0u;

    for (uint32_t i = 0; i < nw; ++i) {
        uint32_t w = code[i];
        if (is_br_target[i]) {
            memset(cvalid, 0, sizeof(cvalid));
            fp_zero_mask = 0u;
            cvalid[31] = true;
            cval[31] = 0u;
        }
        if (has_reloc[i]) {
            bool is_adrp_r = (w & 0x9f000000u) == 0x90000000u;
            bool is_add_r = (w & 0xff800000u) == 0x91000000u && bits(w, 9, 5) != 31u;
            bool is_ldr_r = (w & 0xffc00000u) == 0xf9400000u && bits(w, 9, 5) != 31u;
            uint32_t rd = bits(w, 4, 0);
            if ((is_adrp_r || is_add_r || is_ldr_r) && rd < 31u && rd != 29u) {
                cvalid[rd] = false;
                continue;
            }
            memset(cvalid, 0, sizeof(cvalid));
            fp_zero_mask = 0u;
            cvalid[31] = true;
            cval[31] = 0u;
            continue;
        }
        if (is_nop(w)) continue;
        if (is_bl(w) || is_br(w) || is_b(w) || is_ret(w) || is_brk(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            memset(cvalid, 0, sizeof(cvalid));
            fp_zero_mask = 0u;
            cvalid[31] = true;
            cval[31] = 0u;
            continue;
        }
        if (is_cond_branch(w)) continue;
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier || d.writes_sp) {
            memset(cvalid, 0, sizeof(cvalid));
            fp_zero_mask = 0u;
            cvalid[31] = true;
            cval[31] = 0u;
            continue;
        }

        /* 1. add/sub/adds/subs shifted-reg (shift=0, imm6=0) -> imm12. */
        if ((w & 0x1fe0fc00u) == 0x0b000000u) {
            bool sf = bits(w, 31, 31) != 0;
            bool is_sub = bits(w, 30, 30) != 0;
            bool sets_flags = bits(w, 29, 29) != 0;
            uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
            bool rd_ok = sets_flags || rd != 31u;
            if (rd_ok) {
                uint64_t mask = sf ? ~UINT64_C(0) : UINT32_MAX;
                if (rn != 31u && cvalid[rm] && (cval[rm] & mask) <= 4095u) {
                    uint32_t imm = (uint32_t)(cval[rm] & mask);
                    code[i] = (w & 0xe0000000u) | 0x11000000u | (imm << 10) | (rn << 5) | rd;
                    w = code[i];
                } else if (!is_sub && rm != 31u && cvalid[rn] && (cval[rn] & mask) <= 4095u) {
                    uint32_t imm = (uint32_t)(cval[rn] & mask);
                    code[i] = (w & 0xe0000000u) | 0x11000000u | (imm << 10) | (rm << 5) | rd;
                    w = code[i];
                }
            }
        }
        /* 2. lslv/lsrv/asrv -> immediate shift (ubfm/sbfm) or mov. */
        else if ((w & 0x7fe0f000u) == 0x1ac02000u && bits(w, 11, 10) <= 2u) {
            bool sf = bits(w, 31, 31) != 0;
            uint32_t op2 = bits(w, 11, 10);
            uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
            if (rd < 31u && rn < 31u && cvalid[rm]) {
                uint32_t width = sf ? 64u : 32u;
                uint32_t sh = (uint32_t)(cval[rm] & (width - 1u));
                uint32_t sf_bit = sf ? 0x80000000u : 0u;
                uint32_t nbit = sf ? 0x00400000u : 0u;
                if (sh == 0u) {
                    code[i] = sf_bit | 0x2a0003e0u | (rn << 16) | rd;
                } else if (op2 == 0u) { /* lsl */
                    code[i] = sf_bit | 0x53000000u | nbit |
                              (((width - sh) & (width - 1u)) << 16) |
                              ((width - 1u - sh) << 10) | (rn << 5) | rd;
                } else if (op2 == 1u) { /* lsr */
                    code[i] = sf_bit | 0x53000000u | nbit |
                              (sh << 16) | ((width - 1u) << 10) | (rn << 5) | rd;
                } else { /* asr */
                    code[i] = sf_bit | 0x13000000u | nbit |
                              (sh << 16) | ((width - 1u) << 10) | (rn << 5) | rd;
                }
                w = code[i];
            }
        }
        /* 3. GPR register-offset ldr/str (option=011, S=0, opc<=1) -> unsigned imm offset. */
        else if ((w & 0x3f20fc00u) == 0x38206800u && bits(w, 23, 22) <= 1u) {
            uint32_t sz = 1u << bits(w, 31, 30);
            uint32_t rm = bits(w, 20, 16);
            if (cvalid[rm] && cval[rm] <= (uint64_t)4095u * sz && (cval[rm] % sz) == 0u) {
                code[i] = (w & 0xffc003ffu) | 0x01000000u | ((uint32_t)(cval[rm] / sz) << 10);
                w = code[i];
            }
        }
        /* 4. and/orr/eor/ands shifted-reg (N=0, shift=0, imm6=0) -> logical immediate (or mvn for eor #-1). */
        else if ((w & 0x1fe0fc00u) == 0x0a000000u) {
            bool sf = bits(w, 31, 31) != 0;
            uint32_t opc = bits(w, 30, 29);
            uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
            uint64_t mask = sf ? ~UINT64_C(0) : UINT32_MAX;
            bool rd_ok = (opc == 3u) || rd != 31u;
            if (rd_ok) {
                uint32_t log_enc = 0u;
                if (rn != 31u && cvalid[rm]) {
                    uint64_t cv = cval[rm] & mask;
                    if (opc == 2u && cv == mask) {
                        code[i] = (sf ? 0xaa2003e0u : 0x2a2003e0u) | (rn << 16) | rd;
                        w = code[i];
                    } else if (em_a64_enc_log_imm(sf, cv, &log_enc)) {
                        code[i] = (sf ? 0x92000000u : 0x12000000u) | (opc << 29) | log_enc | (rn << 5) | rd;
                        w = code[i];
                    }
                } else if (rm != 31u && cvalid[rn]) {
                    uint64_t cv = cval[rn] & mask;
                    if (opc == 2u && cv == mask) {
                        code[i] = (sf ? 0xaa2003e0u : 0x2a2003e0u) | (rm << 16) | rd;
                        w = code[i];
                    } else if (em_a64_enc_log_imm(sf, cv, &log_enc)) {
                        code[i] = (sf ? 0x92000000u : 0x12000000u) | (opc << 29) | log_enc | (rm << 5) | rd;
                        w = code[i];
                    }
                }
            }
        }
        /* 5. fcmp dN/sN, dM/sM -> fcmp dN/sN, #0.0 when dM/sM holds +0.0. */
        else if ((w & 0xff20fc1fu) == 0x1e202000u && bits(w, 23, 22) != 2u) {
            uint32_t rm = bits(w, 20, 16);
            if ((fp_zero_mask & (1u << rm)) != 0u) {
                code[i] = (w & 0xffe0ffffu) | 0x08u;
                w = code[i];
            }
        }

        if (d.fpr_write) {
            fp_zero_mask &= ~d.fpr_write;
            uint32_t vrd = bits(w, 4, 0);
            if (w == (0x9e6703e0u | vrd) || w == (0x1e2703e0u | vrd) ||
                w == (0x2f00e400u | vrd) || w == (0x6f00e400u | vrd)) {
                fp_zero_mask |= (1u << vrd);
            } else {
                bool is64 = false;
                uint32_t mfd = 0, mfs = 0;
                if (is_fmov_reg_scalar(w, &is64, &mfd, &mfs) && (fp_zero_mask & (1u << mfs)))
                    fp_zero_mask |= (1u << mfd);
            }
        }

        if (!track_mov_const(w, cvalid, cval)) {
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(w, &m64, &mrd, &mrn) && mrd < 31u) {
                if (mrn == 31u) {
                    cval[mrd] = 0u;
                    cvalid[mrd] = true;
                } else if (m64 && mrn < 31u && cvalid[mrn]) {
                    cval[mrd] = cval[mrn];
                    cvalid[mrd] = true;
                } else {
                    cvalid[mrd] = false;
                }
            } else if (d.gpr_write) {
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (d.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
                }
            }
        }
        cvalid[31] = true;
        cval[31] = 0u;
    }
}

/* Fold `add/sub xT, sp, #imm` (xT in x9..x17) into unsigned-offset GPR/FPR `ldr/str [sp, #off]`
 * when every reachable use of xT is a foldable load/store and xT is overwritten or dead after. */
static void pass_fold_sp_add_ldst(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                  const bool *is_label, const bool *has_reloc,
                                  const EmLabelTarget *targets, uint32_t target_count,
                                  const EmJumpEntry *jumps, uint32_t jump_count,
                                  bool dynamic_sp) {
    if (dynamic_sp) return;
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w = code[i];
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        uint32_t rd = bits(w, 4, 0);
        if (rd < 9u || rd > 17u) continue;
        int64_t base_imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) base_imm = -base_imm;
        if (base_imm < 0) continue;

        uint64_t rmask = UINT64_C(1) << rd;
        uint32_t use_idx[16];
        uint32_t use_new[16];
        uint32_t n_uses = 0;
        bool ok = true, killed = false;
        uint32_t k = i + 1u;
        for (; k < nw && k <= i + 16u; ++k) {
            if (is_label[k] || has_reloc[k]) {
                ok = (n_uses > 0u) && !is_label[k];
                break;
            }
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if (is_b(wk) || is_cond_branch(wk) || is_bl(wk) || is_br(wk) || is_ret(wk) ||
                is_brk(wk) || (wk & 0xfffffc1fu) == 0xd63f0000u) {
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_sp) { ok = false; break; }
            if (dk.gpr_read & rmask) {
                bool is_gpr_uimm = (wk & 0x3f800000u) == 0x39000000u && bits(wk, 23, 22) <= 1u;
                bool is_fpr_s = (wk & 0xff800000u) == 0xbd000000u; /* opc=00/01 (str/ldr s) */
                bool is_fpr_d = (wk & 0xff800000u) == 0xfd000000u; /* opc=00/01 (str/ldr d) */
                if ((!is_gpr_uimm && !is_fpr_s && !is_fpr_d) || bits(wk, 9, 5) != rd) {
                    ok = false;
                    break;
                }
                bool is_store = bits(wk, 23, 22) == 0u;
                if (is_gpr_uimm && is_store && bits(wk, 4, 0) == rd) {
                    ok = false;
                    break;
                }
                uint32_t sz = is_gpr_uimm ? (1u << bits(wk, 31, 30)) : (is_fpr_d ? 8u : 4u);
                int64_t off = base_imm + (int64_t)bits(wk, 21, 10) * (int64_t)sz;
                if (off < 0 || (off % (int64_t)sz) != 0 || off > (int64_t)4095u * (int64_t)sz) {
                    ok = false;
                    break;
                }
                if (n_uses >= 16u) { ok = false; break; }
                uint32_t nw_word = (wk & ~((0xfffu << 10) | (0x1fu << 5))) |
                                   ((uint32_t)(off / (int64_t)sz) << 10) | (31u << 5);
                use_idx[n_uses] = k;
                use_new[n_uses] = nw_word;
                n_uses++;
                if (is_gpr_uimm && !is_store && bits(wk, 4, 0) == rd) {
                    killed = true;
                    break;
                }
                continue;
            }
            if (dk.gpr_write & rmask) {
                killed = true;
                break;
            }
        }
        if (!ok || n_uses == 0u) continue;
        if (!killed && !reg_dead_from(code, base_pc, nw, k, rd, is_label,
                                      targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        for (uint32_t u = 0; u < n_uses; ++u) code[use_idx[u]] = use_new[u];
        code[i] = NOP_WORD;
    }
}

static bool reg_dead_strict_rec(const EmFn *e, const MeSec *sec,
                                const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                uint32_t idx, uint32_t r, uint32_t ret_dead_mask,
                                bool blr_exact, uint32_t blr_read_mask,
                                const bool *is_label,
                                const EmLabelTarget *targets, uint32_t target_count,
                                const EmJumpEntry *jumps, uint32_t jump_count,
                                bool dynamic_sp, VisitBlock *visited, uint32_t *steps_left);
static bool compute_blr_gpr_read_mask(EmFn *e, uint32_t *mask_out);

static uint32_t compute_ret_dead_mask(const EmFn *e) {
    if (!e || !e->abi || e->abi->results.indirect ||
        (e->abi->results.piece_count && (!e->abi->results.spots || !e->abi->results.pieces)))
        return 0u;
    if (e->abi->may_throw && !e->abi->error.indirect &&
        e->abi->error.piece_count && (!e->abi->error.spots || !e->abi->error.pieces))
        return 0u;
    return 0x1fcu & ~abi_ret_live_x0_x7_mask(e);
}

static void pass_fold_cmp3_bitmask(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                   const bool *is_label, const bool *has_reloc,
                                   const EmLabelTarget *targets, uint32_t target_count,
                                   EmJumpEntry *jumps, uint32_t *jump_count_p,
                                   bool dynamic_sp) {
    uint32_t jump_count = *jump_count_p;
    for (uint32_t i = 0; i + 5u < nw; ++i) {
        if (has_reloc[i] || has_reloc[i + 1u] || has_reloc[i + 2u] ||
            has_reloc[i + 3u] || has_reloc[i + 4u] || has_reloc[i + 5u]) continue;
        if (is_label[i + 1u] || is_label[i + 2u] || is_label[i + 3u] ||
            is_label[i + 4u] || is_label[i + 5u]) continue;
        uint32_t c0w = code[i], b0w = code[i + 1u];
        uint32_t c1w = code[i + 2u], b1w = code[i + 3u];
        uint32_t c2w = code[i + 4u], b2w = code[i + 5u];
        if ((c0w & 0x7fc0001fu) != 0x7100001fu ||
            (c1w & 0x7fc0001fu) != 0x7100001fu ||
            (c2w & 0x7fc0001fu) != 0x7100001fu) continue;
        uint32_t sf = c0w >> 31;
        if ((c1w >> 31) != sf || (c2w >> 31) != sf) continue;
        uint32_t rx = bits(c0w, 9, 5);
        if (rx >= 29u || bits(c1w, 9, 5) != rx || bits(c2w, 9, 5) != rx) continue;
        uint32_t c0 = bits(c0w, 21, 10), c1 = bits(c1w, 21, 10), c2 = bits(c2w, 21, 10);
        if (c0 >= 64u || c1 >= 64u || c2 >= 64u) continue;
        if (!is_bcond(b0w) || bits(b0w, 3, 0) != 0u) continue; /* b.eq */
        if (!is_bcond(b1w) || bits(b1w, 3, 0) != 0u) continue; /* b.eq */
        if (!is_bcond(b2w) || bits(b2w, 3, 0) != 1u) continue; /* b.ne */
        int j0 = find_jump_at(jumps, jump_count, base_pc + (i + 1u) * 4u);
        int j1 = find_jump_at(jumps, jump_count, base_pc + (i + 3u) * 4u);
        int j2 = find_jump_at(jumps, jump_count, base_pc + (i + 5u) * 4u);
        if (j0 < 0 || j1 < 0 || j2 < 0 || jumps[j0].label != jumps[j1].label) continue;
        uint32_t flbl = jumps[j2].label;
        if (flbl >= target_count || !targets[flbl].placed || targets[flbl].pc < base_pc) continue;
        uint32_t fidx = (targets[flbl].pc - base_pc) / 4u;
        if (fidx > nw) continue;
        uint32_t llbl = jumps[j0].label;
        if (llbl >= target_count || !targets[llbl].placed ||
            targets[llbl].pc != base_pc + (i + 6u) * 4u) continue;
        uint64_t mask = (UINT64_C(1) << c0) | (UINT64_C(1) << c1) | (UINT64_C(1) << c2);
        uint32_t max_c = c0 > c1 ? c0 : c1;
        if (c2 > max_c) max_c = c2;
        uint32_t hw[2] = {0, 0}, imm[2] = {0, 0}, nchunk = 0u;
        for (uint32_t h = 0u; h < 4u; ++h) {
            uint32_t ch = (uint32_t)((mask >> (h * 16u)) & 0xffffu);
            if (ch) {
                if (nchunk >= 2u) { nchunk = 3u; break; }
                hw[nchunk] = h;
                imm[nchunk] = ch;
                nchunk++;
            }
        }
        if (nchunk != 2u) continue;
        static const uint32_t pool[] = {12u, 13u, 14u, 15u, 11u, 9u, 10u};
        uint32_t rt = 31u;
        for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]); ++pi) {
            uint32_t cand = pool[pi];
            if (cand == rx) continue;
            if (check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count,
                                              jumps, jump_count, dynamic_sp, i + 5u, fidx, cand)) {
                rt = cand;
                break;
            }
        }
        if (rt >= 31u) continue;
        code[i] = (sf ? 0xf100001fu : 0x7100001fu) | (max_c << 10) | (rx << 5);
        code[i + 1u] = encode_bcond(8u); /* b.hi F */
        code[i + 2u] = 0xd2800000u | (hw[0] << 21) | (imm[0] << 5) | rt;
        code[i + 3u] = 0xf2800000u | (hw[1] << 21) | (imm[1] << 5) | rt;
        code[i + 4u] = 0x9ac02400u | (rx << 16) | (rt << 5) | rt; /* lsr xT, xT, xR */
        code[i + 5u] = 0x36000000u | rt; /* tbz wT, #0, F */
        jumps[j1].at = base_pc + (i + 1u) * 4u;
        jumps[j1].label = flbl;
        jumps[j1].kind = EM_JUMP_BCOND;
        jumps[j2].at = base_pc + (i + 5u) * 4u;
        jumps[j2].label = flbl;
        jumps[j2].kind = EM_JUMP_TB;
        jumps[j0] = jumps[jump_count - 1u];
        jump_count--;
        *jump_count_p = jump_count;
    }
}

static void pass_peephole_and_fusion(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                     const bool *is_label, const bool *is_br_target,
                                     const bool *has_reloc,
                                     const EmLabelTarget *targets, uint32_t target_count,
                                     EmJumpEntry *jumps, uint32_t *jump_count_p,
                                     bool dynamic_sp, const FrameSlots *frame, Arena *scratch) {
    uint32_t jump_count = *jump_count_p;
    VisitBlock *strict_visits = NULL;
    /* 1.0z Normalize 64-bit non-reloc identity `add xR, xR, #0` / `mov xR, xR` -> NOP
     *      and `add xD, xS, #0` (non-SP) -> `mov xD, xS` so copy/STLF/pairing folds see them. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w = code[i];
        if ((w & 0xffc00000u) == 0x91000000u && bits(w, 21, 10) == 0u) {
            uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
            if (rd < 31u && rn < 31u)
                code[i] = (rd == rn) ? NOP_WORD : (0xaa0003e0u | (rn << 16) | rd);
        } else if ((w & 0xffe0ffe0u) == 0xaa0003e0u) {
            uint32_t rd = bits(w, 4, 0), rm = bits(w, 20, 16);
            /* Preserve `mov x29, x29`: ObjC autorelease-elision handshake marker. */
            if (rd < 31u && rd == rm && w != 0xaa1d03fdu) code[i] = NOP_WORD;
        } else if ((w & 0x3f800000u) == 0x11000000u) {
            /* Cancel adjacent inverse non-flag-setting `add r, r, #k; sub r, r, #k` (or vice versa). */
            uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
            if (rd < 31u && rd == rn) {
                uint32_t j = i + 1u;
                while (j < nw && is_nop(code[j]) && !is_br_target[j]) j++;
                if (j < nw && !is_br_target[j] && !has_reloc[j] && (w ^ code[j]) == 0x40000000u) {
                    code[i] = NOP_WORD;
                    code[j] = NOP_WORD;
                    i = j;
                }
            }
        }
    }
    /* 1.0a Fold `add/sub xT, sp, #imm; ...; ldr/str [xT, #off2]` -> `ldr/str [sp, #imm+off2]`. */
    pass_fold_sp_add_ldst(code, base_pc, nw, is_label, has_reloc,
                          targets, target_count, jumps, jump_count, dynamic_sp);
    /* 1.0 General GPR store-to-load forwarding across known frame slots. */
    pass_gpr_stlf(code, nw, is_br_target, has_reloc, dynamic_sp, frame, false, NULL, 0u);
    /* 1.0b Fold known constant GPR operands into immediate instructions. */
    pass_fold_const_imm(code, nw, is_br_target, has_reloc, dynamic_sp);
    pass_strength_reduce_mul_const(code, base_pc, nw, is_br_target, has_reloc,
                                   targets, target_count, jumps, jump_count, dynamic_sp);
    /* 1.0c Simplify redundant `and wD/xD, wS/xS, #1` when wS/xS is already 0 or 1 in this BB. */
    {
        uint32_t z1_mask = (1u << 31); /* xzr/wzr is always 0 */
        for (uint32_t i = 0; i < nw; ++i) {
            uint32_t w = code[i];
            if (is_br_target[i]) {
                z1_mask = (1u << 31);
            }
            if (has_reloc[i]) {
                bool is_adrp_r = (w & 0x9f000000u) == 0x90000000u;
                bool is_add_r = (w & 0xff800000u) == 0x91000000u && bits(w, 9, 5) != 31u;
                bool is_ldr_r = (w & 0xffc00000u) == 0xf9400000u && bits(w, 9, 5) != 31u;
                uint32_t rd = bits(w, 4, 0);
                if ((is_adrp_r || is_add_r || is_ldr_r) && rd < 31u && rd != 29u) {
                    z1_mask &= ~(1u << rd);
                    continue;
                }
                z1_mask = (1u << 31);
                continue;
            }
            if (is_nop(w)) continue;
            if (is_b(w) || is_bl(w) || is_br(w) || is_ret(w) || is_brk(w) ||
                (w & 0xfffffc1fu) == 0xd63f0000u) {
                z1_mask = (1u << 31);
                continue;
            }
            if (is_cond_branch(w)) continue;
            if ((w & 0x7ffffc00u) == 0x12000000u || (w & 0xfffffc00u) == 0x92400000u) {
                bool is64 = bits(w, 31, 31) != 0;
                uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
                if (rd < 31u && rn < 31u && (z1_mask & (1u << rn)) != 0u) {
                    if (rd == rn) {
                        code[i] = NOP_WORD;
                        continue;
                    }
                    code[i] = (is64 ? 0xaa0003e0u : 0x2a0003e0u) | (rn << 16) | rd;
                    z1_mask |= (1u << rd);
                    continue;
                }
                if (rd < 31u) z1_mask |= (1u << rd);
                continue;
            }
            InsnDesc d = describe_insn(w, dynamic_sp);
            if (d.barrier) {
                z1_mask = (1u << 31);
                continue;
            }
            uint32_t crd = 0, ccond = 0;
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0, mhw = 0, mimm = 0;
            if (is_cset(w, &crd, &ccond) && crd < 31u) {
                z1_mask |= (1u << crd);
            } else if (is_mov_reg(w, &m64, &mrd, &mrn) && mrd < 31u) {
                if ((z1_mask & (1u << mrn)) != 0u) z1_mask |= (1u << mrd);
                else z1_mask &= ~(1u << mrd);
            } else if (is_movz_any(w, &m64, &mrd, &mhw, &mimm) && mrd < 31u) {
                if (mhw == 0u && mimm <= 1u) z1_mask |= (1u << mrd);
                else z1_mask &= ~(1u << mrd);
            } else if (d.gpr_write) {
                z1_mask &= ~(uint32_t)(d.gpr_write & 0x7fffffffu);
            }
            z1_mask |= (1u << 31);
        }
    }
    /* 1a. Delete redundant `ubfx #0,#1` or `uxtb` following `cset rd, cond` or `and rd, ..., #1`
     *     (walking back past non-clobbering instructions like `strb rd, [sp]`), and rewrite
     *     `ldrb wR, [...]; uxtb wD, wR` -> `ldrb wD, [...]` when wR is dead after uxtb. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w1 = code[i];
        uint32_t rd1 = 0, rn1 = 0;
        if (is_uxtb(w1, &rd1, &rn1) && rd1 != rn1 && rd1 < 31u && rn1 < 31u && !is_label[i]) {
            for (uint32_t back = 1u; back <= 4u && i >= back; ++back) {
                uint32_t k = i - back;
                if (has_reloc[k] || is_label[k + 1u]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.barrier) break;
                if ((wk & 0xffc00000u) == 0x39400000u && bits(wk, 4, 0) == rn1 &&
                    bits(wk, 9, 5) != rd1) {
                    if (reg_dead_from(code, base_pc, nw, i + 1u, rn1, is_label,
                                      targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                        bool clash = false;
                        uint64_t d1m = UINT64_C(1) << rd1;
                        for (uint32_t m = k + 1u; m < i; ++m) {
                            if (is_nop(code[m])) continue;
                            InsnDesc dm = describe_insn(code[m], dynamic_sp);
                            if ((dm.gpr_read | dm.gpr_write) & d1m) { clash = true; break; }
                        }
                        if (!clash) {
                            code[k] = (wk & ~0x1fu) | rd1;
                            code[i] = NOP_WORD;
                        }
                    }
                    break;
                }
                {
                    uint32_t crd0 = 0, ccond0 = 0;
                    if (is_cset(wk, &crd0, &ccond0) && crd0 == rn1 &&
                        reg_dead_from(code, base_pc, nw, i + 1u, rn1, is_label,
                                      targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                        bool clash = false;
                        uint64_t d1m = UINT64_C(1) << rd1;
                        for (uint32_t m = k + 1u; m < i; ++m) {
                            if (is_nop(code[m])) continue;
                            InsnDesc dm = describe_insn(code[m], dynamic_sp);
                            if ((dm.gpr_read | dm.gpr_write) & d1m) { clash = true; break; }
                        }
                        if (!clash) {
                            /* Re-encode cset with dest rd1 (32-bit w-reg form) and drop uxtb. */
                            code[k] = (wk & 0x7fffffe0u) | rd1;
                            code[i] = NOP_WORD;
                        }
                        break;
                    }
                }
                if ((dk.gpr_read | dk.gpr_write) & (UINT64_C(1) << rn1)) break;
                if ((dk.gpr_read | dk.gpr_write) & (UINT64_C(1) << rd1)) break;
            }
            continue;
        }
        if ((!is_ubfx_bit0_1(w1, &rd1, &rn1) && !is_uxtb(w1, &rd1, &rn1)) || rd1 != rn1 || rd1 >= 31u)
            continue;
        uint64_t rmask = UINT64_C(1) << rd1;
        for (uint32_t back = 1u; back <= 6u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t w0 = code[k];
            if (is_nop(w0)) continue;
            uint32_t rd0 = 0, cond0 = 0, arn0 = 0, bit0 = 0;
            bool produces_bool = is_cset(w0, &rd0, &cond0) && rd0 == rd1;
            if (!produces_bool && is_and_single_bit(w0, &rd0, &arn0, &bit0) && rd0 == rd1 && bit0 == 0u)
                produces_bool = true;
            if (produces_bool) {
                code[i] = NOP_WORD;
                break;
            }
            InsnDesc dk = describe_insn(w0, dynamic_sp);
            if (dk.barrier || (dk.gpr_write & rmask)) break;
        }
    }

    /* 1b. Fold `and rd, rn, #(1<<k)` + (non-clobbering) + `cbz/cbnz rd, target` -> `tbz/tbnz rd, #k, target`. */
    for (uint32_t i = 0; i < nw; ++i) {
        uint32_t w = code[i];
        if (!is_cb(w) || has_reloc[i]) continue;
        uint32_t rt = bits(w, 4, 0);
        bool nz = bits(w, 24, 24) != 0;
        bool sf = bits(w, 31, 31) != 0;
        int ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        if (ji < 0) continue;
        uint32_t label = jumps[ji].label;
        if (label >= target_count || !targets[label].placed) continue;
        uint32_t target_idx = (targets[label].pc >= base_pc) ? (targets[label].pc - base_pc) / 4u : nw;
        if (target_idx > nw) continue;
        /* Only use tbz/tbnz when target is safely within signed 14-bit range (leave margin for alignment). */
        int64_t diff_bytes = (int64_t)targets[label].pc - (int64_t)(base_pc + i * 4u);
        if (diff_bytes < -30000 || diff_bytes > 30000) continue;

        /* Look backward in same block for `and rt, rn, #(1<<k)`. */
        for (uint32_t back = 1u; back <= 6u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            uint32_t ard = 0, arn = 0, abit = 0;
            if (is_and_single_bit(wk, &ard, &arn, &abit) && ard == rt && (sf || abit < 32u)) {
                /* Verify `arn` was not overwritten between k+1 and i-1. */
                bool rn_ok = true;
                uint64_t rmask = UINT64_C(1) << arn;
                for (uint32_t m = k + 1u; m < i; ++m) {
                    if (is_nop(code[m])) continue;
                    InsnDesc dm = describe_insn(code[m], dynamic_sp);
                    if (dm.gpr_write & rmask) { rn_ok = false; break; }
                }
                if (rn_ok) {
                    code[i] = encode_tb(abit, nz, arn);
                    jumps[ji].kind = EM_JUMP_TB;
                    if (check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, i, target_idx, rt))
                        code[k] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || (dk.gpr_write & (UINT64_C(1) << rt))) break;
        }
    }

    /* 1c. Fold `cmp rn, #0` + `b.eq/b.ne` -> `cbz/cbnz rn` when NZCV is dead. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (is_label[i + 1u] || has_reloc[i] || has_reloc[i + 1u]) continue;
        uint32_t w0 = code[i], w1 = code[i + 1u];
        bool is64 = false;
        uint32_t rn = 0;
        if (!is_cmp_imm0(w0, &is64, &rn) || !is_bcond(w1)) continue;
        uint32_t cond = bits(w1, 3, 0);
        if (cond > 1u) continue; /* only eq (0) / ne (1) */
        int ji = find_jump_at(jumps, jump_count, base_pc + (i + 1u) * 4u);
        if (ji < 0) continue;
        if (!is_label_set_NZCV_dead(i + 2u, nw, code, is_label, dynamic_sp)) continue;
        code[i] = NOP_WORD;
        code[i + 1u] = encode_cb(is64, cond == 1u, rn);
        jumps[ji].kind = EM_JUMP_CB;
    }

    /* 1c2. Fold short-circuit unsigned range check:
     *      `cmp rN, #lo; cset rC, hs; [nop*] b.lo tgt; [nop*] cmp rN, #hi; [nop*] cset rC, ls`
     *      (where tgt is the next non-NOP instruction, or that instruction is `b tgt`)
     *      -> `sub rC, rN, #lo; cmp rC, #(hi-lo); cset rC, ls; nop...`
     *      so 1e then fuses `cset + tbnz` into a single `b.ls`. */
    bool folded_1c2 = false;
    for (uint32_t i = 0; i + 4u < nw; ++i) {
        if (has_reloc[i] || is_nop(code[i])) continue;
        uint32_t w0 = code[i];
        /* subs wzr/xzr, rn, #lo (sh=0) */
        if ((w0 & 0x7fc0001fu) != 0x7100001fu) continue;
        bool sf = bits(w0, 31, 31) != 0;
        uint32_t rn = bits(w0, 9, 5);
        uint32_t lo = bits(w0, 21, 10);
        if (rn >= 31u) continue;
        /* Gather next 4 non-NOP instructions in the same straight-line span. */
        uint32_t pos[5] = {i, 0, 0, 0, 0};
        uint32_t cur = i + 1u;
        bool ok_span = true;
        for (int s = 1; s < 5; ++s) {
            while (cur < nw && is_nop(code[cur]) && !is_label[cur]) cur++;
            if (cur >= nw || is_label[cur] || has_reloc[cur]) { ok_span = false; break; }
            pos[s] = cur++;
        }
        if (!ok_span) continue;
        uint32_t w1 = code[pos[1]], w2 = code[pos[2]];
        uint32_t w3 = code[pos[3]], w4 = code[pos[4]];
        /* cset rc, hs (cond 2) */
        uint32_t rc1 = 0, c1 = 0;
        if (!is_cset(w1, &rc1, &c1) || c1 != 2u || rc1 >= 31u || rc1 == rn) continue;
        if (bits(w1, 31, 31) != (uint32_t)sf) continue;
        /* b.lo tgt (cond 3) */
        if (!is_bcond(w2) || bits(w2, 3, 0) != 3u) continue;
        int j2 = find_jump_at(jumps, jump_count, base_pc + pos[2] * 4u);
        uint32_t tgt_idx = nw;
        if (j2 >= 0) {
            uint32_t l2 = jumps[j2].label;
            if (l2 >= target_count || !targets[l2].placed || targets[l2].pc < base_pc) continue;
            tgt_idx = (targets[l2].pc - base_pc) / 4u;
        } else {
            int64_t delta = (int64_t)((int32_t)(w2 << 8) >> 13) * 4;
            int64_t dest = (int64_t)pos[2] * 4 + delta;
            if (dest < 0 || (dest & 3) != 0) continue;
            tgt_idx = (uint32_t)dest / 4u;
        }
        /* subs wzr/xzr, rn, #hi (same sf, rn, sh=0) */
        if ((w3 & 0x7fc0001fu) != 0x7100001fu || bits(w3, 31, 31) != (uint32_t)sf ||
            bits(w3, 9, 5) != rn)
            continue;
        uint32_t hi = bits(w3, 21, 10);
        if (hi < lo || (hi - lo) > 4095u) continue;
        /* cset rc, ls (same sf, rc, cond 9) */
        uint32_t rc2 = 0, c2 = 0;
        if (!is_cset(w4, &rc2, &c2) || c2 != 9u || rc2 != rc1 ||
            bits(w4, 31, 31) != (uint32_t)sf)
            continue;
        /* Find first non-NOP after pos[4]; accept fallthrough to tgt_idx OR `b tgt_idx`. */
        uint32_t after = pos[4] + 1u;
        while (after < nw && is_nop(code[after]) && !is_label[after]) after++;
        bool ok_tgt = (tgt_idx == after);
        if (!ok_tgt && after < nw && !has_reloc[after] && !is_label[after] && is_b(code[after])) {
            int ja = find_jump_at(jumps, jump_count, base_pc + after * 4u);
            if (ja >= 0 && jumps[ja].label < target_count && targets[jumps[ja].label].placed) {
                uint32_t ta = (targets[jumps[ja].label].pc - base_pc) / 4u;
                if (ta == tgt_idx) ok_tgt = true;
            }
        }
        if (!ok_tgt || tgt_idx >= nw) continue;
        /* Ensure NZCV is dead at tgt_idx (original lo-path had flags from cmp rn, #lo). */
        VisitBlock nvis_buf;
        nvis_buf.active = 0;
        VisitBlock *nvis = nw <= 1024u ? &nvis_buf : NULL;
        uint32_t steps = 64u;
        if (!nzcv_dead_dfs(code, base_pc, nw, tgt_idx, targets, target_count,
                           jumps, jump_count, dynamic_sp, nvis, &steps))
            continue;
        uint32_t sf_bit = sf ? 0x80000000u : 0u;
        code[pos[0]] = sf_bit | 0x51000000u | (lo << 10) | (rn << 5) | rc1;         /* sub rc, rn, #lo */
        code[pos[1]] = sf_bit | 0x7100001fu | ((hi - lo) << 10) | (rc1 << 5);       /* cmp rc, #(hi-lo) */
        code[pos[2]] = sf_bit | 0x1a9f87e0u | rc1;                                  /* cset rc, ls */
        code[pos[3]] = NOP_WORD;
        code[pos[4]] = NOP_WORD;
        if (j2 >= 0) jumps[j2].label = UINT32_MAX;
        folded_1c2 = true;
    }
    if (folded_1c2) {
        uint32_t out = 0;
        for (uint32_t j = 0; j < jump_count; ++j) {
            if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
        }
        jump_count = out;
        *jump_count_p = out;
    }

    /* 1d. Short-circuit `cmp1; cset rA, c1; cmp2; cset rB, c2; (and|orr) rC, rA, rB; [mov rD, rC;]
     *     (tbz/tbnz rD, #0, L | tbz/tbnz rD, #0, +8; b L)`
     *     -> `cmp1; ccmp2, #nzcv, cond; b.cc L` (handles && and || chains!). */
    for (uint32_t i = 0; i < nw; ++i) {
        uint32_t wb = code[i];
        if (!is_tb(wb) && !is_cb(wb)) continue;
        if (has_reloc[i]) continue;
        if (is_tb(wb) && (((bits(wb, 31, 31) << 5) | bits(wb, 23, 19)) != 0u)) continue;
        bool is_tramp = false;
        uint32_t br_idx = i;
        int ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        bool br_nz = bits(wb, 24, 24) != 0;
        if (ji < 0) {
            if (!is_tb(wb) || i + 1u >= nw || is_label[i + 1u] || has_reloc[i + 1u] || !is_b(code[i + 1u]))
                continue;
            int64_t skip = (int64_t)((int32_t)(wb << 13) >> 18) * 4;
            if (skip != 8) continue;
            ji = find_jump_at(jumps, jump_count, base_pc + (i + 1u) * 4u);
            if (ji < 0) continue;
            is_tramp = true;
            br_idx = i + 1u;
            br_nz = !br_nz; /* skip if wb condition true => take `b` when inverted */
        }
        uint32_t label = jumps[ji].label;
        if (label >= target_count || !targets[label].placed) continue;
        uint32_t target_idx = (targets[label].pc >= base_pc) ? (targets[label].pc - base_pc) / 4u : nw;
        if (target_idx > nw) continue;

        uint32_t br_reg = bits(wb, 4, 0);

        /* Walk backward past NOPs and optional `mov br_reg, comb_dst`. */
        uint32_t idx_comb = i;
        uint32_t comb_reg = br_reg;
        uint32_t idx_mov = UINT32_MAX;
        while (idx_comb > 0 && !is_label[idx_comb] &&
               (is_nop(code[idx_comb - 1u]) ||
                ((code[idx_comb - 1u] & 0xbf8003ffu) == 0x910003ffu))) idx_comb--;
        if (idx_comb < 5u || is_label[idx_comb]) continue;
        {
            bool m64 = false;
            uint32_t mrd = 0, mrm = 0;
            if (!has_reloc[idx_comb - 1u] &&
                is_mov_reg(code[idx_comb - 1u], &m64, &mrd, &mrm) &&
                mrd == br_reg && mrm < 31u) {
                idx_mov = idx_comb - 1u;
                comb_reg = mrm;
                idx_comb--;
                while (idx_comb > 0 && !is_label[idx_comb] &&
                       (is_nop(code[idx_comb - 1u]) ||
                        ((code[idx_comb - 1u] & 0xbf8003ffu) == 0x910003ffu))) idx_comb--;
                if (idx_comb < 5u || is_label[idx_comb]) continue;
            }
        }
        idx_comb--;
        uint32_t wc = code[idx_comb];
        if (has_reloc[idx_comb]) continue;
        /* Match logical shifted register with shift=0, imm6=0, N=0, opc=00(and) or 01(orr). */
        if ((wc & 0x1fe0fc00u) != 0x0a000000u) continue;
        uint32_t comb_op = bits(wc, 30, 29);
        if (comb_op > 1u) continue; /* 0 = AND, 1 = ORR */
        if (bits(wc, 4, 0) != comb_reg) continue;
        uint32_t rA = bits(wc, 9, 5), rB = bits(wc, 20, 16);
        if (rA >= 31u || rB >= 31u || rA == rB) continue;

        /* Match `cmp1; cset rA, c1; cmp2; cset rB, c2` allowing harmless non-NZCV/non-barrier ops between. */
        uint32_t pos[4];
        uint32_t cur = idx_comb;
        bool found4 = false;
        uint32_t d1 = 0, c1 = 0, d2 = 0, c2 = 0;
        bool is64_1 = false, is64_2 = false, imm_1 = false, imm_2 = false;
        uint32_t rn1 = 0, op2_1 = 0, rn2 = 0, op2_2 = 0;
        /* Find pos[3]: cset rA/rB, c2 */
        for (uint32_t back = 0; back < 6u && cur > 0; ++back) {
            if (is_label[cur]) break;
            uint32_t k = --cur;
            if (is_nop(code[k])) continue;
            if (has_reloc[k]) break;
            if (is_cset(code[k], &d2, &c2) && (d2 == rA || d2 == rB)) {
                pos[3] = k;
                found4 = true;
                break;
            }
            InsnDesc dk = describe_insn(code[k], dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & ((UINT64_C(1) << rA) | (UINT64_C(1) << rB)))) break;
        }
        if (!found4) continue;
        /* Find pos[2]: cmp2 */
        found4 = false;
        for (uint32_t back = 0; back < 6u && cur > 0; ++back) {
            if (is_label[cur]) break;
            uint32_t k = --cur;
            if (is_nop(code[k])) continue;
            if (has_reloc[k]) break;
            if (is_cmp_for_ccmp(code[k], &is64_2, &rn2, &imm_2, &op2_2)) {
                pos[2] = k;
                found4 = true;
                break;
            }
            InsnDesc dk = describe_insn(code[k], dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & ((UINT64_C(1) << rA) | (UINT64_C(1) << rB)))) break;
        }
        if (!found4) continue;
        uint32_t need_d1 = (d2 == rA) ? rB : rA;
        /* Find pos[1]: cset need_d1, c1 */
        found4 = false;
        for (uint32_t back = 0; back < 6u && cur > 0; ++back) {
            if (is_label[cur]) break;
            uint32_t k = --cur;
            if (is_nop(code[k])) continue;
            if (has_reloc[k]) break;
            if (is_cset(code[k], &d1, &c1) && d1 == need_d1) {
                pos[1] = k;
                found4 = true;
                break;
            }
            InsnDesc dk = describe_insn(code[k], dynamic_sp);
            if (dk.barrier || dk.writes_nzcv ||
                (dk.gpr_write & ((UINT64_C(1) << need_d1) | (UINT64_C(1) << rn2) |
                                 (!imm_2 ? (UINT64_C(1) << op2_2) : 0)))) break;
        }
        if (!found4) continue;
        /* Find pos[0]: cmp1 or tst1 (ands wzr/xzr) */
        bool is_tst_1 = false;
        found4 = false;
        for (uint32_t back = 0; back < 6u && cur > 0; ++back) {
            if (is_label[cur]) break;
            uint32_t k = --cur;
            if (is_nop(code[k])) continue;
            if (has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_cmp_for_ccmp(wk, &is64_1, &rn1, &imm_1, &op2_1)) {
                pos[0] = k;
                is_tst_1 = false;
                found4 = true;
                break;
            }
            if ((wk & 0x7f80001fu) == 0x7200001fu || (wk & 0x7fe0fc1fu) == 0x6a00001fu) {
                is64_1 = bits(wk, 31, 31) != 0;
                rn1 = bits(wk, 9, 5);
                imm_1 = (wk & 0x7f80001fu) == 0x7200001fu;
                op2_1 = imm_1 ? bits(wk, 21, 10) : bits(wk, 20, 16);
                if (rn1 < 31u && (imm_1 || op2_1 < 31u)) {
                    pos[0] = k;
                    is_tst_1 = true;
                    found4 = true;
                    break;
                }
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv ||
                (dk.gpr_write & ((UINT64_C(1) << rn2) | (!imm_2 ? (UINT64_C(1) << op2_2) : 0)))) break;
        }
        if (!found4) continue;
        /* Verify no instruction between pos[1] and pos[2] reads d1. */
        bool d1_read_mid = false;
        for (uint32_t m = pos[1] + 1u; m < pos[2]; ++m) {
            if (is_nop(code[m])) continue;
            if (describe_insn(code[m], dynamic_sp).gpr_read & (UINT64_C(1) << d1)) {
                d1_read_mid = true;
                break;
            }
        }
        if (d1_read_mid) continue;
        /* Verify cmp2 does not depend on d1 (since d1 will be removed). */
        if (rn2 == d1 || (!imm_2 && op2_2 == d1)) continue;
        /* Ensure nothing between pos[0] and pos[2] clobbers NZCV. */
        bool nzcv_ok = true;
        for (uint32_t m = pos[0] + 1u; m < pos[2]; ++m) {
            if (m == pos[1] || is_nop(code[m])) continue;
            if (describe_insn(code[m], dynamic_sp).writes_nzcv) { nzcv_ok = false; break; }
        }
        if (!nzcv_ok) continue;
        /* Ensure nothing between pos[2] and idx_comb clobbers NZCV or reads d1/d2. */
        for (uint32_t m = pos[2] + 1u; m < idx_comb; ++m) {
            if (m == pos[3] || is_nop(code[m])) continue;
            InsnDesc dm = describe_insn(code[m], dynamic_sp);
            if (dm.writes_nzcv || (dm.gpr_read & ((UINT64_C(1) << d1) | (UINT64_C(1) << d2)))) {
                nzcv_ok = false;
                break;
            }
        }
        if (!nzcv_ok) continue;
        /* Only drop cset/comb/mov if their dest regs are dead on both successors. */
        if (!check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, br_reg)) continue;
        if (comb_reg != br_reg && !check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, comb_reg)) continue;
        if (d1 != br_reg && d1 != comb_reg && !check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, d1)) continue;
        if (d2 != br_reg && d2 != comb_reg && !check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, d2)) continue;
        /* Ensure comb_reg is not read between idx_comb and i (except by idx_mov). */
        bool comb_read = false;
        for (uint32_t m = idx_comb + 1u; m < i; ++m) {
            if (m == idx_mov || is_nop(code[m])) continue;
            if (describe_insn(code[m], dynamic_sp).gpr_read & (UINT64_C(1) << comb_reg)) {
                comb_read = true;
                break;
            }
        }
        if (comb_read) continue;

        bool is_and = (comb_op == 0u);
        uint32_t cc_cond = is_and ? c1 : (c1 ^ 1u);
        uint32_t cc_nzcv = is_and ? k_nzcv_fail[c2] : k_nzcv_fail[c2 ^ 1u];
        uint32_t final_cond = br_nz ? c2 : (c2 ^ 1u);

        code[pos[1]] = NOP_WORD;
        code[pos[2]] = imm_2 ? encode_ccmp_imm(is64_2, rn2, op2_2, cc_nzcv, cc_cond)
                             : encode_ccmp_reg(is64_2, rn2, op2_2, cc_nzcv, cc_cond);
        code[pos[3]] = NOP_WORD;
        code[idx_comb] = NOP_WORD;
        if (idx_mov != UINT32_MAX) code[idx_mov] = NOP_WORD;
        if (is_tramp) code[i] = NOP_WORD;
        code[br_idx] = encode_bcond(final_cond);
        jumps[ji].kind = EM_JUMP_BCOND;

        /* Fold preceding `and rn1, rSrc, #logimm; cmp rn1, #0` -> `tst rSrc, #logimm`.
         * Only safe when `c1` does not inspect the C flag (tst clears C, cmp #0 sets C=1). */
        if (!is_tst_1 && imm_1 && op2_1 == 0u && rn1 < 29u && rn1 != rn2 && (imm_2 || rn1 != op2_2) &&
            c1 != 2u && c1 != 3u && c1 != 8u && c1 != 9u) {
            for (uint32_t back = 1u; back <= 4u && pos[0] >= back; ++back) {
                uint32_t ka = pos[0] - back;
                if (is_label[ka + 1u] || has_reloc[ka]) break;
                uint32_t wa = code[ka];
                if (is_nop(wa)) continue;
                if ((wa & 0x7f800000u) == 0x12000000u &&
                    (bits(wa, 31, 31) != 0) == is64_1 &&
                    bits(wa, 4, 0) == rn1 && bits(wa, 9, 5) < 31u) {
                    uint32_t rsrc = bits(wa, 9, 5);
                    bool ok_and = true;
                    for (uint32_t m = ka + 1u; m < pos[0]; ++m) {
                        if (is_nop(code[m])) continue;
                        InsnDesc dm = describe_insn(code[m], dynamic_sp);
                        if (dm.writes_nzcv || (dm.gpr_read & (UINT64_C(1) << rn1)) ||
                            (dm.gpr_write & ((UINT64_C(1) << rn1) | (UINT64_C(1) << rsrc)))) {
                            ok_and = false;
                            break;
                        }
                    }
                    if (ok_and) {
                        for (uint32_t m = pos[0] + 1u; m < br_idx; ++m) {
                            if (is_nop(code[m])) continue;
                            if (describe_insn(code[m], dynamic_sp).gpr_read & (UINT64_C(1) << rn1)) {
                                ok_and = false;
                                break;
                            }
                        }
                    }
                    if (ok_and &&
                        check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count,
                                                      jumps, jump_count, dynamic_sp, br_idx, target_idx, rn1)) {
                        code[ka] = wa | 0x6000001fu; /* AND (imm) -> ANDS wzr/xzr (TST imm) */
                        code[pos[0]] = NOP_WORD;
                    }
                    break;
                }
                InsnDesc dk = describe_insn(wa, dynamic_sp);
                if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & (UINT64_C(1) << rn1))) break;
            }
        }
    }

    /* 1d2. Fold `tbz/tbnz rD, #0, L` preceded by `uxtb rD, rS`, `ubfx rD, rS, #0, #1`, or
     *      `and rD, rS, #1` -> rewrite branch to test `rS` bit 0 directly, and drop the def when dead. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i] || !is_tb(code[i])) continue;
        if (((bits(code[i], 31, 31) << 5) | bits(code[i], 23, 19)) != 0u) continue;
        int ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) continue;
        uint32_t tpc = targets[jumps[ji].label].pc;
        if (tpc < base_pc) continue;
        uint32_t target_idx = (tpc - base_pc) / 4u;
        if (target_idx > nw) continue;

        for (int step = 0; step < 2; ++step) {
            uint32_t br_reg = bits(code[i], 4, 0);
            bool folded = false;
            for (uint32_t back = 1u; back <= 6u && i >= back; ++back) {
                uint32_t k = i - back;
                if (is_label[k + 1u] || has_reloc[k]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                uint32_t dr = 0, sr = 0, bit = 0;
                bool is_bit0_copy =
                    (is_uxtb(wk, &dr, &sr) && dr == br_reg && sr < 31u) ||
                    (is_ubfx_bit0_1(wk, &dr, &sr) && dr == br_reg && sr < 31u) ||
                    (is_and_single_bit(wk, &dr, &sr, &bit) && bit == 0u && dr == br_reg && sr < 31u);
                if (is_bit0_copy) {
                    bool ok_mid = true;
                    uint64_t sr_m = UINT64_C(1) << sr;
                    for (uint32_t m = k + 1u; m < i; ++m) {
                        if (is_nop(code[m])) continue;
                        if (describe_insn(code[m], dynamic_sp).gpr_write & sr_m) {
                            ok_mid = false;
                            break;
                        }
                    }
                    if (!ok_mid) break;
                    bool drop_def = (dr != sr);
                    if (drop_def) {
                        for (uint32_t m = k + 1u; m < i; ++m) {
                            if (is_nop(code[m])) continue;
                            if (describe_insn(code[m], dynamic_sp).gpr_read & (UINT64_C(1) << dr)) {
                                drop_def = false;
                                break;
                            }
                        }
                    }
                    code[i] = (code[i] & ~0x1fu) | sr;
                    if (drop_def &&
                        check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count,
                                                      jumps, jump_count, dynamic_sp, i, target_idx, dr)) {
                        code[k] = NOP_WORD;
                        folded = true;
                    } else if (!drop_def &&
                               check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count,
                                                             jumps, jump_count, dynamic_sp, i, target_idx, dr)) {
                        bool read_mid = false;
                        for (uint32_t m = k + 1u; m < i; ++m) {
                            if (is_nop(code[m])) continue;
                            if (describe_insn(code[m], dynamic_sp).gpr_read & (UINT64_C(1) << dr)) {
                                read_mid = true;
                                break;
                            }
                        }
                        if (!read_mid) {
                            code[k] = NOP_WORD;
                            folded = true;
                        }
                    }
                    break;
                }
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.barrier || (dk.gpr_write & (UINT64_C(1) << br_reg))) break;
            }
            if (!folded) break;
        }
    }

    /* 1e. General non-adjacent `cmp + cset r, cond + ... + (tbz/tbnz r, #0 | cbz/cbnz r)` -> `b.cc`.
     *     Also handles `tbz/tbnz r, #0, +8; b target` trampoline pairs when target fits 19-bit range! */
    for (uint32_t i = 0; i < nw; ++i) {
        uint32_t wb = code[i];
        if (has_reloc[i]) continue;
        bool is_tramp = false;
        uint32_t br_idx = i;
        int ji = -1;
        uint32_t br_reg = 0;
        bool br_nz = false;

        if (is_tb(wb) || is_cb(wb)) {
            if (is_tb(wb) && (((bits(wb, 31, 31) << 5) | bits(wb, 23, 19)) != 0u)) continue;
            ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
            if (ji < 0) continue;
            br_reg = bits(wb, 4, 0);
            br_nz = bits(wb, 24, 24) != 0;
        } else {
            continue;
        }

        uint32_t label = jumps[ji].label;
        if (label >= target_count || !targets[label].placed) continue;
        uint32_t target_idx = (targets[label].pc >= base_pc) ? (targets[label].pc - base_pc) / 4u : nw;
        if (target_idx > nw) continue;

        /* Walk backward within the same block up to 16 instructions looking for `cset` feeding
         * `br_reg` (directly or through a single `mov`), skipping non-clobbering `add/sub sp`. */
        uint32_t cset_idx = UINT32_MAX, mov_idx = UINT32_MAX;
        uint32_t cond = 0;
        uint32_t search_reg = br_reg;
        uint32_t orig_reg = br_reg;
        uint64_t rmask = UINT64_C(1) << br_reg;
        uint64_t search_mask = rmask;
        bool read_between = false;
        for (uint32_t back = 1u; back <= 16u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xff8003ffu) == 0x910003ffu || (wk & 0xff8003ffu) == 0xd10003ffu)
                continue; /* add/sub sp, sp, #imm does not modify NZCV or GPRs 0..30 */
            uint32_t crd = 0, ccond = 0;
            if (is_cset(wk, &crd, &ccond) && crd == search_reg) {
                cset_idx = k;
                cond = ccond;
                orig_reg = crd;
                break;
            }
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (mov_idx == UINT32_MAX && is_mov_reg(wk, &m64, &mrd, &mrn) &&
                mrd == search_reg && mrn < 29u && mrn != search_reg) {
                mov_idx = k;
                search_reg = mrn;
                search_mask = UINT64_C(1) << mrn;
                continue;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & search_mask)) break;
            if (dk.gpr_read & search_mask) read_between = true;
            if (mov_idx != UINT32_MAX && (dk.gpr_read & rmask)) read_between = true;
        }
        if (cset_idx == UINT32_MAX) continue;
        (void)is_tramp;

        uint32_t final_cond = br_nz ? cond : (cond ^ 1u);
        code[br_idx] = encode_bcond(final_cond);
        jumps[ji].kind = EM_JUMP_BCOND;

        /* Delete `cset` (and optional forwarding `mov`) only when dead on both paths and unread. */
        if (mov_idx == UINT32_MAX) {
            if (!read_between &&
                check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, br_reg)) {
                code[cset_idx] = NOP_WORD;
            }
        } else {
            bool orig_read = false;
            uint64_t om = UINT64_C(1) << orig_reg;
            for (uint32_t m = cset_idx + 1u; m < mov_idx; ++m) {
                if (!is_nop(code[m]) && (describe_insn(code[m], dynamic_sp).gpr_read & om)) { orig_read = true; break; }
            }
            bool br_dead = check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, br_reg);
            if (!read_between && br_dead) {
                code[mov_idx] = NOP_WORD;
                if (!orig_read &&
                    check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, br_idx, target_idx, orig_reg))
                    code[cset_idx] = NOP_WORD;
            }
        }
    }

    /* 1f. Fold inline skip trampoline `tbz/tbnz r, #0, +8; b L` (emitted when !tb_forward_ok)
     *     when preceded by `cset r, cond` with intact flags -> `b.cc L` (19-bit range!). */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (is_label[i + 1u] || has_reloc[i] || has_reloc[i + 1u]) continue;
        uint32_t w0 = code[i], w1 = code[i + 1u];
        if (!is_tb(w0) || !is_b(w1)) continue;
        int64_t skip = (int64_t)((int32_t)(w0 << 13) >> 18) * 4;
        if (skip != 8) continue;
        if (find_jump_at(jumps, jump_count, base_pc + i * 4u) >= 0) continue; /* not an inline skip */
        uint32_t bit = (bits(w0, 31, 31) << 5) | bits(w0, 23, 19);
        if (bit != 0u) continue;
        int ji = find_jump_at(jumps, jump_count, base_pc + (i + 1u) * 4u);
        if (ji < 0) continue;
        uint32_t label = jumps[ji].label;
        if (label >= target_count || !targets[label].placed) continue;
        uint32_t target_idx = (targets[label].pc >= base_pc) ? (targets[label].pc - base_pc) / 4u : nw;
        if (target_idx > nw) continue;

        uint32_t br_reg = bits(w0, 4, 0);
        bool skip_if_nz = bits(w0, 24, 24) != 0; /* branch taken when bit == 0 if skip_if_nz */
        uint64_t rmask = UINT64_C(1) << br_reg;

        uint32_t cset_idx = UINT32_MAX, cond = 0;
        for (uint32_t back = 1u; back <= 16u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            uint32_t crd = 0, ccond = 0;
            if (is_cset(wk, &crd, &ccond) && crd == br_reg) {
                cset_idx = k;
                cond = ccond;
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & rmask)) break;
        }
        if (cset_idx == UINT32_MAX) continue;
        uint32_t take_cond = skip_if_nz ? (cond ^ 1u) : cond;
        code[i] = NOP_WORD;
        code[i + 1u] = encode_bcond(take_cond);
        jumps[ji].kind = EM_JUMP_BCOND;

        bool read_between = false;
        for (uint32_t m = cset_idx + 1u; m < i; ++m) {
            if (is_nop(code[m])) continue;
            InsnDesc dm = describe_insn(code[m], dynamic_sp);
            if (dm.gpr_read & rmask) { read_between = true; break; }
        }
        if (!read_between &&
            check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count, jumps, jump_count, dynamic_sp, i + 1u, target_idx, br_reg)) {
            code[cset_idx] = NOP_WORD;
        }
    }

    /* 1g. Forward `fmov dS/sS, #imm8` (or `fmov dS/sS, xzr/wzr`) through a frame-slot
     *     store `str dS/sS, [sp/x29, #off]` to subsequent `ldr dT/sT, [sp/x29, #off]`
     *     in the same basic block -> `fmov dT/sT, #imm8` (eliminates STLF stall & load). */
    {
        typedef struct FpConstSlot {
            bool valid;
            bool base_sp;
            int64_t off;
            uint32_t size;
            uint32_t fmov_tmpl; /* encoded fmov with rd=0 */
        } FpConstSlot;
        FpConstSlot slots[8];
        uint32_t fpr_tmpl[32];
        uint32_t fpr_sz[32];
        uint32_t fpr_valid = 0;
        memset(slots, 0, sizeof(slots));
        for (uint32_t i = 0; i < nw; ++i) {
            if (is_label[i] || has_reloc[i]) {
                fpr_valid = 0;
                memset(slots, 0, sizeof(slots));
                if (has_reloc[i]) continue;
            }
            uint32_t w = code[i];
            if (is_nop(w)) continue;
            /* fmov d/s, #imm8 */
            if ((w & 0x5f201fe0u) == 0x1e201000u && bits(w, 23, 22) <= 1u) {
                uint32_t rd = bits(w, 4, 0);
                uint32_t sz = bits(w, 23, 22) == 1u ? 8u : 4u;
                fpr_tmpl[rd] = w & ~0x1fu;
                fpr_sz[rd] = sz;
                fpr_valid |= 1u << rd;
                continue;
            }
            /* fmov d/s, xzr/wzr */
            if ((w & 0xffffffe0u) == 0x9e6703e0u || (w & 0xffffffe0u) == 0x1e2703e0u) {
                uint32_t rd = bits(w, 4, 0);
                uint32_t sz = (w >> 31) ? 8u : 4u;
                fpr_tmpl[rd] = w & ~0x1fu;
                fpr_sz[rd] = sz;
                fpr_valid |= 1u << rd;
                continue;
            }
            InsnDesc d = describe_insn(w, dynamic_sp);
            if (d.barrier) {
                fpr_valid = 0;
                memset(slots, 0, sizeof(slots));
                continue;
            }
            /* FP store/load to known frame slot (4 or 8 byte scalar). */
            bool is_fp_uimm = (w & 0x3f000000u) == 0x3d000000u;
            bool is_fp_unsc = (w & 0x3f200c00u) == 0x3c000000u;
            if ((is_fp_uimm || is_fp_unsc) && d.mem_known && (d.mem_size == 4u || d.mem_size == 8u)) {
                uint32_t rt = bits(w, 4, 0);
                if (d.mem_store) {
                    /* Invalidate overlapping slots first. */
                    for (uint32_t s = 0; s < 8u; ++s) {
                        if (slots[s].valid && slots[s].base_sp == d.mem_base_sp &&
                            d.mem_off < slots[s].off + (int64_t)slots[s].size &&
                            slots[s].off < d.mem_off + (int64_t)d.mem_size)
                            slots[s].valid = false;
                    }
                    if ((fpr_valid & (1u << rt)) && fpr_sz[rt] == d.mem_size) {
                        uint32_t pick = 0;
                        for (uint32_t s = 0; s < 8u; ++s) {
                            if (!slots[s].valid) { pick = s; break; }
                        }
                        slots[pick] = (FpConstSlot){
                            .valid = true,
                            .base_sp = d.mem_base_sp,
                            .off = d.mem_off,
                            .size = d.mem_size,
                            .fmov_tmpl = fpr_tmpl[rt],
                        };
                    }
                } else if (d.mem_load) {
                    bool replaced = false;
                    for (uint32_t s = 0; s < 8u; ++s) {
                        if (slots[s].valid && slots[s].base_sp == d.mem_base_sp &&
                            slots[s].off == d.mem_off && slots[s].size == d.mem_size) {
                            code[i] = slots[s].fmov_tmpl | rt;
                            fpr_tmpl[rt] = slots[s].fmov_tmpl;
                            fpr_sz[rt] = slots[s].size;
                            fpr_valid |= 1u << rt;
                            replaced = true;
                            break;
                        }
                    }
                    if (!replaced) fpr_valid &= ~(1u << rt);
                }
                continue;
            }
            /* Any other store invalidates overlapping (or all unknown) slots. */
            if (d.mem_store) {
                for (uint32_t s = 0; s < 8u; ++s) {
                    if (!slots[s].valid) continue;
                    if (!d.mem_known || (slots[s].base_sp == d.mem_base_sp &&
                        d.mem_off < slots[s].off + (int64_t)slots[s].size &&
                        slots[s].off < d.mem_off + (int64_t)d.mem_size))
                        slots[s].valid = false;
                }
            }
            fpr_valid &= ~d.fpr_write;
        }
    }

    /* 1h. Eliminate any remaining dead `cset rd, cond` whose dest reg is never read
     *     on any reachable path before being overwritten or killed. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t rd = 0, cond = 0;
        if (!is_cset(code[i], &rd, &cond) || rd >= 29u || rd == 18u) continue;
        if (reg_dead_from(code, base_pc, nw, i + 1u, rd, is_label,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
            code[i] = NOP_WORD;
        }
    }

    /* 1i. Fold `tbz/tbnz r, #b, next_inst; b target` -> `tbnz/tbz r, #b, target; nop`
     *     (and likewise `cbz/cbnz` + `b`, `b.cond` + `b`) when `next_inst` is i+2 and i+1 is not a branch target. */
    bool folded_1i = false;
    for (uint32_t i = 0; i + 2u < nw; ++i) {
        if (is_br_target[i + 1u] || has_reloc[i] || has_reloc[i + 1u]) continue;
        uint32_t w0 = code[i], w1 = code[i + 1u];
        if (!is_cond_branch(w0) || !is_b(w1)) continue;
        int j1 = find_jump_at(jumps, jump_count, base_pc + (i + 1u) * 4u);
        if (j1 < 0) continue;
        uint32_t tgt_lbl = jumps[j1].label;
        if (tgt_lbl >= target_count || !targets[tgt_lbl].placed) continue;
        int j0 = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        bool skip_next = false;
        if (j0 >= 0) {
            uint32_t l0 = jumps[j0].label;
            if (l0 < target_count && targets[l0].placed &&
                targets[l0].pc == base_pc + (i + 2u) * 4u)
                skip_next = true;
        } else {
            int64_t delta = is_tb(w0) ? (int64_t)((int32_t)(w0 << 13) >> 18) * 4
                                      : (int64_t)((int32_t)(w0 << 8) >> 13) * 4;
            if (delta == 8) skip_next = true;
        }
        if (!skip_next) continue;
        /* Do not invert `b.cc l_cold; b l_hot` into fallthrough-to-trap; let hot/cold layout
         * sink the `brk` block and drop `b l_hot` instead. */
        if (is_brk(code[i + 2u])) continue;
        int64_t dist = (int64_t)targets[tgt_lbl].pc - (int64_t)(base_pc + i * 4u);
        uint32_t new_w = 0;
        uint8_t new_kind = 0;
        if (is_tb(w0)) {
            if (dist < -30000 || dist > 30000) continue;
            new_w = (w0 ^ 0x01000000u) & 0xfff8001fu;
            new_kind = EM_JUMP_TB;
        } else if (is_cb(w0)) {
            if (dist < -1000000 || dist > 1000000) continue;
            new_w = (w0 ^ 0x01000000u) & 0xff00001fu;
            new_kind = EM_JUMP_CB;
        } else {
            if (dist < -1000000 || dist > 1000000) continue;
            new_w = (w0 ^ 1u) & 0xff00001fu;
            new_kind = EM_JUMP_BCOND;
        }
        code[i] = new_w;
        code[i + 1u] = NOP_WORD;
        if (j0 >= 0) jumps[j0].label = UINT32_MAX;
        jumps[j1].at = base_pc + i * 4u;
        jumps[j1].kind = new_kind;
        folded_1i = true;
    }
    if (folded_1i) {
        uint32_t out = 0;
        for (uint32_t j = 0; j < jump_count; ++j) {
            if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
        }
        jump_count = out;
        *jump_count_p = out;
    }

    /* 1j. Fold `movz xT/wT, #imm; ... madd/mul xD/wD, xN/wN, xT/wT, xA/wA`
     *     for powers of two (and 3, 5, 9 when ra == 31) into shift / add-shifted. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w = code[i];
        bool mul64 = (w & 0xffe08000u) == 0x9b000000u;
        bool mul32 = (w & 0xffe08000u) == 0x1b000000u;
        if (!mul64 && !mul32) continue;
        uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), ra = bits(w, 14, 10), rm = bits(w, 20, 16);
        if (rd >= 31u || rn >= 31u || rm >= 31u) continue;
        for (uint32_t back = 1u; back <= 32u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            bool is64 = false;
            uint32_t md = 0, imm = 0;
            bool is_p2 = false;
            bool is_small_addsh = false;
            if (is_movz_imm16(wk, &is64, &md, &imm) && (is64 || mul32) &&
                (md == rm || md == rn) && imm > 0u) {
                is_p2 = (imm & (imm - 1u)) == 0u;
                is_small_addsh = (ra == 31u) && (imm == 3u || imm == 5u || imm == 9u);
            }
            if (is_p2 || is_small_addsh) {
                uint32_t other = (md == rm) ? rn : rm;
                uint32_t sf = mul64 ? 0x80000000u : 0u;
                /* Verify `md` wasn't overwritten between k+1 and i-1, and track
                 * whether any intervening instruction still reads `md` before
                 * deciding whether `code[k]` may be removed as dead. */
                bool clobbered = false;
                bool read_between = false;
                uint64_t mmask = UINT64_C(1) << md;
                for (uint32_t m = k + 1u; m < i; ++m) {
                    if (is_nop(code[m])) continue;
                    InsnDesc dm = describe_insn(code[m], dynamic_sp);
                    if (dm.barrier || (dm.gpr_write & mmask)) { clobbered = true; break; }
                    if (dm.gpr_read & mmask) read_between = true;
                }
                if (clobbered) break;
                if (is_p2) {
                    uint32_t sh = (uint32_t)__builtin_ctz(imm);
                    uint32_t width = mul64 ? 64u : 32u;
                    if (sh >= width) break;
                    if (sh == 0u) {
                        code[i] = (ra == 31u)
                            ? (sf | 0x2a0003e0u | (other << 16) | rd)          /* mov rd, other */
                            : (sf | 0x0b000000u | (other << 16) | (ra << 5) | rd); /* add rd, ra, other */
                    } else if (ra == 31u) {
                        uint32_t nbit = mul64 ? (1u << 22) : 0u;
                        code[i] = sf | 0x53000000u | nbit | (((width - sh) & (width - 1u)) << 16) |
                                  ((width - 1u - sh) << 10) | (other << 5) | rd; /* lsl rd, other, #sh */
                    } else {
                        code[i] = sf | 0x0b000000u | (other << 16) | (sh << 10) | (ra << 5) | rd;
                    }
                } else {
                    uint32_t sh = (imm == 3u) ? 1u : (imm == 5u) ? 2u : 3u;
                    code[i] = sf | 0x0b000000u | (other << 16) | (sh << 10) | (other << 5) | rd;
                }
                if (!read_between &&
                    reg_dead_from(code, base_pc, nw, i + 1u, md, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[k] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if ((dk.gpr_write & (UINT64_C(1) << rm)) && (dk.gpr_write & (UINT64_C(1) << rn))) break;
        }
    }

    /* 1k. Fold `mov xD, xS; blr xD` -> `blr xS` (xD < 18 is clobbered by blr). */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (is_label[i + 1u] || has_reloc[i] || has_reloc[i + 1u]) continue;
        uint32_t wb = code[i + 1u];
        if ((wb & 0xfffffc1fu) != 0xd63f0000u) continue; /* blr xN */
        uint32_t bn = bits(wb, 9, 5);
        bool m64 = false;
        uint32_t mrd = 0, mrm = 0;
        if (is_mov_reg(code[i], &m64, &mrd, &mrm) && m64 && mrd == bn &&
            mrm < 31u && mrm != 18u && mrm != mrd) {
            code[i + 1u] = 0xd63f0000u | (mrm << 5);
            if (mrd < 18u || reg_dead_from(code, base_pc, nw, i + 2u, mrd, is_label,
                                           targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[i] = NOP_WORD;
            }
        }
    }

    /* 1l. Forward single-BB `mov xD, xS` into subsequent `cmp`/`cmn`, register-offset
     *     `ldr`/`ldrb`/`ldrh`, and shifted-reg `add`/`sub`, deleting `mov` when xD is dead. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        bool m64 = false;
        uint32_t md = 0, ms = 0;
        if (!is_mov_reg(code[i], &m64, &md, &ms) || !m64 || md >= 29u || ms >= 29u || md == ms)
            continue;
        uint64_t dmask = UINT64_C(1) << md;
        uint64_t smask = UINT64_C(1) << ms;
        bool replaced_any = false;
        uint32_t seen_real_n = 0u;
        for (uint32_t k = i + 1u; k < nw && seen_real_n < 14u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen_real_n++;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            /* Substitute md -> ms in safe register-use positions. */
            if ((wk & 0x7f800000u) == 0x71000000u && bits(wk, 4, 0) == 31u &&
                bits(wk, 31, 31) == 1u && bits(wk, 9, 5) == md) {
                /* 64-bit cmp/cmn imm */
                code[k] = (wk & ~(0x1fu << 5)) | (ms << 5);
                replaced_any = true;
            } else if ((wk & 0x7f200000u) == 0x6b000000u && bits(wk, 4, 0) == 31u &&
                       bits(wk, 31, 31) == 1u && (bits(wk, 9, 5) == md || bits(wk, 20, 16) == md)) {
                /* 64-bit cmp/cmn shifted reg */
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == md) nw_k = (nw_k & ~(0x1fu << 5)) | (ms << 5);
                if (bits(nw_k, 20, 16) == md) nw_k = (nw_k & ~(0x1fu << 16)) | (ms << 16);
                code[k] = nw_k;
                replaced_any = true;
            } else if ((((wk & 0x1f200000u) == 0x0b000000u && !bits(wk, 29, 29)) ||
                        ((wk & 0x1f000000u) == 0x0a000000u && bits(wk, 30, 29) != 3u)) &&
                       (bits(wk, 9, 5) == md || bits(wk, 20, 16) == md)) {
                /* Non-flag-setting shifted-reg add/sub/and/orr/eor (32- or 64-bit) */
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == md) nw_k = (nw_k & ~(0x1fu << 5)) | (ms << 5);
                if (bits(nw_k, 20, 16) == md) nw_k = (nw_k & ~(0x1fu << 16)) | (ms << 16);
                code[k] = nw_k;
                replaced_any = true;
            } else if ((wk & 0x3f20fc00u) == 0x38206800u && bits(wk, 23, 22) == 1u &&
                       (bits(wk, 9, 5) == md || bits(wk, 20, 16) == md)) {
                /* GPR register-offset load (option=011 LSL, S=0) */
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == md) nw_k = (nw_k & ~(0x1fu << 5)) | (ms << 5);
                if (bits(nw_k, 20, 16) == md) nw_k = (nw_k & ~(0x1fu << 16)) | (ms << 16);
                code[k] = nw_k;
                replaced_any = true;
            } else if ((wk & 0x3f800000u) == 0x39000000u && bits(wk, 23, 22) == 1u &&
                       bits(wk, 9, 5) == md) {
                /* GPR unsigned-offset load (ldr/ldrh/ldrb) base register */
                code[k] = (wk & ~(0x1fu << 5)) | (ms << 5);
                replaced_any = true;
            } else if (dk.gpr_read & dmask) {
                break; /* md used in another op before overwrite */
            }
            if ((dk.gpr_write & dmask) || (dk.gpr_write & smask)) break;
        }
        if (replaced_any &&
            reg_dead_from(code, base_pc, nw, i + 1u, md, is_label,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
            code[i] = NOP_WORD;
        }
    }

    /* 1m. Redundant narrow-integer extensions inside a basic block:
     *     - uxtb wR, wR; sxtb xD/wD, wR -> drop uxtb
     *     - uxth wR, wR; sxth xD/wD, wR -> drop uxth
     *     - ubfx xR/wR, xS/wS, #0, #16; uxtb wD, wR -> uxtb wD, wS (drop ubfx if dead)
     *     - ubfx xR/wR, xS/wS, #0, #16; add/sub r1, r0, ... -> feed s0 when r1 is low-16-only
     *     - sxth xT, wS; asr xT, xT, #k (1 <= k < 16) -> sbfx xT, xS, #k, #(16-k)
     *     - lsr wR, wS, #sh1; ubfx wD, wR, #sh2, #w -> ubfx wD, wS, #(sh1+sh2), #w */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w0 = code[i];
        uint32_t r0 = 0, s0 = 0;
        bool is_ubfx16 = ((w0 & 0x7fbffc00u) == 0x53003c00u) && (bits(w0, 31, 31) == bits(w0, 22, 22));
        bool is_uxtb0 = is_ubfx16 ? false : is_uxtb(w0, &r0, &s0);
        if (is_ubfx16) { r0 = bits(w0, 4, 0); s0 = bits(w0, 9, 5); }
        bool is_sxth0 = ((w0 & 0x7fbffc00u) == 0x13003c00u) && (bits(w0, 31, 31) == bits(w0, 22, 22));
        if (is_sxth0) { r0 = bits(w0, 4, 0); s0 = bits(w0, 9, 5); }
        bool is_lsr32 = (w0 & 0x7f80fc00u) == 0x53007c00u && bits(w0, 31, 31) == 0u &&
                        bits(w0, 22, 22) == 0u;
        if (is_lsr32) { r0 = bits(w0, 4, 0); s0 = bits(w0, 9, 5); }
        if (!is_uxtb0 && !is_ubfx16 && !is_sxth0 && !is_lsr32) continue;
        if (r0 >= 31u || s0 >= 31u) continue;
        uint64_t rmask = UINT64_C(1) << r0;
        uint64_t smask = UINT64_C(1) << s0;
        uint32_t seen_real = 0u;
        bool seen_r0_read = false;
        for (uint32_t k = i + 1u; k < nw && seen_real < 16u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen_real++;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if (is_lsr32 && (wk & 0xff800000u) == 0x53000000u &&
                bits(wk, 9, 5) == r0 && bits(wk, 4, 0) < 31u) {
                uint32_t sh1 = bits(w0, 21, 16);
                uint32_t immr2 = bits(wk, 21, 16);
                uint32_t imms2 = bits(wk, 15, 10);
                uint32_t dr = bits(wk, 4, 0);
                if (imms2 >= immr2 && imms2 < 32u && sh1 + imms2 < 32u) {
                    uint32_t nimmr = sh1 + immr2;
                    uint32_t nimms = sh1 + imms2;
                    code[k] = 0x53000000u | (nimmr << 16) | (nimms << 10) | (s0 << 5) | dr;
                    if (!seen_r0_read &&
                        (dr == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                                   targets, target_count, jumps, jump_count, dynamic_sp, 0))) {
                        code[i] = NOP_WORD;
                    }
                    break;
                }
            }
            if (!seen_r0_read && is_ubfx16 && (wk & 0x1f200000u) == 0x0b000000u && !bits(wk, 29, 29) &&
                (bits(wk, 9, 5) == r0 || bits(wk, 20, 16) == r0) &&
                bits(wk, 4, 0) < 31u && bits(wk, 23, 22) != 3u) {
                /* Low-16 modular arithmetic: if every read of dst before overwrite
                 * only observes bits [0..15] (uxth/sxth/ubfx#0,#16/uxtb/sxtb), then
                 * feeding s0 directly into non-flag-setting add/sub (LSL/LSR=0..15
                 * — strictly LSL or shift==0) produces identical bits [0..15]. */
                uint32_t sh_t = bits(wk, 23, 22);
                uint32_t sh_a = bits(wk, 15, 10);
                uint32_t d1 = bits(wk, 4, 0);
                if ((sh_t == 0u || sh_a == 0u) &&
                    (d1 == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                               targets, target_count, jumps, jump_count, dynamic_sp, 0))) {
                    uint64_t d1mask = UINT64_C(1) << d1;
                    bool has_use = false, low16_only = true, closed = false;
                    uint32_t m_real = 0u;
                    for (uint32_t m = k + 1u; m < nw && m_real < 28u; ++m) {
                        if (is_label[m] || has_reloc[m]) break;
                        uint32_t wm = code[m];
                        if (is_nop(wm)) continue;
                        m_real++;
                        InsnDesc dm = describe_insn(wm, dynamic_sp);
                        if (dm.barrier) break;
                        if (dm.gpr_read & d1mask) {
                            bool ok_u = (((wm & 0x7fbffc00u) == 0x53003c00u) ||
                                         ((wm & 0x7fbffc00u) == 0x13003c00u) ||
                                         ((wm & 0x7fbffc00u) == 0x53001c00u) ||
                                         ((wm & 0x7fbffc00u) == 0x13001c00u)) &&
                                        bits(wm, 31, 31) == bits(wm, 22, 22) &&
                                        bits(wm, 9, 5) == d1;
                            if (!ok_u) { low16_only = false; break; }
                            has_use = true;
                        }
                        if (dm.gpr_write & d1mask) { closed = true; break; }
                    }
                    if (has_use && low16_only && closed) {
                        uint32_t nw_k = wk;
                        if (bits(nw_k, 9, 5) == r0) nw_k = (nw_k & ~(0x1fu << 5)) | (s0 << 5);
                        if (bits(nw_k, 20, 16) == r0) nw_k = (nw_k & ~(0x1fu << 16)) | (s0 << 16);
                        code[k] = nw_k;
                        code[i] = NOP_WORD;
                        break;
                    }
                }
            }
            if (is_uxtb0 && (wk & 0x7fbffc00u) == 0x13001c00u &&
                bits(wk, 31, 31) == bits(wk, 22, 22) && bits(wk, 9, 5) == r0) {
                /* uxtb r0, s0; sxtb d, r0 -> sxtb d, s0 */
                code[k] = (wk & ~(0x1fu << 5)) | (s0 << 5);
                if (reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = NOP_WORD;
                }
                break;
            }
            if (is_ubfx16 && (wk & 0x7fbffc00u) == 0x13003c00u &&
                bits(wk, 31, 31) == bits(wk, 22, 22) && bits(wk, 9, 5) == r0) {
                /* uxth r0, s0; sxth d, r0 -> sxth d, s0 */
                uint32_t dr = bits(wk, 4, 0);
                code[k] = (wk & ~(0x1fu << 5)) | (s0 << 5);
                if (!seen_r0_read &&
                    (dr == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                               targets, target_count, jumps, jump_count, dynamic_sp, 0))) {
                    code[i] = NOP_WORD;
                }
                break;
            }
            if (is_ubfx16 && is_uxtb(wk, NULL, NULL) && bits(wk, 9, 5) == r0) {
                /* ubfx/uxth r0, s0, #0, #16; uxtb d, r0 -> uxtb d, s0 */
                uint32_t dr = bits(wk, 4, 0);
                code[k] = (wk & ~(0x1fu << 5)) | (s0 << 5);
                if (!seen_r0_read &&
                    (dr == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                               targets, target_count, jumps, jump_count, dynamic_sp, 0))) {
                    code[i] = NOP_WORD;
                }
                break;
            }
            if (is_sxth0 && bits(wk, 31, 31) == bits(w0, 31, 31) &&
                (wk & 0x7f800000u) == 0x13000000u && bits(wk, 22, 22) == bits(wk, 31, 31) &&
                bits(wk, 9, 5) == r0 && bits(wk, 4, 0) < 31u) {
                /* sxth r0, s0; asr d, r0, #sh (sh < 16) -> sbfx d, s0, #sh, #(16-sh) */
                uint32_t sh = bits(wk, 21, 16);
                uint32_t width = bits(wk, 31, 31) ? 64u : 32u;
                uint32_t expected_imms = width - 1u;
                if (sh >= 1u && sh < 16u && bits(wk, 15, 10) == expected_imms) {
                    uint32_t rd = bits(wk, 4, 0);
                    uint32_t sf = bits(wk, 31, 31) ? 0x80400000u : 0u;
                    code[k] = sf | 0x13000000u | (sh << 16) | (15u << 10) | (s0 << 5) | rd;
                    if (rd == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                        code[i] = NOP_WORD;
                    }
                    break;
                }
            }
            if ((dk.gpr_write & rmask) || (dk.gpr_write & smask)) break;
            if (dk.gpr_read & rmask) {
                if (!is_lsr32 && !is_ubfx16) break;
                seen_r0_read = true;
            }
        }
    }

    /* 1n. Narrow-int extract/extend cleanups:
     *     - sbfx r0, s0, #sh, #8; uxtb d, r0 -> ubfx d, s0, #sh, #8
     *     - sbfx r0, s0, #sh, #16; uxth d, r0 -> ubfx d, s0, #sh, #16
     *     - uxtb r0, s0; orr wD, wN, wR0, lsl #24 (rn != r0) -> orr wD, wN, wS0, lsl #24 */
    uint32_t *u8_at = compute_u8_regs_at_insn(code, base_pc, nw, is_label,
                                              targets, target_count, jumps, jump_count,
                                              dynamic_sp, scratch);
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w0 = code[i];
        bool is_sbfx0 = (w0 & 0x7f800000u) == 0x13000000u &&
                        bits(w0, 22, 22) == bits(w0, 31, 31);
        uint32_t r0 = 0, s0 = 0;
        bool is_uxtb0 = is_sbfx0 ? false : is_uxtb(w0, &r0, &s0);
        if (is_sbfx0) {
            uint32_t immr = bits(w0, 21, 16);
            uint32_t imms = bits(w0, 15, 10);
            uint32_t width = bits(w0, 31, 31) ? 64u : 32u;
            if (imms < immr || imms >= width || (imms - immr + 1u != 8u && imms - immr + 1u != 16u))
                is_sbfx0 = false;
            else {
                r0 = bits(w0, 4, 0);
                s0 = bits(w0, 9, 5);
            }
        }
        if (!is_sbfx0 && !is_uxtb0) continue;
        if (r0 >= 31u || s0 >= 31u) continue;
        uint64_t rmask = UINT64_C(1) << r0;
        uint64_t smask = UINT64_C(1) << s0;
        uint32_t seen_real_n = 0u;
        for (uint32_t k = i + 1u; k < nw && seen_real_n < 14u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen_real_n++;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if (is_sbfx0) {
                uint32_t immr = bits(w0, 21, 16);
                uint32_t imms = bits(w0, 15, 10);
                uint32_t fw = imms - immr + 1u;
                uint32_t dr = 0, sr = 0;
                bool is_uxthk = (wk & 0x7fbffc00u) == 0x53003c00u &&
                                bits(wk, 31, 31) == bits(wk, 22, 22);
                bool match = (fw == 8u && is_uxtb(wk, &dr, &sr) && sr == r0) ||
                             (fw == 16u && is_uxthk && bits(wk, 9, 5) == r0);
                if (match) {
                    if (is_uxthk) dr = bits(wk, 4, 0);
                    if (dr < 31u) {
                        bool need64 = (imms >= 32u);
                        uint32_t sf = need64 ? 0x80400000u : 0u;
                        code[k] = sf | 0x53000000u | (immr << 16) | (imms << 10) | (s0 << 5) | dr;
                        if (dr == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                                      targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                            code[i] = NOP_WORD;
                        }
                        break;
                    }
                }
            }
            if (is_uxtb0 && (wk & 0xffe0fc00u) == 0x2a006000u &&
                bits(wk, 20, 16) == r0 && bits(wk, 9, 5) != r0) {
                /* uxtb r0, s0; orr wD, wN, wR0, lsl #24 -> orr wD, wN, wS0, lsl #24 */
                uint32_t dr = bits(wk, 4, 0);
                code[k] = (wk & ~(0x1fu << 16)) | (s0 << 16);
                if (dr == r0 || reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = NOP_WORD;
                }
                break;
            }
            if (is_uxtb0 && (wk & 0xffe00000u) == 0x2a000000u &&
                bits(wk, 20, 16) == r0 && bits(wk, 9, 5) != r0 && bits(wk, 4, 0) == bits(wk, 9, 5) &&
                bits(wk, 4, 0) != r0 && bits(wk, 4, 0) != s0 && bits(wk, 4, 0) < 31u) {
                /* uxtb r0, s0; orr wD, wD, wR0, lsl #sh (sh in {8, 16}) -> bfi wD, wS0, #sh, #8
                 * when bits [sh..sh+7] of wD are known zero from immediately preceding byte/halfword ops. */
                uint32_t sh = bits(wk, 15, 10);
                uint32_t dr = bits(wk, 4, 0);
                if (sh == 8u || sh == 16u) {
                    uint32_t zero_lo = 32u;
                    for (uint32_t m = k; m-- > 0 && !is_label[m];) {
                        uint32_t wm = code[m];
                        if (is_nop(wm)) continue;
                        InsnDesc dm = describe_insn(wm, dynamic_sp);
                        if (!(dm.gpr_write & (UINT64_C(1) << dr))) continue;
                        uint32_t tr = 0, ts = 0;
                        if (is_uxtb(wm, &tr, &ts) && tr == dr) { zero_lo = 8u; break; }
                        if ((wm & 0x7fbffc00u) == 0x53003c00u && bits(wm, 4, 0) == dr) { zero_lo = 16u; break; }
                        if ((wm & 0xffe00000u) == 0x2a000000u && bits(wm, 4, 0) == dr &&
                            bits(wm, 9, 5) == dr && bits(wm, 15, 10) == 8u && sh == 16u) {
                            /* Only skip `orr wD, wD, wM, lsl #8` if wM is provably zero-extended
                             * from 8 bits so bits [16..31] stay zero. */
                            uint32_t mr = bits(wm, 20, 16);
                            bool mr_u8 = (u8_at && mr < 31u && ((u8_at[m] >> mr) & 1u) != 0);
                            if (mr_u8) continue;
                        }
                        if ((wm & 0xffc00000u) == 0x33000000u && bits(wm, 4, 0) == dr &&
                            bits(wm, 21, 16) == 24u && bits(wm, 15, 10) == 7u && sh == 16u) {
                            continue;
                        }
                        break;
                    }
                    if (sh >= zero_lo) {
                        uint32_t immr = (32u - sh) & 31u;
                        code[k] = 0x33000000u | (immr << 16) | (7u << 10) | (s0 << 5) | dr;
                        if (reg_dead_from(code, base_pc, nw, k + 1u, r0, is_label,
                                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                            code[i] = NOP_WORD;
                        }
                        break;
                    }
                }
            }
            if ((dk.gpr_read & rmask) || (dk.gpr_write & rmask) || (dk.gpr_write & smask)) break;
        }
    }

    /* 1n. Sink `op rT, ...; [safe]; mov xD, xT` -> `op rD, ...; nop` when rT is dead after mov. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        bool m64 = false;
        uint32_t md = 0, ms = 0;
        if (!is_mov_reg(code[i], &m64, &md, &ms) || !m64 ||
            md >= 29u || md == 18u || ms >= 29u || ms == 18u || md == ms)
            continue;
        uint64_t dmask = UINT64_C(1) << md;
        uint64_t smask = UINT64_C(1) << ms;
        bool hit_producer = false;
        uint32_t prod_idx = 0u;
        for (uint32_t back = 1u; back <= 8u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if ((dk.gpr_write & smask) != 0) {
                if (is_safe_gpr_rd_rewrite(wk) && bits(wk, 4, 0) == ms &&
                    (dk.gpr_write == smask) && !dk.writes_sp && !dk.writes_nzcv) {
                    prod_idx = k;
                    hit_producer = true;
                }
                break;
            }
            if ((dk.gpr_read & (dmask | smask)) || (dk.gpr_write & dmask)) break;
        }
        if (!hit_producer) continue;
        bool ms_dead = reg_dead_from(code, base_pc, nw, i + 1u, ms, is_label,
                                     targets, target_count, jumps, jump_count, dynamic_sp, 0);
        if (!ms_dead && ms >= 2u && ms <= 8u && g_dead_fn && g_dead_sec) {
            uint32_t ret_dead_mask = compute_ret_dead_mask(g_dead_fn);
            uint32_t blr_read_mask = 0x1fcu;
            bool blr_exact = compute_blr_gpr_read_mask(g_dead_fn, &blr_read_mask);
            if (ret_dead_mask || blr_exact) {
                if (!strict_visits) strict_visits = new_visits(scratch, nw);
                else reset_visits(strict_visits, nw);
                uint32_t steps = 512u;
                ms_dead = reg_dead_strict_rec(g_dead_fn, g_dead_sec, code, base_pc, nw,
                                              i + 1u, ms, ret_dead_mask, blr_exact, blr_read_mask,
                                              is_label, targets, target_count, jumps, jump_count,
                                              dynamic_sp, strict_visits, &steps);
            }
        }
        if (!ms_dead) continue;
        code[prod_idx] = (code[prod_idx] & ~0x1fu) | md;
        code[i] = NOP_WORD;
    }

    /* 1o. Forward scalar `fmov dD/sD, dS/sS` into same-width scalar FP reads within the BB,
     *     then sink `op dT/sT, ...; [safe]; fmov dD/sD, dT/sT` -> `op dD/sD, ...; nop`. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        bool is64 = false;
        uint32_t fd = 0, fs = 0;
        if (!is_fmov_reg_scalar(code[i], &is64, &fd, &fs) || fd == fs) continue;
        uint32_t dmask = 1u << fd, smask = 1u << fs;
        uint32_t want_type = is64 ? 1u : 0u;
        uint32_t want_sz = is64 ? 3u : 2u;
        bool replaced_any = false;
        uint32_t seen_real = 0u;
        for (uint32_t k = i + 1u; k < nw && seen_real < 14u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen_real++;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if ((wk & 0x5f200c00u) == 0x1e200800u && bits(wk, 23, 22) == want_type &&
                (bits(wk, 9, 5) == fd || bits(wk, 20, 16) == fd)) {
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == fd) nw_k = (nw_k & ~(0x1fu << 5)) | (fs << 5);
                if (bits(nw_k, 20, 16) == fd) nw_k = (nw_k & ~(0x1fu << 16)) | (fs << 16);
                code[k] = nw_k;
                replaced_any = true;
            } else if ((wk & 0x5f200000u) == 0x1f000000u && bits(wk, 23, 22) == want_type &&
                       (bits(wk, 9, 5) == fd || bits(wk, 20, 16) == fd || bits(wk, 14, 10) == fd)) {
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == fd) nw_k = (nw_k & ~(0x1fu << 5)) | (fs << 5);
                if (bits(nw_k, 20, 16) == fd) nw_k = (nw_k & ~(0x1fu << 16)) | (fs << 16);
                if (bits(nw_k, 14, 10) == fd) nw_k = (nw_k & ~(0x1fu << 10)) | (fs << 10);
                code[k] = nw_k;
                replaced_any = true;
            } else if ((wk & 0x5f207c00u) == 0x1e204000u && bits(wk, 23, 22) == want_type &&
                       bits(wk, 9, 5) == fd) {
                code[k] = (wk & ~(0x1fu << 5)) | (fs << 5);
                replaced_any = true;
            } else if ((wk & 0x5f20fc00u) == 0x1e202000u && bits(wk, 23, 22) == want_type &&
                       (bits(wk, 9, 5) == fd || (!bits(wk, 3, 3) && bits(wk, 20, 16) == fd))) {
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == fd) nw_k = (nw_k & ~(0x1fu << 5)) | (fs << 5);
                if (!bits(nw_k, 3, 3) && bits(nw_k, 20, 16) == fd)
                    nw_k = (nw_k & ~(0x1fu << 16)) | (fs << 16);
                code[k] = nw_k;
                replaced_any = true;
            } else if (((wk & 0x3f800000u) == 0x3d000000u || (wk & 0x3f20ec00u) == 0x3c206800u) &&
                       bits(wk, 23, 22) == 0u && bits(wk, 31, 30) == want_sz &&
                       bits(wk, 4, 0) == fd) {
                code[k] = (wk & ~0x1fu) | fs;
                replaced_any = true;
            } else if (dk.fpr_read & dmask) {
                break;
            }
            if (dk.fpr_write & (dmask | smask)) break;
        }
        if (replaced_any &&
            fpr_dead_from(code, base_pc, nw, i + 1u, fd, targets, target_count, jumps, jump_count, dynamic_sp)) {
            code[i] = NOP_WORD;
        }
    }
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        bool is64 = false;
        uint32_t fd = 0, fs = 0;
        if (!is_fmov_reg_scalar(code[i], &is64, &fd, &fs) || fd == fs) continue;
        uint32_t dmask = 1u << fd, smask = 1u << fs;
        bool hit_producer = false;
        uint32_t prod_idx = 0u;
        for (uint32_t back = 1u; back <= 8u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if ((dk.fpr_write & smask) != 0) {
                if (is_safe_fpr_rd_rewrite(wk, is64) && bits(wk, 4, 0) == fs &&
                    (dk.fpr_write == smask) && !dk.writes_nzcv) {
                    prod_idx = k;
                    hit_producer = true;
                }
                break;
            }
            if ((dk.fpr_read & (dmask | smask)) || (dk.fpr_write & dmask)) break;
        }
        if (!hit_producer) continue;
        if (!fpr_dead_from(code, base_pc, nw, i + 1u, fs, targets, target_count, jumps, jump_count, dynamic_sp))
            continue;
        code[prod_idx] = (code[prod_idx] & ~0x1fu) | fd;
        code[i] = NOP_WORD;
    }

    /* 1p. Forward identical scalar `fmov dD/sD, dS/sS` across a merge label when EVERY
     *     incoming predecessor ends with that exact same `fmov` and `dD/sD` is dead after use. */
    for (uint32_t m = 1u; m < nw; ++m) {
        if (!is_label[m] || has_reloc[m]) continue;
        /* Collect all predecessors of `m` (fallthrough + tracked jumps). */
        uint32_t preds[16];
        uint32_t np = 0;
        bool ok_preds = true;
        uint32_t prev = m - 1u;
        while (prev > 0u && is_nop(code[prev]) && !is_label[prev]) prev--;
        uint32_t pw = code[prev];
        if (!is_b(pw) && !is_ret(pw) && !is_br(pw) && !is_brk(pw)) {
            if (np < 16u) preds[np++] = prev;
            else ok_preds = false;
        }
        if (ok_preds) {
            for (uint32_t j = 0; j < jump_count; ++j) {
                uint32_t l = jumps[j].label;
                if (l >= target_count || !targets[l].placed) continue;
                if (targets[l].pc != base_pc + m * 4u) continue;
                if (jumps[j].at < base_pc) { ok_preds = false; break; }
                uint32_t src = (jumps[j].at - base_pc) / 4u;
                if (src >= nw) { ok_preds = false; break; }
                if (!is_b(code[src])) { ok_preds = false; break; }
                if (src == 0u) { ok_preds = false; break; }
                uint32_t q = src - 1u;
                while (q > 0u && is_nop(code[q]) && !is_label[q]) q--;
                if (np < 16u) preds[np++] = q;
                else { ok_preds = false; break; }
            }
        }
        if (!ok_preds || np < 2u) continue;
        bool is64 = false;
        uint32_t fd = 0, fs = 0;
        if (!is_fmov_reg_scalar(code[preds[0]], &is64, &fd, &fs) || fd == fs) continue;
        uint32_t fmov_w = code[preds[0]];
        bool all_match = true;
        for (uint32_t pi = 1u; pi < np; ++pi) {
            if (has_reloc[preds[pi]] || code[preds[pi]] != fmov_w ||
                (preds[pi] + 1u < nw && is_label[preds[pi] + 1u] && preds[pi] + 1u != m)) {
                all_match = false;
                break;
            }
        }
        if (!all_match) continue;
        /* Also ensure no inline (untracked) branch targets `m`. */
        bool has_inline = false;
        for (uint32_t p = 0; p < nw; ++p) {
            uint32_t wp = code[p];
            if (!is_b(wp) && !is_cond_branch(wp)) continue;
            if (find_jump_at(jumps, jump_count, base_pc + p * 4u) >= 0) continue;
            int64_t delta = is_b(wp) ? (int64_t)((int32_t)(wp << 6) >> 6) * 4
                          : is_tb(wp) ? (int64_t)((int32_t)(wp << 13) >> 18) * 4
                                      : (int64_t)((int32_t)(wp << 8) >> 13) * 4;
            if ((int64_t)p * 4 + delta == (int64_t)m * 4) { has_inline = true; break; }
        }
        if (has_inline) continue;
        /* Ensure every `preds[pi]` only flows into `m` (not another label/branch). */
        for (uint32_t pi = 0; pi < np; ++pi) {
            uint32_t p = preds[pi];
            if (p + 1u == m) continue;
            uint32_t nx = p + 1u;
            while (nx < nw && is_nop(code[nx]) && !is_label[nx]) nx++;
            if (nx >= nw || !is_b(code[nx])) { all_match = false; break; }
        }
        if (!all_match) continue;
        /* Forward `fd -> fs` inside `m`'s basic block if `fd` is dead afterwards. */
        uint32_t dmask = 1u << fd, smask = 1u << fs;
        uint32_t want_type = is64 ? 1u : 0u;
        uint32_t seen_real = 0u;
        bool safe_fwd = true, did_fwd = false;
        uint32_t last_fwd = m;
        for (uint32_t k = m; k < nw && seen_real < 10u; ++k) {
            if (k > m && (is_label[k] || has_reloc[k])) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen_real++;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if (dk.fpr_read & dmask) {
                if ((wk & 0x5f200c00u) == 0x1e200800u && bits(wk, 23, 22) == want_type &&
                    (bits(wk, 9, 5) == fd || bits(wk, 20, 16) == fd)) {
                    did_fwd = true;
                    last_fwd = k;
                } else {
                    safe_fwd = false;
                    break;
                }
            }
            if (dk.fpr_write & (dmask | smask)) break;
        }
        if (!safe_fwd || !did_fwd) continue;
        if (!fpr_dead_from(code, base_pc, nw, last_fwd + 1u, fd,
                           targets, target_count, jumps, jump_count, dynamic_sp))
            continue;
        /* Commit the rewrite across `m`'s BB and NOP out every predecessor's `fmov`. */
        for (uint32_t k = m; k <= last_fwd; ++k) {
            uint32_t wk = code[k];
            if ((wk & 0x5f200c00u) == 0x1e200800u && bits(wk, 23, 22) == want_type &&
                (bits(wk, 9, 5) == fd || bits(wk, 20, 16) == fd)) {
                uint32_t nw_k = wk;
                if (bits(nw_k, 9, 5) == fd) nw_k = (nw_k & ~(0x1fu << 5)) | (fs << 5);
                if (bits(nw_k, 20, 16) == fd) nw_k = (nw_k & ~(0x1fu << 16)) | (fs << 16);
                code[k] = nw_k;
            }
        }
        for (uint32_t pi = 0; pi < np; ++pi) code[preds[pi]] = NOP_WORD;
    }

    /* 1p2. Eliminate pure scalar `fmov` writes overwritten later in the same BB without being read. */
    {
        uint32_t last_fmov[32];
        for (uint32_t r = 0; r < 32u; ++r) last_fmov[r] = UINT32_MAX;
        for (uint32_t i = 0; i < nw; ++i) {
            if (is_label[i] || has_reloc[i]) {
                for (uint32_t r = 0; r < 32u; ++r) last_fmov[r] = UINT32_MAX;
                if (has_reloc[i]) continue;
            }
            uint32_t w = code[i];
            if (is_nop(w)) continue;
            if (is_b(w) || is_bl(w) || is_br(w) || is_ret(w) || is_brk(w) ||
                is_cond_branch(w) || (w & 0xfffffc1fu) == 0xd63f0000u) {
                for (uint32_t r = 0; r < 32u; ++r) last_fmov[r] = UINT32_MAX;
                continue;
            }
            InsnDesc d = describe_insn(w, dynamic_sp);
            if (d.barrier) {
                for (uint32_t r = 0; r < 32u; ++r) last_fmov[r] = UINT32_MAX;
                continue;
            }
            if (d.fpr_read) {
                for (uint32_t r = 0; r < 32u; ++r) {
                    if (d.fpr_read & (1u << r)) last_fmov[r] = UINT32_MAX;
                }
            }
            if (d.fpr_write) {
                for (uint32_t r = 0; r < 32u; ++r) {
                    if ((d.fpr_write & (1u << r)) && last_fmov[r] != UINT32_MAX) {
                        code[last_fmov[r]] = NOP_WORD;
                        last_fmov[r] = UINT32_MAX;
                    }
                }
            }
            bool is_pure_fmov =
                ((w & 0x5f207c00u) == 0x1e204000u && bits(w, 20, 15) == 0u) || /* fmov d/s, d/s */
                ((w & 0x5f201fe0u) == 0x1e201000u && bits(w, 23, 22) != 2u) || /* fmov d/s, #imm */
                ((w & 0xfffffc00u) == 0x9e670000u) || /* fmov d, x */
                ((w & 0xfffffc00u) == 0x1e270000u);   /* fmov s, w */
            if (is_pure_fmov) {
                uint32_t fd = bits(w, 4, 0);
                if (fd < 32u) last_fmov[fd] = i;
            }
        }
    }

    /* 1p2b. Fold `movz rT, #0[, lsl #k]; mov rD, rT` -> `movz rD, #0` when rT is dead after. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (is_label[i + 1u] || has_reloc[i] || has_reloc[i + 1u]) continue;
        bool z64 = false, m64 = false;
        uint32_t zrd = 0, zhw = 0, zimm = 0, mrd = 0, mrm = 0;
        if (is_movz_any(code[i], &z64, &zrd, &zhw, &zimm) && zimm == 0u && zrd < 29u &&
            is_mov_reg(code[i + 1u], &m64, &mrd, &mrm) && mrm == zrd && mrd < 31u &&
            reg_dead_from(code, base_pc, nw, i + 2u, zrd, is_label,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
            code[i] = NOP_WORD;
            code[i + 1u] = (m64 ? 0xd2800000u : 0x52800000u) | mrd;
        }
    }

    /* 1p2c. Fold `mov rD, rS; str rD, [base, #off]` -> `str rS, [base, #off]` when rD is dead after. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (is_label[i + 1u] || has_reloc[i] || has_reloc[i + 1u]) continue;
        bool m64 = false;
        uint32_t mrd = 0, mrm = 0;
        if (!is_mov_reg(code[i], &m64, &mrd, &mrm)) continue;
        if (mrd >= 29u || mrd == 18u || mrd == mrm || (mrm >= 29u && mrm != 31u) || mrm == 18u) continue;
        uint32_t ws = code[i + 1u];
        /* Unsigned-offset GPR stores: strb(0x39000000), strh(0x79000000), str w(0xb9000000), str x(0xf9000000). */
        bool is_uimm_str = (ws & 0x3fc00000u) == 0x39000000u;
        bool is_stur = (ws & 0x3fe00c00u) == 0x38000000u;
        if (!is_uimm_str && !is_stur) continue;
        uint32_t sz_code = bits(ws, 31, 30);
        if (sz_code == 3u && !m64) continue; /* 64-bit str needs 64-bit mov (32-bit mov zero-extends) */
        uint32_t rt = bits(ws, 4, 0), rn = bits(ws, 9, 5);
        if (rt != mrd || rn == mrd) continue;
        if (reg_dead_from(code, base_pc, nw, i + 2u, mrd, is_label,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
            code[i + 1u] = (ws & ~0x1fu) | mrm;
            code[i] = NOP_WORD;
        }
    }

    /* 1p2d. Fold `ldr rT, [base, #off]; ...; mov rD, rT` -> `ldr rD, [base, #off]` and
     *       `adrp rT, #pg; (ldr|add) rT, [rT, #off]; mov rD, rT` -> direct `rD` when rT is dead after. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        uint32_t wl = code[i];
        if (!has_reloc[i]) {
            /* Unsigned-offset GPR loads: ldrb(0x39400000), ldrh(0x79400000), ldr w(0xb9400000), ldr x(0xf9400000). */
            bool is_uimm_ldr = (wl & 0x3fc00000u) == 0x39400000u;
            bool is_ldur = (wl & 0x3fe00c00u) == 0x38400000u;
            if (!is_uimm_ldr && !is_ldur) continue;
            uint32_t lrt = bits(wl, 4, 0), sz_code = bits(wl, 31, 30);
            if (lrt >= 29u || lrt == 18u) continue;
            for (uint32_t k = i + 1u; k < nw && k <= i + 4u; ++k) {
                if (is_label[k] || has_reloc[k]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                bool m64 = false;
                uint32_t mrd = 0, mrm = 0;
                if (is_mov_reg(wk, &m64, &mrd, &mrm) && mrm == lrt &&
                    mrd < 29u && mrd != 18u && mrd != lrt &&
                    !(sz_code == 3u && !m64)) {
                    uint64_t dm = UINT64_C(1) << mrd;
                    bool clean = true;
                    for (uint32_t m = i + 1u; m < k; ++m) {
                        if (is_nop(code[m])) continue;
                        InsnDesc dmd = describe_insn(code[m], dynamic_sp);
                        if ((dmd.gpr_read | dmd.gpr_write) & dm) { clean = false; break; }
                    }
                    if (clean && reg_dead_from(code, base_pc, nw, k + 1u, lrt, is_label,
                                               targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                        code[i] = (wl & ~0x1fu) | mrd;
                        code[k] = NOP_WORD;
                    }
                    break;
                }
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.barrier || ((dk.gpr_read | dk.gpr_write) & (UINT64_C(1) << lrt))) break;
            }
            continue;
        }
        if (is_label[i + 1u] || has_reloc[i + 1u]) continue;
        bool m64 = false;
        uint32_t mrd = 0, mrm = 0;
        if (!is_mov_reg(code[i + 1u], &m64, &mrd, &mrm)) continue;
        if (mrd >= 29u || mrd == 18u || mrm >= 29u || mrm == 18u || mrd == mrm) continue;
        /* Relocated `adrp rT, #pg; (ldr|add) rT, [rT, #off]; mov rD, rT` (only rd/rn bits change). */
        if (i == 0u || is_label[i]) continue;
        uint32_t wa = code[i - 1u];
        bool is_adrp_op = (wa & 0x9f000000u) == 0x90000000u && bits(wa, 4, 0) == mrm;
        bool is_ldr_got = (wl & 0xffc00000u) == 0xf9400000u && bits(wl, 9, 5) == mrm && bits(wl, 4, 0) == mrm;
        bool is_add_pg = (wl & 0xffc00000u) == 0x91000000u && bits(wl, 9, 5) == mrm && bits(wl, 4, 0) == mrm;
        if (is_adrp_op && (is_ldr_got || is_add_pg) && m64 &&
            reg_dead_from(code, base_pc, nw, i + 2u, mrm, is_label,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
            code[i - 1u] = (wa & ~0x1fu) | mrd;
            code[i] = (wl & ~0x3ffu) | (mrd << 5) | mrd;
            code[i + 1u] = NOP_WORD;
        }
    }

    /* 1p2e. Fold `uxtb wR, wS; ...; strb wR, [...]` -> `strb wS, [...]` and
     *       `uxth wR, wS; ...; strh wR, [...]` -> `strh wS, [...]`, dropping the extend if wR is dead. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wi = code[i], rd = 0, rn = 0;
        bool is_b = is_uxtb(wi, &rd, &rn);
        bool is_h = !is_b && ((wi & 0xfffffc00u) == 0x53003c00u); /* uxth wd, wn */
        if (!is_b && !is_h) continue;
        if (is_h) { rd = bits(wi, 4, 0); rn = bits(wi, 9, 5); }
        if (rd >= 29u || rn >= 29u || rd == 18u || rn == 18u) continue;
        uint32_t sz_want = is_b ? 0u : 1u;
        uint64_t rdm = UINT64_C(1) << rd, rnm = UINT64_C(1) << rn;
        for (uint32_t k = i + 1u; k < nw && k <= i + 6u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            bool is_uimm_s = (wk & 0x3fc00000u) == 0x39000000u;
            bool is_reg_s = (wk & 0x3fe00c00u) == 0x38200800u;
            bool is_stur_s = (wk & 0x3fe00c00u) == 0x38000000u;
            if ((is_uimm_s || is_reg_s || is_stur_s) &&
                bits(wk, 31, 30) == sz_want && bits(wk, 4, 0) == rd) {
                uint32_t base = bits(wk, 9, 5);
                if (base == rd || (is_reg_s && bits(wk, 20, 16) == rd)) break;
                code[k] = (wk & ~0x1fu) | rn;
                if (reg_dead_from(code, base_pc, nw, k + 1u, rd, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || (dk.gpr_write & (rdm | rnm)) || (dk.gpr_read & rdm)) break;
        }
    }

    /* 1p2f. Fold pure GPR `ALU rT, rn, ...; ...; mov rD, rT` -> `ALU rD, rn, ...` when rT is dead. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wi = code[i];
        bool is_log_imm = (wi & 0x1f800000u) == 0x12000000u && (wi & 0x60000000u) != 0x60000000u;
        bool is_add_imm = (wi & 0x1f800000u) == 0x11000000u && (wi & 0x20000000u) == 0u;
        bool is_add_reg = (wi & 0x1f200000u) == 0x0b000000u && (wi & 0x20000000u) == 0u && bits(wi, 23, 22) != 3u;
        bool is_log_reg = (wi & 0x1f000000u) == 0x0a000000u && (wi & 0x60000000u) != 0x60000000u;
        bool is_bfm_pure = (wi & 0x7f800000u) == 0x13000000u || (wi & 0x7f800000u) == 0x53000000u;
        if (!is_log_imm && !is_add_imm && !is_add_reg && !is_log_reg && !is_bfm_pure) continue;
        bool is64 = bits(wi, 31, 31) != 0;
        uint32_t rd = bits(wi, 4, 0);
        if (rd >= 29u || rd == 18u) continue;
        uint64_t rdm = UINT64_C(1) << rd;
        for (uint32_t k = i + 1u; k < nw && k <= i + 4u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            bool m64 = false;
            uint32_t mrd = 0, mrm = 0;
            if (is_mov_reg(wk, &m64, &mrd, &mrm) && mrm == rd &&
                mrd < 29u && mrd != 18u && mrd != rd && (m64 == is64 || (!is64 && m64))) {
                uint64_t dm = UINT64_C(1) << mrd;
                bool clean = true;
                for (uint32_t m = i + 1u; m < k; ++m) {
                    if (is_nop(code[m])) continue;
                    InsnDesc dmd = describe_insn(code[m], dynamic_sp);
                    if ((dmd.gpr_read | dmd.gpr_write) & dm) { clean = false; break; }
                }
                if (clean && reg_dead_from(code, base_pc, nw, k + 1u, rd, is_label,
                                           targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = (wi & ~0x1fu) | mrd;
                    code[k] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || ((dk.gpr_read | dk.gpr_write) & rdm)) break;
        }
    }

    /* 1p2g. Fold `and rD, rA, #imm; ...; cmp rD, #0` -> `tst rA, #imm` when rD is dead. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wi = code[i];
        if ((wi & 0x7f800000u) != 0x12000000u) continue; /* and (imm) only */
        bool is64 = bits(wi, 31, 31) != 0;
        uint32_t rd = bits(wi, 4, 0), rn = bits(wi, 9, 5);
        if (rd >= 29u || rn >= 31u) continue;
        uint64_t rdm = UINT64_C(1) << rd, rnm = UINT64_C(1) << rn;
        for (uint32_t k = i + 1u; k < nw && k <= i + 4u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0x7ffffc1fu) == 0x7100001fu &&
                (bits(wk, 31, 31) != 0) == is64 && bits(wk, 9, 5) == rd) {
                if (reg_dead_from(code, base_pc, nw, k + 1u, rd, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = NOP_WORD;
                    code[k] = (wi & 0x9fffffe0u) | 0x6000001fu; /* and -> ands xzr/wzr (tst) */
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || dk.reads_nzcv ||
                (dk.gpr_write & (rdm | rnm)) || (dk.gpr_read & rdm))
                break;
        }
    }

    /* 1p3. Fold `ldp r1, r2, [rn, #off]; ...; mov rd, r2/r1` directly into `ldp` when the
     *      copied lane register is dead after the `mov` and `rd` is free in between. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wi = code[i];
        /* Signed-offset GPR ldp (w: 0x29400000, x: 0xa9400000). */
        if ((wi & 0x7fc00000u) != 0x29400000u) continue;
        bool is64 = bits(wi, 31, 31) != 0;
        uint32_t rt1 = bits(wi, 4, 0), rt2 = bits(wi, 14, 10), rn = bits(wi, 9, 5);
        if (rt1 == rt2 || rt1 >= 31u || rt2 >= 31u) continue;
        uint64_t m1 = UINT64_C(1) << rt1, m2 = UINT64_C(1) << rt2;
        bool dead1 = false, dead2 = false;
        for (uint32_t k = i + 1u; k < nw && k <= i + 4u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            bool msf = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(wk, &msf, &mrd, &mrn) && msf == is64 && mrd < 31u && mrd != rn &&
                ((!dead1 && mrn == rt1 && mrd != rt2) || (!dead2 && mrn == rt2 && mrd != rt1))) {
                bool is_rt2 = (mrn == rt2);
                uint32_t other = is_rt2 ? rt1 : rt2;
                if (mrd == other) break;
                uint64_t dm = UINT64_C(1) << mrd;
                bool clean = true;
                for (uint32_t m = i + 1u; m < k; ++m) {
                    if (is_nop(code[m])) continue;
                    InsnDesc dm_desc = describe_insn(code[m], dynamic_sp);
                    if ((dm_desc.gpr_read | dm_desc.gpr_write) & dm) { clean = false; break; }
                }
                if (clean && reg_dead_from(code, base_pc, nw, k + 1u, mrn, is_label,
                                           targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = is_rt2 ? ((wi & ~(0x1fu << 10)) | (mrd << 10))
                                     : ((wi & ~0x1fu) | mrd);
                    code[k] = NOP_WORD;
                    break;
                }
            }
            if (is_b(wk) || is_cond_branch(wk) || is_bl(wk) || is_br(wk) || is_ret(wk) || is_brk(wk))
                break;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if (dk.gpr_read & m1) dead1 = true;
            if (dk.gpr_write & m1) dead1 = true;
            if (dk.gpr_read & m2) dead2 = true;
            if (dk.gpr_write & m2) dead2 = true;
            if (dead1 && dead2) break;
        }
    }

    /* 1q. Fold `add/sub rD, rA, rB; ...; adds/subs rT, rA, rB; b.vs/b.vc L` AND
     *     `adds/subs rT, rA, rB; ...; add/sub rD, rA, rB; b.vs/b.vc L` (with rT dead on both paths)
     *     -> `adds/subs rD, rA, rB; b.vs/b.vc L`. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i] || !is_bcond(code[i])) continue;
        uint32_t bcc = bits(code[i], 3, 0);
        if (bcc != 6u && bcc != 7u) continue; /* vs / vc only */
        int ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) continue;
        uint32_t tpc = targets[jumps[ji].label].pc;
        if (tpc < base_pc) continue;
        uint32_t tgt_idx = (tpc - base_pc) / 4u;
        if (tgt_idx > nw) continue;
        /* Find `adds/subs rT, rX, rY` (64-bit shifted register, shift 0). */
        uint32_t adds_idx = UINT32_MAX;
        bool is_sub = false;
        for (uint32_t back = 1u; back <= 5u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xffe0fc00u) == 0xab000000u) { adds_idx = k; is_sub = false; break; }
            if ((wk & 0xffe0fc00u) == 0xeb000000u) { adds_idx = k; is_sub = true; break; }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.writes_nzcv || dk.barrier) break;
        }
        if (adds_idx == UINT32_MAX) continue;
        uint32_t wa = code[adds_idx];
        uint32_t rt = bits(wa, 4, 0), rx = bits(wa, 9, 5), ry = bits(wa, 20, 16);
        if (rt >= 29u || rx >= 29u || ry >= 29u) continue;
        if (!check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count,
                                           jumps, jump_count, dynamic_sp, i, tgt_idx, rt))
            continue;
        uint32_t plain_opc = is_sub ? 0xcb000000u : 0x8b000000u;
        uint32_t flags_opc = is_sub ? 0xeb000000u : 0xab000000u;

        /* Case A: `adds/subs rT, rx, ry; ...; add/sub rD, rx, ry; ...; b.vs/vc` (forward search). */
        bool folded_fwd = false;
        if (rt != rx && rt != ry) {
            for (uint32_t m = adds_idx + 1u; m < i; ++m) {
                if (is_label[m] || has_reloc[m]) break;
                uint32_t wm = code[m];
                if (is_nop(wm)) continue;
                if ((wm & 0xffe0fc00u) == plain_opc) {
                    uint32_t ard = bits(wm, 4, 0), arn = bits(wm, 9, 5), arm = bits(wm, 20, 16);
                    bool match = is_sub ? (arn == rx && arm == ry)
                                        : ((arn == rx && arm == ry) || (arn == ry && arm == rx));
                    if (match && ard < 29u && ard != 18u) {
                        /* Verify ard is not read or written strictly between adds_idx and m,
                         * rx/ry are not written strictly between adds_idx and m,
                         * and rt (when != ard) is not read before being overwritten before i. */
                        bool ok = true;
                        uint64_t ard_m = UINT64_C(1) << ard;
                        uint64_t src_m = (UINT64_C(1) << rx) | (UINT64_C(1) << ry);
                        for (uint32_t q = adds_idx + 1u; q < m; ++q) {
                            if (is_nop(code[q])) continue;
                            InsnDesc dq = describe_insn(code[q], dynamic_sp);
                            if ((dq.gpr_read | dq.gpr_write) & ard_m) { ok = false; break; }
                            if (dq.gpr_write & src_m) { ok = false; break; }
                        }
                        if (ok && rt != ard) {
                            uint64_t rtm = UINT64_C(1) << rt;
                            for (uint32_t q = adds_idx + 1u; q < i; ++q) {
                                if (q == m || is_nop(code[q])) continue;
                                InsnDesc dq = describe_insn(code[q], dynamic_sp);
                                if (dq.gpr_read & rtm) { ok = false; break; }
                                if (dq.gpr_write & rtm) break;
                            }
                        }
                        if (ok) {
                            code[adds_idx] = flags_opc | (ry << 16) | (rx << 5) | ard;
                            code[m] = NOP_WORD;
                            folded_fwd = true;
                        }
                        break;
                    }
                }
                InsnDesc dm = describe_insn(wm, dynamic_sp);
                if (dm.barrier || (dm.gpr_write & ((UINT64_C(1) << rx) | (UINT64_C(1) << ry)))) break;
            }
        }
        if (folded_fwd) continue;

        /* Case B: `add/sub rD, rA, rB; ...; adds/subs rT, rA, rB; b.vs/vc` (backward search). */
        uint32_t ra = rx, rb = ry;
        uint32_t add_idx = UINT32_MAX, rd_add = 31u;
        uint32_t seen = 0u;
        for (uint32_t k = adds_idx; k > 0u && seen < 6u;) {
            k--;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen++;
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(wk, &m64, &mrd, &mrn) && m64 && mrn < 29u) {
                if (mrd == ra) { ra = mrn; continue; }
                if (mrd == rb) { rb = mrn; continue; }
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if (dk.gpr_write & ((UINT64_C(1) << ra) | (UINT64_C(1) << rb))) break;
        }
        seen = 0u;
        for (uint32_t k = adds_idx; k > 0u && seen < 6u;) {
            k--;
            if (is_label[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen++;
            if ((wk & 0xffe0fc00u) == plain_opc) {
                uint32_t ard = bits(wk, 4, 0), arn = bits(wk, 9, 5), arm = bits(wk, 20, 16);
                bool match = is_sub ? (arn == ra && arm == rb)
                                    : ((arn == ra && arm == rb) || (arn == rb && arm == ra));
                if (ard < 29u && ard != 18u && match) {
                    add_idx = k;
                    rd_add = ard;
                    break;
                }
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
        }
        if (add_idx == UINT32_MAX || rd_add >= 29u || rd_add == 18u) continue;
        if (rd_add == rx || rd_add == ry || rd_add == ra || rd_add == rb) continue;
        bool ok_rd = true;
        uint64_t rd_m = UINT64_C(1) << rd_add;
        uint64_t src_m = (UINT64_C(1) << ra) | (UINT64_C(1) << rb);
        for (uint32_t m = add_idx + 1u; m < i; ++m) {
            if (m == adds_idx || is_nop(code[m])) continue;
            InsnDesc dm = describe_insn(code[m], dynamic_sp);
            if ((dm.gpr_read | dm.gpr_write) & rd_m) { ok_rd = false; break; }
            if (m < adds_idx && (dm.gpr_write & src_m)) { ok_rd = false; break; }
        }
        if (ok_rd && rt != rd_add) {
            uint64_t rtm = UINT64_C(1) << rt;
            for (uint32_t m = adds_idx + 1u; m < i; ++m) {
                if (is_nop(code[m])) continue;
                InsnDesc dm = describe_insn(code[m], dynamic_sp);
                if (dm.gpr_read & rtm) { ok_rd = false; break; }
                if (dm.gpr_write & rtm) break;
            }
        }
        if (!ok_rd) continue;
        code[add_idx] = NOP_WORD;
        code[adds_idx] = flags_opc | (rb << 16) | (ra << 5) | rd_add;
    }

    /* 1q2. Redundant base copy: `mov xT, xB; ... [xT, #off] ...` where xT is dead/overwritten
     *      and xB is unchanged -> rewrite base xT -> xB and NOP mov. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i]) continue;
        bool m64 = false;
        uint32_t rt = 0, rb = 0;
        if (!is_mov_reg(code[i], &m64, &rt, &rb) || !m64 || rt == rb || rt >= 29u || rb >= 29u)
            continue;
        uint64_t tm = UINT64_C(1) << rt, bm = UINT64_C(1) << rb;
        uint32_t uses = 0u;
        bool ok = true;
        uint32_t end_k = nw;
        for (uint32_t k = i + 1u; k < nw && k <= i + 16u; ++k) {
            if (is_label[k] || has_reloc[k]) { ok = false; break; }
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || is_b(wk) || is_cond_branch(wk) || is_ret(wk) || is_br(wk)) {
                end_k = k;
                break;
            }
            if (dk.gpr_read & tm) {
                /* Only rewrite unsigned-immediate GPR/FPR ldr/str base register (Rn == rt, Rt != rt). */
                if ((wk & 0x3b000000u) == 0x39000000u && bits(wk, 9, 5) == rt &&
                    ((wk & 0x04000000u) != 0u || bits(wk, 4, 0) != rt)) {
                    uses++;
                } else {
                    ok = false;
                    break;
                }
            }
            if (dk.gpr_write & tm) { end_k = k + 1u; break; }
            if (dk.gpr_write & bm) { ok = false; break; }
        }
        if (!ok || !uses || end_k == nw) continue;
        /* Confirm xT is either overwritten at end_k-1 or dead at end_k. */
        bool dead_after = false;
        if (end_k > i + 1u && !is_nop(code[end_k - 1u]) &&
            (describe_insn(code[end_k - 1u], dynamic_sp).gpr_write & tm)) {
            dead_after = true;
        } else {
            dead_after = reg_dead_from(code, base_pc, nw, end_k, rt, is_label,
                                       targets, target_count, jumps, jump_count, dynamic_sp, 0);
        }
        if (!dead_after) continue;
        for (uint32_t k = i + 1u; k < end_k; ++k) {
            uint32_t wk = code[k];
            if (!is_nop(wk) && (wk & 0x3b000000u) == 0x39000000u && bits(wk, 9, 5) == rt) {
                code[k] = (wk & ~(0x1fu << 5)) | (rb << 5);
            }
        }
        code[i] = NOP_WORD;
    }

    /* 1q3. Loop counter countdown fold:
     *      `sub xT, xC, #1; cmp xC, #1; [safe insns]; b.eq L_exit; mov xC, xT; b L_hdr`
     *      -> `subs xC, xC, #1; [safe insns]; b.ne L_hdr; b L_exit` (when xT dead and xC dead on L_exit). */
    for (uint32_t i = 0; i + 4u < nw; ++i) {
        if (has_reloc[i] || is_label[i + 1u]) continue;
        uint32_t ws = code[i];
        /* sub xT, xC, #1 */
        if ((ws & 0xfffffc00u) != 0xd1000400u) continue;
        uint32_t rt = bits(ws, 4, 0), rc = bits(ws, 9, 5);
        if (rt >= 29u || rc >= 29u || rt == rc) continue;
        /* cmp xC, #1 */
        if (code[i + 1u] != (0xf100041fu | (rc << 5))) continue;
        uint32_t beq_idx = UINT32_MAX;
        uint64_t rtm = UINT64_C(1) << rt, rcm = UINT64_C(1) << rc;
        for (uint32_t k = i + 2u; k < nw && k <= i + 6u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if (is_bcond(wk) && bits(wk, 3, 0) == 0u) { beq_idx = k; break; }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || ((dk.gpr_read | dk.gpr_write) & (rtm | rcm))) break;
        }
        if (beq_idx == UINT32_MAX || beq_idx + 2u >= nw) continue;
        if (is_label[beq_idx + 1u] || is_label[beq_idx + 2u] ||
            has_reloc[beq_idx + 1u] || has_reloc[beq_idx + 2u]) continue;
        bool m64 = false;
        uint32_t mrd = 0, mrn = 0;
        if (!is_mov_reg(code[beq_idx + 1u], &m64, &mrd, &mrn) || !m64 || mrd != rc || mrn != rt)
            continue;
        if (!is_b(code[beq_idx + 2u])) continue;
        int j_exit = find_jump_at(jumps, jump_count, base_pc + beq_idx * 4u);
        int j_hdr = find_jump_at(jumps, jump_count, base_pc + (beq_idx + 2u) * 4u);
        if (j_exit < 0 || j_hdr < 0) continue;
        if (jumps[j_exit].label >= target_count || !targets[jumps[j_exit].label].placed) continue;
        if (jumps[j_hdr].label >= target_count || !targets[jumps[j_hdr].label].placed) continue;
        uint32_t exit_pc = targets[jumps[j_exit].label].pc;
        uint32_t hdr_pc = targets[jumps[j_hdr].label].pc;
        if (exit_pc < base_pc || hdr_pc < base_pc) continue;
        uint32_t exit_idx = (exit_pc - base_pc) / 4u;
        uint32_t hdr_idx = (hdr_pc - base_pc) / 4u;
        if (exit_idx > nw || hdr_idx >= nw) continue;
        if (!reg_dead_from(code, base_pc, nw, exit_idx, rt, is_label,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        if (!reg_dead_from(code, base_pc, nw, exit_idx, rc, is_label,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        if (!reg_dead_from(code, base_pc, nw, hdr_idx, rt, is_label,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        /* Rewrite in-place: subs rc, rc, #1; nop; [safe insns]; b.ne hdr; b exit; nop */
        uint32_t exit_lbl = jumps[j_exit].label;
        uint32_t hdr_lbl = jumps[j_hdr].label;
        code[i] = 0xf1000400u | (rc << 5) | rc;
        code[i + 1u] = NOP_WORD;
        code[beq_idx] = encode_bcond(1u); /* b.ne hdr */
        jumps[j_exit].label = hdr_lbl;
        jumps[j_exit].kind = EM_JUMP_BCOND;
        code[beq_idx + 1u] = 0x14000000u; /* b exit */
        jumps[j_hdr].at = base_pc + (beq_idx + 1u) * 4u;
        jumps[j_hdr].label = exit_lbl;
        jumps[j_hdr].kind = EM_JUMP_B;
        code[beq_idx + 2u] = NOP_WORD;
    }

    /* 1q4. Range check fold:
     *      `cmp xR, #lo; b.lo L; cmp xR, #hi; b.hi L`
     *      -> `sub wT, wR, #lo; cmp wT, #(hi-lo); b.hi L`
     *      when 0 < lo <= hi <= 255 (xR known zero-extended byte or uint32) and xT dead on both paths. */
    uint32_t *pred_cnt_1q4 = NULL;
    for (uint32_t i = 0; i + 3u < nw; ++i) {
        if (has_reloc[i] || has_reloc[i + 1u] || has_reloc[i + 2u] || has_reloc[i + 3u]) continue;
        if (is_label[i + 1u] || is_label[i + 2u] || is_label[i + 3u]) continue;
        uint32_t w0 = code[i], w1 = code[i + 1u], w2 = code[i + 2u], w3 = code[i + 3u];
        /* cmp xR/wR, #lo */
        if ((w0 & 0x7fc0001fu) != 0x7100001fu || (w2 & 0x7fc0001fu) != 0x7100001fu) continue;
        bool sf0 = (w0 >> 31) != 0u, sf2 = (w2 >> 31) != 0u;
        if (sf0 != sf2) continue;
        uint32_t r0 = bits(w0, 9, 5), r2 = bits(w2, 9, 5);
        if (r0 != r2 || r0 >= 29u) continue;
        uint32_t lo = bits(w0, 21, 10), hi = bits(w2, 21, 10);
        if (lo == 0u || hi < lo || (hi - lo) > 4095u) continue;
        if (!is_bcond(w1) || bits(w1, 3, 0) != 3u) continue; /* b.lo */
        if (!is_bcond(w3) || bits(w3, 3, 0) != 8u) continue; /* b.hi */
        int j1 = find_jump_at(jumps, jump_count, base_pc + (i + 1u) * 4u);
        int j3 = find_jump_at(jumps, jump_count, base_pc + (i + 3u) * 4u);
        if (j1 < 0 || j3 < 0 || jumps[j1].label != jumps[j3].label) continue;
        uint32_t lbl = jumps[j1].label;
        if (lbl >= target_count || !targets[lbl].placed || targets[lbl].pc < base_pc) continue;
        uint32_t tidx = (targets[lbl].pc - base_pc) / 4u;
        if (tidx > nw) continue;
        /* For 64-bit cmp, require xR to be produced by ldrb in the preceding 16 insns
         * (allowing at most one single-predecessor entry branch like `b.ne hdr`). */
        if (sf0) {
            bool is_byte = false;
            uint32_t p = i;
            bool hopped = false;
            for (uint32_t steps = 0u; steps < 16u && p > 0u; ++steps) {
                if (is_label[p]) {
                    if (hopped) break;
                    if (!pred_cnt_1q4) {
                        pred_cnt_1q4 = ONE_NEW_N(scratch, uint32_t, nw + 1u);
                        for (uint32_t pp = 0u; pp < nw; ++pp) {
                            uint32_t ww = code[pp];
                            if (is_b(ww) || is_cond_branch(ww)) {
                                int jx = find_jump_at(jumps, jump_count, base_pc + pp * 4u);
                                if (jx >= 0 && jumps[jx].label < target_count && targets[jumps[jx].label].placed) {
                                    uint32_t tp = targets[jumps[jx].label].pc;
                                    if (tp >= base_pc && ((tp - base_pc) & 3u) == 0u) {
                                        uint32_t ti = (tp - base_pc) / 4u;
                                        if (ti <= nw) pred_cnt_1q4[ti]++;
                                    }
                                }
                            }
                            if (!(is_b(ww) || is_ret(ww) || is_br(ww) || is_brk(ww)) && pp + 1u <= nw)
                                pred_cnt_1q4[pp + 1u]++;
                        }
                    }
                    if (pred_cnt_1q4[p] != 1u) break;
                    /* Find the unique predecessor branching to `p` (ignoring fallthrough if prev is `b`/`ret`/`brk`). */
                    uint32_t src = nw;
                    uint32_t prev = p - 1u;
                    bool prev_falls = !(is_b(code[prev]) || is_ret(code[prev]) || is_br(code[prev]) || is_brk(code[prev]));
                    if (prev_falls) {
                        src = prev;
                    } else {
                        for (uint32_t jj = 0u; jj < jump_count; ++jj) {
                            uint32_t jl = jumps[jj].label;
                            if (jl < target_count && targets[jl].placed &&
                                targets[jl].pc == base_pc + p * 4u &&
                                jumps[jj].at >= base_pc && jumps[jj].at < base_pc + nw * 4u) {
                                src = (jumps[jj].at - base_pc) / 4u;
                                break;
                            }
                        }
                    }
                    if (src >= nw) break;
                    p = src;
                    hopped = true;
                    continue;
                }
                p--;
                uint32_t wp = code[p];
                if (is_nop(wp)) continue;
                /* ldrb wR, ... */
                if (((wp & 0xffc00000u) == 0x39400000u || (wp & 0xffe0ec00u) == 0x38606800u ||
                     (wp & 0xffe00c00u) == 0x38400400u) && bits(wp, 4, 0) == r0) {
                    is_byte = true;
                    break;
                }
                InsnDesc dp = describe_insn(wp, dynamic_sp);
                if (dp.gpr_write & (UINT64_C(1) << r0)) break;
                if (dp.barrier) break;
            }
            if (!is_byte) continue;
        }
        /* Find a dead scratch reg xT in x9..x15. */
        static const uint32_t pool[] = {9u, 10u, 12u, 13u, 14u, 15u};
        uint32_t rt = 31u;
        for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]); ++pi) {
            uint32_t cand = pool[pi];
            if (cand == r0) continue;
            if (check_dead_on_branch_and_fall(code, base_pc, nw, is_label, targets, target_count,
                                              jumps, jump_count, dynamic_sp, i + 3u, tidx, cand)) {
                rt = cand;
                break;
            }
        }
        if (rt >= 31u) continue;
        /* Rewrite: sub wT, wR, #lo; cmp wT, #(hi-lo); nop; b.hi L (remove dead j1 jump). */
        code[i] = 0x51000000u | (lo << 10) | (r0 << 5) | rt;
        code[i + 1u] = 0x7100001fu | ((hi - lo) << 10) | (rt << 5);
        code[i + 2u] = NOP_WORD;
        jumps[j1] = jumps[jump_count - 1u];
        jump_count--;
        *jump_count_p = jump_count;
        /* Also reuse wT if fallthrough has `sub wR, wR, #lo` and optional `ubfx xR, xR, #0, #8`. */
        uint32_t sub_wr = 0x51000000u | (lo << 10) | (r0 << 5) | r0;
        uint32_t ubfx_b = 0xd3401c00u | (r0 << 5) | r0; /* ubfx xR, xR, #0, #8 */
        bool reused_sub = false;
        for (uint32_t k = i + 4u; k < nw && k <= i + 10u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if (!reused_sub && wk == sub_wr) {
                code[k] = 0x2a0003e0u | (rt << 16) | r0; /* mov wR, wT (zero-extends!) */
                reused_sub = true;
                continue;
            }
            if (reused_sub && (hi - lo) <= 255u && wk == ubfx_b) {
                code[k] = NOP_WORD;
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || (dk.gpr_write & ((UINT64_C(1) << rt) | (UINT64_C(1) << r0)))) break;
        }
    }

    /* 1q5. Fold `lsl xD, xS, #sh; [safe]; mov wM, wA; [safe]; add xD, xD, xM`
     *      (when wA is zero-extended / produced by `sub wA, wB, #imm` and xM dead after add)
     *      -> `add xD, xA, xS, lsl #sh`. */
    for (uint32_t i = 0; i + 2u < nw; ++i) {
        if (has_reloc[i] || is_label[i + 1u]) continue;
        uint32_t wl = code[i];
        /* 64-bit lsl imm: ubfm xD, xS, #(-sh mod 64), #(63 - sh) */
        if ((wl & 0xffc00000u) != 0xd3400000u) continue;
        uint32_t immr = bits(wl, 21, 16), imms = bits(wl, 15, 10);
        if (imms + 1u != immr) continue;
        uint32_t sh = 64u - immr;
        if (sh == 0u || sh >= 64u) continue;
        uint32_t rd = bits(wl, 4, 0), rs = bits(wl, 9, 5);
        if (rd >= 29u || rs >= 29u) continue;
        uint64_t rdm = UINT64_C(1) << rd, rsm = UINT64_C(1) << rs;
        uint32_t add_idx = UINT32_MAX, rm = 31u;
        for (uint32_t k = i + 1u; k < nw && k <= i + 6u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xffe0fc00u) == 0x8b000000u && bits(wk, 4, 0) == rd) {
                uint32_t arn = bits(wk, 9, 5), arm = bits(wk, 20, 16);
                if (arn == rd && arm != rd && arm < 29u) { add_idx = k; rm = arm; break; }
                if (arm == rd && arn != rd && arn < 29u) { add_idx = k; rm = arn; break; }
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || ((dk.gpr_read | dk.gpr_write) & rdm) || (dk.gpr_write & rsm)) break;
        }
        if (add_idx == UINT32_MAX || rm >= 29u || rm == rs) continue;
        /* Check if `rm` came from `mov wM, wA` between i+1 and add_idx (with xA unmodified and xM dead after). */
        uint32_t mov_idx = UINT32_MAX, ra = rm;
        for (uint32_t k = i + 1u; k < add_idx; ++k) {
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xffe0ffe0u) == 0x2a0003e0u && bits(wk, 4, 0) == rm) {
                uint32_t src = bits(wk, 20, 16);
                if (src < 29u && src != rd && src != rs) {
                    mov_idx = k;
                    ra = src;
                }
            }
        }
        if (mov_idx != UINT32_MAX) {
            uint64_t ram = UINT64_C(1) << ra, rmm = UINT64_C(1) << rm;
            bool ok = true;
            for (uint32_t k = mov_idx + 1u; k < add_idx; ++k) {
                if (is_nop(code[k])) continue;
                InsnDesc dk = describe_insn(code[k], dynamic_sp);
                if (dk.gpr_write & (ram | rmm)) { ok = false; break; }
                if (dk.gpr_read & rmm) { ok = false; break; }
            }
            if (ok && reg_dead_from(code, base_pc, nw, add_idx + 1u, rm, is_label,
                                    targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[i] = NOP_WORD;
                code[mov_idx] = NOP_WORD;
                code[add_idx] = em_a64_addsub_shifted(true, false, false, (int)rd, (int)ra, (int)rs, EM_SH_LSL, sh);
                continue;
            }
        }
        code[i] = NOP_WORD;
        code[add_idx] = em_a64_addsub_shifted(true, false, false, (int)rd, (int)rm, (int)rs, EM_SH_LSL, sh);
    }

    /* 1q6. 3-way small-byte equality compare chain -> single 64-bit bitmask test. */
    pass_fold_cmp3_bitmask(code, base_pc, nw, is_label, has_reloc,
                           targets, target_count, jumps, jump_count_p, dynamic_sp);
    jump_count = *jump_count_p;

    /* 1r. Sink a cold-only frame-slot copy (`add rA, sp, #src; ldr rt, [rA]; ...; str rt, [sp, #dst]; b.cc L_cold`)
     *     into a single-predecessor `L_cold` block by rewriting `L_cold`'s `ldr rX, [sp, #dst]` -> `ldr rX, [sp, #src]`
     *     when `[sp, #dst]` is dead on the fallthrough path and `[sp, #src]` is unmodified before the read in `L_cold`. */
    if (!dynamic_sp) {
        for (uint32_t i = 0; i < nw; ++i) {
            if (has_reloc[i] || !is_cond_branch(code[i])) continue;
            int ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
            if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) continue;
            uint32_t tpc = targets[jumps[ji].label].pc;
            if (tpc < base_pc || ((tpc - base_pc) & 3u) != 0u) continue;
            uint32_t tidx = (tpc - base_pc) / 4u;
            if (tidx >= nw || tidx == 0u) continue;
            /* Require `tidx` has exactly 1 predecessor (this conditional branch). */
            uint32_t pcnt_t = 0u;
            for (uint32_t j = 0; j < jump_count; ++j) {
                uint32_t l = jumps[j].label;
                if (l < target_count && targets[l].placed && targets[l].pc == tpc) pcnt_t++;
            }
            if (pcnt_t != 1u) continue;
            uint32_t prev_t = tidx - 1u;
            while (prev_t > 0u && is_nop(code[prev_t]) && !is_label[prev_t]) prev_t--;
            if (!is_b(code[prev_t]) && !is_ret(code[prev_t]) && !is_br(code[prev_t]) && !is_brk(code[prev_t]))
                continue;
            /* Find `str rt, [sp, #dst]` (64-bit uimm) immediately before `i` (skipping NOPs/cmps). */
            uint32_t st_idx = UINT32_MAX;
            for (uint32_t back = 1u; back <= 3u && i >= back; ++back) {
                uint32_t k = i - back;
                if (is_label[k + 1u] || has_reloc[k]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                if ((wk & 0xffc003e0u) == 0xf90003e0u) { st_idx = k; break; }
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.barrier || dk.mem_store) break;
            }
            if (st_idx == UINT32_MAX) continue;
            uint32_t ws = code[st_idx];
            uint32_t rt = bits(ws, 4, 0);
            if (rt >= 29u || rt == 18u) continue;
            uint32_t dst_off = bits(ws, 21, 10) * 8u;
            /* Find matching `ldr rt, [rA]` fed by `add rA, sp, #src` (or direct `ldr rt, [sp, #src]`). */
            uint32_t ld_idx = UINT32_MAX, src_off = 0u;
            bool src_ok = false;
            uint64_t rtm = UINT64_C(1) << rt;
            for (uint32_t back = 1u; back <= 4u && st_idx >= back; ++back) {
                uint32_t k = st_idx - back;
                if (is_label[k + 1u] || has_reloc[k]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                if ((wk & 0xffc003e0u) == 0xf94003e0u && bits(wk, 4, 0) == rt) {
                    ld_idx = k;
                    src_off = bits(wk, 21, 10) * 8u;
                    src_ok = true;
                    break;
                }
                if ((wk & 0xffc00000u) == 0xf9400000u && bits(wk, 4, 0) == rt && bits(wk, 21, 10) == 0u) {
                    uint32_t ra = bits(wk, 9, 5);
                    if (ra < 29u) {
                        for (uint32_t b2 = 1u; b2 <= 3u && k >= b2; ++b2) {
                            uint32_t k2 = k - b2;
                            if (is_label[k2 + 1u] || has_reloc[k2]) break;
                            uint32_t wk2 = code[k2];
                            if (is_nop(wk2)) continue;
                            if ((wk2 & 0xff8003e0u) == 0x910003e0u && bits(wk2, 4, 0) == ra) {
                                uint32_t imm12 = bits(wk2, 21, 10) << (bits(wk2, 22, 22) ? 12 : 0);
                                if ((imm12 & 7u) == 0u && imm12 < 32768u) {
                                    ld_idx = k;
                                    src_off = imm12;
                                    src_ok = true;
                                }
                                break;
                            }
                            {
                                bool m64 = false;
                                uint32_t mrd = 0, mrn = 0;
                                if (is_mov_reg(wk2, &m64, &mrd, &mrn) && m64 && mrd == ra && mrn == 31u) {
                                    ld_idx = k;
                                    src_off = 0u;
                                    src_ok = true;
                                    break;
                                }
                            }
                            InsnDesc d2 = describe_insn(wk2, dynamic_sp);
                            if (d2.barrier || (d2.gpr_write & (UINT64_C(1) << ra))) break;
                        }
                    }
                    break;
                }
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.barrier || (dk.gpr_write & rtm)) break;
            }
            if (!src_ok || src_off == dst_off) continue;
            /* Ensure `src_off` is not overwritten between `ld_idx` and `i`. */
            bool src_clob = false;
            for (uint32_t m = ld_idx + 1u; m < i; ++m) {
                if (is_nop(code[m])) continue;
                InsnDesc dm = describe_insn(code[m], dynamic_sp);
                if (dm.mem_store && (!dm.mem_known || (dm.mem_base_sp &&
                    dm.mem_off < (int64_t)src_off + 8 && (int64_t)src_off < dm.mem_off + (int64_t)dm.mem_size))) {
                    src_clob = true;
                    break;
                }
            }
            if (src_clob) continue;
            /* Find `ldr rX, [sp, #dst_off]` inside `tidx`'s block before any write to `src_off` or `dst_off` or barrier. */
            uint32_t cold_ld = UINT32_MAX;
            for (uint32_t m = tidx; m < nw && m < tidx + 12u; ++m) {
                if (m > tidx && is_label[m]) break;
                if (has_reloc[m]) break;
                uint32_t wm = code[m];
                if (is_nop(wm)) continue;
                if ((wm & 0xffc003e0u) == 0xf94003e0u && bits(wm, 21, 10) * 8u == dst_off) {
                    cold_ld = m;
                    break;
                }
                InsnDesc dm = describe_insn(wm, dynamic_sp);
                if (dm.barrier || is_b(wm)) break;
                if (is_cond_branch(wm)) {
                    /* Allow skipping a trap-only conditional branch (`b.ne brk_lbl`). */
                    int jw = find_jump_at(jumps, jump_count, base_pc + m * 4u);
                    if (jw < 0 || jumps[jw].label >= target_count || !targets[jumps[jw].label].placed) break;
                    uint32_t wpc = targets[jumps[jw].label].pc;
                    if (wpc < base_pc || ((wpc - base_pc) & 3u) != 0u) break;
                    uint32_t widx = (wpc - base_pc) / 4u;
                    if (widx >= nw || !is_brk(code[widx])) break;
                    continue;
                }
                if (dm.mem_store && (!dm.mem_known || (dm.mem_base_sp &&
                    ((dm.mem_off < (int64_t)src_off + 8 && (int64_t)src_off < dm.mem_off + (int64_t)dm.mem_size) ||
                     (dm.mem_off < (int64_t)dst_off + 8 && (int64_t)dst_off < dm.mem_off + (int64_t)dm.mem_size)))))
                    break;
            }
            if (cold_ld == UINT32_MAX) continue;
            /* Verify `[sp, #dst_off]` is never read anywhere else in the function except `cold_ld`.
             * Skip non-stack heap loads when `dst_off` is proven to be a non-escaping EM_HOME_SLOT. */
            bool dst_strictly_home = false;
            if (g_dead_fn && g_dead_fn->plan && g_dead_fn->plan->base == 29 &&
                g_dead_fn->plan->frame_bytes > 0u && g_dead_fn->plan->frame_bytes <= 16384u &&
                dst_off + 8u <= g_dead_fn->plan->frame_bytes) {
                bool any_esc = false;
                uint32_t data_top = g_dead_fn->plan->frame_bytes - g_dead_fn->plan->save_bytes;
                for (uint32_t m = 0; m < nw; ++m) {
                    uint32_t wm = code[m];
                    if ((wm & 0xff800000u) != 0x91000000u && (wm & 0xff800000u) != 0xd1000000u) continue;
                    if (bits(wm, 9, 5) != 31u) continue;
                    int64_t imm = (int64_t)bits(wm, 21, 10) << (bits(wm, 22, 22) ? 12 : 0);
                    if ((wm & 0xff800000u) == 0xd1000000u) imm = -imm;
                    if (imm >= (int64_t)dst_off && imm < (int64_t)dst_off + 8) { any_esc = true; break; }
                    /* Also reject if imm falls in an overlapping home/frame_addr span. */
                    if (g_dead_fn->f) {
                        for (uint32_t v = 0; v < g_dead_fn->f->value_count; ++v) {
                            const EmHome *h = &g_dead_fn->homes[v];
                            if ((h->kind == EM_HOME_SLOT || h->kind == EM_HOME_FRAME_ADDR) &&
                                !(h->offset & EM_BUFFER) && h->offset > 0u && h->offset <= data_top && h->size > 0u) {
                                int64_t hs = (int64_t)(data_top - h->offset);
                                int64_t he = hs + (int64_t)h->size;
                                if (hs <= imm && imm < he && hs < (int64_t)dst_off + 8 && (int64_t)dst_off < he) {
                                    any_esc = true;
                                    break;
                                }
                            }
                        }
                        if (any_esc) break;
                    }
                }
                if (!any_esc && g_dead_fn->f) {
                    for (uint32_t v = 0; v < g_dead_fn->f->value_count; ++v) {
                        const EmHome *h = &g_dead_fn->homes[v];
                        if (h->kind == EM_HOME_SLOT && !(h->offset & EM_BUFFER) &&
                            h->offset > 0u && h->offset <= data_top && h->size >= 8u) {
                            uint32_t hs = data_top - h->offset;
                            if (hs <= dst_off && dst_off + 8u <= hs + h->size) {
                                dst_strictly_home = true;
                                break;
                            }
                        }
                    }
                }
            }
            bool other_read = false;
            for (uint32_t m = 0; m < nw; ++m) {
                if (m == cold_ld || is_nop(code[m])) continue;
                InsnDesc dm = describe_insn(code[m], dynamic_sp);
                if (!dm.mem_load) continue;
                if (!dm.mem_known) {
                    if (!dst_strictly_home || dm.reads_sp) { other_read = true; break; }
                    continue;
                }
                if (dm.mem_base_sp && dm.mem_off < (int64_t)dst_off + 8 &&
                    (int64_t)dst_off < dm.mem_off + (int64_t)dm.mem_size) {
                    other_read = true;
                    break;
                }
            }
            if (other_read) continue;
            uint32_t cold_rt = bits(code[cold_ld], 4, 0);
            code[cold_ld] = 0xf94003e0u | ((src_off / 8u) << 10) | cold_rt;
            code[st_idx] = NOP_WORD;
            if (reg_dead_from(code, base_pc, nw, ld_idx + 1u, rt, is_label,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[ld_idx] = NOP_WORD;
            }
        }
    }
}

/* ---- Pass 2: General If-Conversion (csel / csinc / csinv / csneg) ---- */

/* Count incoming jump references to each word offset `idx` in [0, nw]. */
static void count_preds(uint32_t base_pc, uint32_t nw,
                        const EmLabelTarget *targets, uint32_t target_count,
                        const EmJumpEntry *jumps, uint32_t jump_count,
                        uint32_t *pred_count) {
    memset(pred_count, 0, sizeof(uint32_t) * (nw + 1u));
    for (uint32_t i = 0; i < jump_count; ++i) {
        uint32_t l = jumps[i].label;
        if (l >= target_count || !targets[l].placed) continue;
        if (targets[l].pc < base_pc) continue;
        uint32_t idx = (targets[l].pc - base_pc) / 4u;
        if (idx <= nw) pred_count[idx]++;
    }
}

/* Match a pure single-word arm producing a value into `rd`. */
typedef enum ArmValKind {
    ARM_VAL_NONE = 0,
    ARM_VAL_REG,
    ARM_VAL_ZERO,
    ARM_VAL_ONE,
    ARM_VAL_ADD1,
    ARM_VAL_NEG,
    ARM_VAL_MVN
} ArmValKind;

typedef struct ArmVal {
    ArmValKind kind;
    bool is64;
    uint32_t rd;
    uint32_t rn;
} ArmVal;

static ArmVal match_arm_val(uint32_t w) {
    ArmVal v = {0};
    uint32_t imm = 0;
    if (is_mov_reg(w, &v.is64, &v.rd, &v.rn)) {
        v.kind = (v.rn == 31u) ? ARM_VAL_ZERO : ARM_VAL_REG;
        return v;
    }
    if (is_movz_imm16(w, &v.is64, &v.rd, &imm) && (imm == 0u || imm == 1u)) {
        v.kind = imm == 0u ? ARM_VAL_ZERO : ARM_VAL_ONE;
        v.rn = 31u;
        return v;
    }
    if (is_add_imm1(w, &v.is64, &v.rd, &v.rn)) {
        v.kind = ARM_VAL_ADD1;
        return v;
    }
    if (is_neg_reg(w, &v.is64, &v.rd, &v.rn)) {
        v.kind = ARM_VAL_NEG;
        return v;
    }
    if (is_mvn_reg(w, &v.is64, &v.rd, &v.rn)) {
        v.kind = ARM_VAL_MVN;
        return v;
    }
    return v;
}

static uint32_t emit_ifconv_pair(ArmVal t, ArmVal f, uint32_t cond) {
    /* Returns encoded csel/csinc/csinv/csneg word selecting `t` if `cond`, else `f`, or 0 if incompatible. */
    if (t.kind == ARM_VAL_NONE || f.kind == ARM_VAL_NONE || t.rd != f.rd || t.rd == 31u || t.rd == 29u)
        return 0u;
    bool is64 = t.is64 && f.is64;
    if (t.is64 != f.is64) {
        /* Allow 0/1 constant to adapt width cleanly. */
        if (t.kind == ARM_VAL_ZERO || t.kind == ARM_VAL_ONE) is64 = f.is64;
        else if (f.kind == ARM_VAL_ZERO || f.kind == ARM_VAL_ONE) is64 = t.is64;
        else return 0u;
    }
    uint32_t rd = t.rd;
    /* Both simple regs / zero -> csel */
    if ((t.kind == ARM_VAL_REG || t.kind == ARM_VAL_ZERO) &&
        (f.kind == ARM_VAL_REG || f.kind == ARM_VAL_ZERO)) {
        return encode_csel(is64, rd, t.kind == ARM_VAL_ZERO ? 31u : t.rn,
                           f.kind == ARM_VAL_ZERO ? 31u : f.rn, cond);
    }
    /* One is 1, other is 0 -> csinc (cset / csetm) */
    if (t.kind == ARM_VAL_ONE && f.kind == ARM_VAL_ZERO)
        return encode_csinc(is64, rd, 31u, 31u, cond ^ 1u);
    if (t.kind == ARM_VAL_ZERO && f.kind == ARM_VAL_ONE)
        return encode_csinc(is64, rd, 31u, 31u, cond);
    /* One is x+1, other is reg/zero -> csinc rd, other, x, inv(cond) */
    if (t.kind == ARM_VAL_ADD1 && (f.kind == ARM_VAL_REG || f.kind == ARM_VAL_ZERO))
        return encode_csinc(is64, rd, f.kind == ARM_VAL_ZERO ? 31u : f.rn, t.rn, cond ^ 1u);
    if (f.kind == ARM_VAL_ADD1 && (t.kind == ARM_VAL_REG || t.kind == ARM_VAL_ZERO))
        return encode_csinc(is64, rd, t.kind == ARM_VAL_ZERO ? 31u : t.rn, f.rn, cond);
    /* One is -x, other is reg/zero -> csneg rd, other, x, inv(cond) */
    if (t.kind == ARM_VAL_NEG && (f.kind == ARM_VAL_REG || f.kind == ARM_VAL_ZERO))
        return encode_csneg(is64, rd, f.kind == ARM_VAL_ZERO ? 31u : f.rn, t.rn, cond ^ 1u);
    if (f.kind == ARM_VAL_NEG && (t.kind == ARM_VAL_REG || t.kind == ARM_VAL_ZERO))
        return encode_csneg(is64, rd, t.kind == ARM_VAL_ZERO ? 31u : t.rn, f.rn, cond);
    /* One is ~x, other is reg/zero -> csinv rd, other, x, inv(cond) */
    if (t.kind == ARM_VAL_MVN && (f.kind == ARM_VAL_REG || f.kind == ARM_VAL_ZERO))
        return encode_csinv(is64, rd, f.kind == ARM_VAL_ZERO ? 31u : f.rn, t.rn, cond ^ 1u);
    if (f.kind == ARM_VAL_MVN && (t.kind == ARM_VAL_REG || t.kind == ARM_VAL_ZERO))
        return encode_csinv(is64, rd, t.kind == ARM_VAL_ZERO ? 31u : t.rn, f.rn, cond);
    return 0u;
}

static void pass_if_conversion(uint32_t *code, uint32_t base_pc, uint32_t nw,
                               const bool *is_label, const bool *has_reloc,
                               const EmLabelTarget *targets, uint32_t target_count,
                               EmJumpEntry *jumps, uint32_t *jump_count,
                               uint32_t *pred_count) {
    /*
     * Pattern A (2-arm diamond):
     *   [i]   b.cond L_else
     *   [i+1] <then: 1 pure val op into rd>
     *   [i+2] b L_join
     *   [i+3] (L_else, pred_count == 1) <else: 1 pure val op into rd>
     *   [i+4] (L_join)
     * -> [i] NOP, [i+1] csel/csinc/csinv/csneg rd, then, else, inv(cond), [i+2] NOP, [i+3] NOP
     *
     * Pattern B (1-arm triangle):
     *   [i]   b.cond L_join
     *   [i+1] <then: 1 pure val op into rd>
     *   [i+2] (L_join)
     * -> [i] NOP, [i+1] csel/csinc/csinv/csneg rd, then, rd, inv(cond)
     */
    count_preds(base_pc, nw, targets, target_count, jumps, *jump_count, pred_count);
    for (uint32_t i = 0; i < nw; ++i) {
        if (!is_bcond(code[i]) || has_reloc[i]) continue;
        int j0 = find_jump_at(jumps, *jump_count, base_pc + i * 4u);
        if (j0 < 0) continue;
        uint32_t cond = bits(code[i], 3, 0);
        if (cond >= 14u) continue;
        uint32_t l0 = jumps[j0].label;
        if (l0 >= target_count || !targets[l0].placed || targets[l0].pc < base_pc) continue;
        uint32_t t0 = (targets[l0].pc - base_pc) / 4u;

        /* Pattern A: 2-arm diamond ending at L_join (i + 4u is allowed to be a label!). */
        if (i + 4u <= nw && t0 == i + 3u && pred_count[t0] == 1u &&
            !is_label[i + 1u] && !is_label[i + 2u] &&
            !has_reloc[i + 1u] && !has_reloc[i + 2u] && !has_reloc[i + 3u] &&
            is_b(code[i + 2u])) {
            int j1 = find_jump_at(jumps, *jump_count, base_pc + (i + 2u) * 4u);
            if (j1 >= 0) {
                uint32_t l1 = jumps[j1].label;
                if (l1 < target_count && targets[l1].placed && targets[l1].pc == base_pc + (i + 4u) * 4u) {
                    ArmVal vt = match_arm_val(code[i + 1u]);
                    ArmVal vf = match_arm_val(code[i + 3u]);
                    uint32_t sel = emit_ifconv_pair(vt, vf, cond ^ 1u);
                    if (sel) {
                        code[i] = NOP_WORD;
                        code[i + 1u] = sel;
                        code[i + 2u] = NOP_WORD;
                        code[i + 3u] = NOP_WORD;
                        jumps[j0].label = UINT32_MAX;
                        jumps[j1].label = UINT32_MAX;
                        i += 3u;
                        continue;
                    }
                }
            }
        }
        if (i + 2u <= nw && t0 == i + 2u && !is_label[i + 1u] && !has_reloc[i + 1u]) {
            ArmVal vt = match_arm_val(code[i + 1u]);
            if (vt.kind != ARM_VAL_NONE && vt.rd < 31u && vt.rd != 29u) {
                ArmVal vf = {.kind = ARM_VAL_REG, .is64 = vt.is64, .rd = vt.rd, .rn = vt.rd};
                uint32_t sel = emit_ifconv_pair(vt, vf, cond ^ 1u);
                if (sel) {
                    code[i] = NOP_WORD;
                    code[i + 1u] = sel;
                    jumps[j0].label = UINT32_MAX;
                    i += 1u;
                    continue;
                }
            }
        }
    }

    /* Compact removed jump entries. */
    uint32_t out = 0;
    for (uint32_t i = 0; i < *jump_count; ++i) {
        if (jumps[i].label != UINT32_MAX) jumps[out++] = jumps[i];
    }
    *jump_count = out;
}

/* ---- Pass 2b: Branchless 3-way range-clamp if-conversion ---- */

static bool decode_cmp_imm_w(uint32_t w, bool *is64_out, bool *is_cmn_out,
                             uint32_t *rn_out, uint64_t *imm_out) {
    bool is_cmp = (w & 0x7f80001fu) == 0x7100001fu;
    bool is_cmn = (w & 0x7f80001fu) == 0x3100001fu;
    if (!is_cmp && !is_cmn) return false;
    uint32_t rn = bits(w, 9, 5);
    if (rn >= 31u) return false;
    *is64_out = bits(w, 31, 31) != 0;
    *is_cmn_out = is_cmn;
    *rn_out = rn;
    *imm_out = (uint64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12u : 0u);
    return true;
}

static bool eval_arm_cmp_cond(uint32_t cond, bool is64, bool is_cmn,
                              uint64_t lhs, uint64_t imm) {
    bool n, z, c, v;
    if (is64) {
        uint64_t op2 = is_cmn ? imm : ~imm;
        unsigned __int128 sum = (unsigned __int128)lhs + (unsigned __int128)op2 + (is_cmn ? 0u : 1u);
        uint64_t res = (uint64_t)sum;
        c = (sum >> 64) != 0;
        n = (res >> 63) != 0;
        z = (res == 0);
        v = (((~(lhs ^ op2)) & (lhs ^ res)) >> 63) != 0;
    } else {
        uint32_t l32 = (uint32_t)lhs;
        uint32_t o32 = is_cmn ? (uint32_t)imm : ~(uint32_t)imm;
        uint64_t sum = (uint64_t)l32 + (uint64_t)o32 + (is_cmn ? 0u : 1u);
        uint32_t res = (uint32_t)sum;
        c = (sum >> 32) != 0;
        n = (res >> 31) != 0;
        z = (res == 0);
        v = (((~(l32 ^ o32)) & (l32 ^ res)) >> 31) != 0;
    }
    switch (cond) {
    case 0u:  return z;
    case 1u:  return !z;
    case 2u:  return c;
    case 3u:  return !c;
    case 4u:  return n;
    case 5u:  return !n;
    case 6u:  return v;
    case 7u:  return !v;
    case 8u:  return c && !z;
    case 9u:  return !c || z;
    case 10u: return n == v;
    case 11u: return n != v;
    case 12u: return !z && (n == v);
    case 13u: return z || (n != v);
    default:  return true;
    }
}

static bool match_clamp_arm(uint32_t w, uint32_t dst_r, bool *is_imm_out,
                            uint32_t *src_r_out, uint64_t *val_out) {
    bool is64 = false;
    uint32_t rd = 0, rm = 0, imm = 0;
    if (is_mov_reg(w, &is64, &rd, &rm) && rd == dst_r && rm < 31u) {
        *is_imm_out = false;
        *src_r_out = rm;
        *val_out = 0;
        return true;
    }
    if (is_movz_imm16(w, &is64, &rd, &imm) && rd == dst_r) {
        *is_imm_out = true;
        *src_r_out = 31u;
        *val_out = (uint64_t)imm;
        return true;
    }
    return false;
}

static bool match_clamp_mid_ext(uint32_t w, uint32_t r, bool *has_ext_out,
                                bool *is_signed_out, uint32_t *ebits_out) {
    uint32_t rd = 0, rn = 0;
    if (is_uxtb(w, &rd, &rn) && rd == r && rn == r) {
        *has_ext_out = true; *is_signed_out = false; *ebits_out = 8u; return true;
    }
    if ((w & 0x7fbffc00u) == 0x53003c00u && bits(w, 31, 31) == bits(w, 22, 22) &&
        bits(w, 4, 0) == r && bits(w, 9, 5) == r) {
        *has_ext_out = true; *is_signed_out = false; *ebits_out = 16u; return true;
    }
    if ((w & 0x7fbffc00u) == 0x13001c00u && bits(w, 31, 31) == bits(w, 22, 22) &&
        bits(w, 4, 0) == r && bits(w, 9, 5) == r) {
        *has_ext_out = true; *is_signed_out = true; *ebits_out = 8u; return true;
    }
    if ((w & 0x7fbffc00u) == 0x13003c00u && bits(w, 31, 31) == bits(w, 22, 22) &&
        bits(w, 4, 0) == r && bits(w, 9, 5) == r) {
        *has_ext_out = true; *is_signed_out = true; *ebits_out = 16u; return true;
    }
    return false;
}

static bool const_survives_ext(uint64_t val, bool is64, bool has_ext,
                               bool is_signed, uint32_t ebits) {
    if (!has_ext) return true;
    uint64_t mask = (ebits == 8u) ? 0xffu : 0xffffu;
    if (!is_signed) return (val & ~mask) == 0u;
    uint64_t v = is64 ? val : (uint64_t)(uint32_t)val;
    int64_t sv = (ebits == 8u) ? (int64_t)(int8_t)(v & 0xffu)
                               : (int64_t)(int16_t)(v & 0xffffu);
    uint64_t reext = is64 ? (uint64_t)sv : (uint64_t)(uint32_t)sv;
    return reext == v;
}

/* A branch may still name a label, or already carry its displacement.
 * Index the first jump at each word, just as find_jump_at does. */
static void index_jumps(uint32_t *at, uint32_t base_pc, uint32_t nw,
                        const EmJumpEntry *jumps, uint32_t jump_count) {
    for (uint32_t j = jump_count; j--;) {
        uint32_t off = jumps[j].at - base_pc;
        if (!(off & 3u) && off / 4u < nw) at[off / 4u] = j + 1u;
    }
}

static uint32_t inline_branch_target(uint32_t w, uint32_t p) {
    int32_t delta = is_b(w) ? (int32_t)(w << 6) >> 6 :
                    is_tb(w) ? (int32_t)(w << 13) >> 18 : (int32_t)(w << 8) >> 13;
    return p + (uint32_t)delta;
}

typedef struct SchedEdges {
    uint32_t next[2]; /* fallthrough, then taken */
    bool tracked;
} SchedEdges;

static SchedEdges sched_edges(uint32_t w, uint32_t p, uint32_t base_pc, uint32_t nw,
                              const EmLabelTarget *targets, uint32_t target_count,
                              const EmJumpEntry *jumps, uint32_t jump) {
    bool stop = is_b(w) || is_ret(w) || is_brk(w) || is_br(w);
    SchedEdges edges = {.next = {stop ? nw : p + 1u, nw}};
    if (!is_b(w) && !is_cond_branch(w)) return edges;
    uint32_t label = jump ? jumps[jump - 1u].label : UINT32_MAX;
    if (label < target_count && targets[label].placed) {
        uint32_t dest = targets[label].pc;
        edges.tracked = dest >= base_pc && !((dest - base_pc) & 3u);
        if (edges.tracked) edges.next[1] = (dest - base_pc) / 4u;
    } else {
        edges.next[1] = inline_branch_target(w, p);
    }
    return edges;
}

typedef struct SchedFlow {
    SchedEdges edges;
    bool queued;
    uint64_t defined, blocked;
} SchedFlow;

static void build_sched_flow(SchedFlow *flow, const uint32_t *code, uint32_t base_pc, uint32_t nw,
                             const EmLabelTarget *targets, uint32_t target_count,
                             const EmJumpEntry *jumps, const uint32_t *at) {
    for (uint32_t p = 0; p < nw; ++p) {
        SchedEdges edges = sched_edges(code[p], p, base_pc, nw, targets, target_count, jumps, at[p]);
        flow[p] = (SchedFlow){.edges = edges};
    }
}

/* A bit at a use means some path from entry or a clobber avoids its
 * definition. This answers both strict dominance and the backward store
 * check. Seed stores even in unreachable blocks, since their edges into
 * a reachable join also count. Each bit crosses each edge at most once
 * as new information. No iteration limit is needed for loops. */
static void propagate_blocked(SchedFlow *flow, uint32_t nw, uint32_t *work, uint64_t active) {
    uint32_t count = 0;
    flow[0].blocked = active;
    for (uint32_t p = nw; p--;) {
        if (!flow[p].blocked) continue;
        flow[p].queued = true;
        work[count++] = p;
    }
    while (count) {
        SchedFlow *from = &flow[work[--count]];
        from->queued = false;
        uint64_t out = from->blocked & ~from->defined;
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t p = from->edges.next[i];
            if (p >= nw || !(out & ~flow[p].blocked)) continue;
            flow[p].blocked |= out;
            if (!flow[p].queued) {
                flow[p].queued = true;
                work[count++] = p;
            }
        }
    }
}

/* Each client already knows one definition per register of interest.
 * Solve all of their dominance queries together, lazily, for this CFG.
 * A rewrite that changes an edge must invalidate the solution. */
typedef struct RegDominance {
    SchedFlow *flow;
    uint32_t *work;
    bool ready;
} RegDominance;

static bool reg_def_dominates(RegDominance *dom, const uint32_t defs[32], uint32_t reg, uint32_t use,
                              const uint32_t *code, uint32_t base_pc, uint32_t nw,
                              const EmLabelTarget *targets, uint32_t target_count,
                              const EmJumpEntry *jumps, uint32_t jump_count, Arena *scratch) {
    if (defs[reg] == use) return false;
    if (!defs[reg]) return true;
    if (!dom->ready) {
        if (!dom->flow) {
            dom->flow = ONE_NEW_N(scratch, SchedFlow, nw);
            dom->work = ONE_NEW_N(scratch, uint32_t, nw);
        } else {
            memset(dom->work, 0, sizeof(uint32_t) * nw);
        }
        index_jumps(dom->work, base_pc, nw, jumps, jump_count);
        build_sched_flow(dom->flow, code, base_pc, nw, targets, target_count, jumps, dom->work);
        for (uint32_t r = 0; r < 32u; ++r) dom->flow[defs[r]].defined |= UINT64_C(1) << r;
        propagate_blocked(dom->flow, nw, dom->work, UINT32_MAX);
        dom->ready = true;
    }
    return !(dom->flow[use].blocked & (UINT64_C(1) << reg));
}

typedef struct MovzDefs {
    RegDominance dom;
    uint32_t at[32], value[32], valid;
    bool scanned;
} MovzDefs;

static bool find_unique_movz_const(MovzDefs *defs, const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                   const EmLabelTarget *targets, uint32_t target_count,
                                   const EmJumpEntry *jumps, uint32_t jump_count,
                                   uint32_t reg, uint32_t use_idx, bool dynamic_sp,
                                   uint64_t *val_out, Arena *scratch) {
    if (reg >= 31u) return false;
    if (!defs->scanned) {
        defs->scanned = true;
        defs->dom.ready = false;
        defs->valid = 0;
        uint32_t written = 0;
        for (uint32_t p = 0; p < nw; ++p) {
            uint32_t w = code[p];
            uint32_t writes = (uint32_t)describe_insn(w, dynamic_sp).gpr_write;
            if (!writes) continue;
            defs->valid &= ~writes;
            uint32_t rd, imm;
            if ((writes & ~written) && is_movz_imm16(w, NULL, &rd, &imm)) {
                defs->valid |= 1u << rd;
                defs->at[rd] = p;
                defs->value[rd] = imm;
            }
            written |= writes;
        }
    }
    if (!(defs->valid & (1u << reg)) ||
        !reg_def_dominates(&defs->dom, defs->at, reg, use_idx, code, base_pc, nw,
                           targets, target_count, jumps, jump_count, scratch)) return false;
    *val_out = defs->value[reg];
    return true;
}

static bool ranges_disjoint(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1) {
    return a1 <= b0 || b1 <= a0;
}

static uint32_t jump_target_idx(const EmJumpEntry *jumps, uint32_t jump_count,
                                const EmLabelTarget *targets, uint32_t target_count,
                                uint32_t base_pc, uint32_t nw, uint32_t widx, int *ji_out) {
    int ji = find_jump_at(jumps, jump_count, base_pc + widx * 4u);
    if (ji_out) *ji_out = ji;
    if (ji < 0) return nw + 1u;
    uint32_t l = jumps[ji].label;
    if (l >= target_count || !targets[l].placed || targets[l].pc < base_pc) return nw + 1u;
    uint32_t off = targets[l].pc - base_pc;
    if ((off & 3u) != 0u) return nw + 1u;
    return off / 4u;
}

static bool pass_range_clamp_ifconv(EmFn *e, MeSec **sec_p, uint32_t base_pc, uint32_t *end_pc_p,
                                    const bool *is_label, const bool *has_reloc,
                                    EmLabelTarget *targets, uint32_t target_count,
                                    EmJumpEntry *jumps, uint32_t *jump_count,
                                    uint32_t *pred_count, bool dynamic_sp,
                                    Arena *scratch, bool *expanded_out) {
    *expanded_out = false;
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 6u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);

    bool allow_expand = (nw <= 2048u);
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_adr(w)) { allow_expand = false; break; }
        if ((is_b(w) || is_cond_branch(w)) &&
            find_jump_at(jumps, *jump_count, base_pc + p * 4u) < 0) {
            allow_expand = false;
            break;
        }
    }

    count_preds(base_pc, nw, targets, target_count, jumps, *jump_count, pred_count);

    MovzDefs movz = {0};
    /* Try Shape 2 (contiguous 3-way clamp -> in-place, zero expansion). */
    for (uint32_t p = 0; p + 5u <= nw; ++p) {
        if (has_reloc[p] || has_reloc[p + 1u] || has_reloc[p + 2u] ||
            has_reloc[p + 3u] || has_reloc[p + 4u]) continue;
        if (is_label[p + 1u] || is_label[p + 2u] || is_label[p + 3u] || is_label[p + 4u]) continue;
        bool is64_1 = false, cmn1 = false, is64_2 = false, cmn2 = false;
        uint32_t r1 = 0, r2 = 0;
        uint64_t imm1 = 0, imm2 = 0;
        if (!decode_cmp_imm_w(code[p], &is64_1, &cmn1, &r1, &imm1)) continue;
        if (!is_bcond(code[p + 1u])) continue;
        if (!decode_cmp_imm_w(code[p + 2u], &is64_2, &cmn2, &r2, &imm2)) continue;
        if (!is_bcond(code[p + 3u]) || !is_b(code[p + 4u])) continue;
        if (is64_1 != is64_2 || r1 != r2) continue;
        uint32_t c1 = bits(code[p + 1u], 3, 0);
        uint32_t c2 = bits(code[p + 3u], 3, 0);
        if (c1 >= 14u || c2 >= 14u) continue;

        int j_hi = -1, j_lo = -1, j_mid = -1;
        uint32_t hi = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, p + 1u, &j_hi);
        uint32_t lo = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, p + 3u, &j_lo);
        uint32_t mid = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, p + 4u, &j_mid);
        if (hi >= nw || lo >= nw || mid >= nw) continue;
        if (pred_count[hi] != 1u || pred_count[lo] != 1u || pred_count[mid] != 1u) continue;
        if (hi + 2u > nw || mid + 2u > nw || lo + 1u > nw) continue;
        if (!is_b(code[hi + 1u]) || !is_b(code[mid + 1u])) continue;
        if (has_reloc[hi] || has_reloc[hi + 1u] || has_reloc[mid] || has_reloc[mid + 1u] || has_reloc[lo]) continue;
        if (is_label[hi + 1u] || is_label[mid + 1u]) continue;

        int j_hi_end = -1, j_mid_end = -1, j_lo_end = -1;
        uint32_t join_hi = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, hi + 1u, &j_hi_end);
        uint32_t join_mid = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, mid + 1u, &j_mid_end);
        if (join_hi != join_mid || join_hi > nw) continue;
        uint32_t lo_end = lo + 1u;
        if (lo + 1u != join_hi) {
            if (lo + 2u > nw || has_reloc[lo + 1u] || is_label[lo + 1u] || !is_b(code[lo + 1u])) continue;
            uint32_t join_lo = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, lo + 1u, &j_lo_end);
            if (join_lo != join_hi) continue;
            lo_end = lo + 2u;
        }
        /* Require contiguous layout [p .. join_hi) so in-place rewrite stays branch-free. */
        uint32_t span_len = join_hi - p;
        if (p + 7u > join_hi || hi < p + 5u || mid < p + 5u || lo < p + 5u ||
            hi + 2u > join_hi || mid + 2u > join_hi || lo_end > join_hi) continue;
        if (!ranges_disjoint(hi, hi + 2u, mid, mid + 2u) ||
            !ranges_disjoint(hi, hi + 2u, lo, lo_end) ||
            !ranges_disjoint(mid, mid + 2u, lo, lo_end)) continue;

        bool v1_imm = false, v2_imm = false, has_ext = false, ext_signed = false;
        uint32_t v1_r = 0, v2_r = 0, ext_bits = 0;
        uint64_t v1_val = 0, v2_val = 0;
        if (!match_clamp_arm(code[hi], r1, &v1_imm, &v1_r, &v1_val)) continue;
        if (!match_clamp_arm(code[lo], r1, &v2_imm, &v2_r, &v2_val)) continue;
        if (!match_clamp_mid_ext(code[mid], r1, &has_ext, &ext_signed, &ext_bits)) continue;
        if (!v1_imm && !find_unique_movz_const(&movz, code, base_pc, nw, targets, target_count,
                                              jumps, *jump_count, v1_r, p, dynamic_sp,
                                              &v1_val, scratch))
            continue;
        if (!v2_imm && !find_unique_movz_const(&movz, code, base_pc, nw, targets, target_count,
                                              jumps, *jump_count, v2_r, p, dynamic_sp,
                                              &v2_val, scratch))
            continue;
        if (eval_arm_cmp_cond(c2, is64_2, cmn2, v1_val, imm2)) continue;
        if (!const_survives_ext(v1_val, is64_1, has_ext, ext_signed, ext_bits)) continue;
        if (!const_survives_ext(v2_val, is64_1, has_ext, ext_signed, ext_bits)) continue;

        /* Pick dead scratch regs for any immediate clamp bounds. */
        uint32_t sc1 = v1_r, sc2 = v2_r;
        uint32_t need_mov = (v1_imm ? 1u : 0u) + (v2_imm ? 1u : 0u);
        if (5u + (has_ext ? 1u : 0u) + need_mov > span_len) continue;
        if (v1_imm || v2_imm) {
            uint32_t picked[2] = {31u, 31u};
            uint32_t np = 0;
            for (uint32_t cr = 9u; cr <= 15u && np < need_mov; ++cr) {
                if (cr == r1 || (!v1_imm && cr == v1_r) || (!v2_imm && cr == v2_r)) continue;
                if (reg_dead_from(code, base_pc, nw, join_hi, cr, is_label,
                                  targets, target_count, jumps, *jump_count, dynamic_sp, 0)) {
                    picked[np++] = cr;
                }
            }
            if (np < need_mov) continue;
            uint32_t pi = 0;
            if (v1_imm) sc1 = picked[pi++];
            if (v2_imm) sc2 = picked[pi++];
        }
        uint32_t mid_w = code[mid];
        uint32_t cmp1_w = code[p];
        uint32_t cmp2_w = code[p + 2u];
        uint32_t out_w[8];
        uint32_t nout = 0;
        if (v1_imm) out_w[nout++] = (is64_1 ? 0xd2800000u : 0x52800000u) | ((uint32_t)v1_val << 5) | sc1;
        if (v2_imm) out_w[nout++] = (is64_1 ? 0xd2800000u : 0x52800000u) | ((uint32_t)v2_val << 5) | sc2;
        out_w[nout++] = cmp1_w;
        out_w[nout++] = encode_csel(is64_1, r1, sc1, r1, c1);
        out_w[nout++] = cmp2_w;
        out_w[nout++] = encode_csel(is64_1, r1, sc2, r1, c2);
        if (has_ext) out_w[nout++] = mid_w;
        if (nout > span_len) continue;
        for (uint32_t k = 0; k < nout; ++k) code[p + k] = out_w[k];
        for (uint32_t k = nout; k < span_len; ++k) code[p + k] = NOP_WORD;
        movz.scanned = false;
        jumps[j_hi].label = UINT32_MAX;
        jumps[j_lo].label = UINT32_MAX;
        jumps[j_mid].label = UINT32_MAX;
        jumps[j_hi_end].label = UINT32_MAX;
        jumps[j_mid_end].label = UINT32_MAX;
        if (j_lo_end >= 0) jumps[j_lo_end].label = UINT32_MAX;
        p = join_hi - 1u;
    }

    /* Compact removed jump entries from Shape 2. */
    {
        uint32_t out = 0;
        for (uint32_t i = 0; i < *jump_count; ++i) {
            if (jumps[i].label != UINT32_MAX) jumps[out++] = jumps[i];
        }
        *jump_count = out;
    }

    movz.scanned = false;
    /* Shape 1 (split hot/cold 3-way clamp -> expand at [p..p+3] and NOP cold arms). */
    if (!allow_expand) return true;
    count_preds(base_pc, nw, targets, target_count, jumps, *jump_count, pred_count);

    typedef struct ClampRep { uint32_t w[6]; } ClampRep;
    uint32_t *extra = ONE_NEW_N(scratch, uint32_t, nw);
    uint32_t *rep_len = ONE_NEW_N(scratch, uint32_t, nw);
    ClampRep *rep_words = ONE_NEW_N(scratch, ClampRep, nw);
    uint8_t *killed = ONE_NEW_N(scratch, uint8_t, nw);
    uint32_t total_extra = 0;
    bool any_exp = false;

    for (uint32_t p = 0; p + 3u <= nw; ++p) {
        if (killed[p] || killed[p + 1u] || killed[p + 2u]) continue;
        if (has_reloc[p] || has_reloc[p + 1u] || has_reloc[p + 2u]) continue;
        if (is_label[p + 1u] || is_label[p + 2u]) continue;
        bool is64_1 = false, cmn1 = false, is64_2 = false, cmn2 = false;
        uint32_t r1 = 0, r2 = 0;
        uint64_t imm1 = 0, imm2 = 0;
        if (!decode_cmp_imm_w(code[p], &is64_1, &cmn1, &r1, &imm1)) continue;
        if (!is_bcond(code[p + 1u])) continue;
        uint32_t c1_br = bits(code[p + 1u], 3, 0);
        if (c1_br >= 14u) continue;
        int j_e = -1;
        uint32_t el = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, p + 1u, &j_e);
        if (el >= nw || pred_count[el] != 1u || el + 4u > nw) continue;
        if (is_label[el + 1u] || is_label[el + 2u] || is_label[el + 3u]) continue;
        if (has_reloc[el] || has_reloc[el + 1u] || has_reloc[el + 2u] || has_reloc[el + 3u]) continue;
        if (!decode_cmp_imm_w(code[el], &is64_2, &cmn2, &r2, &imm2)) continue;
        if (is64_1 != is64_2 || r1 != r2) continue;
        if (!is_bcond(code[el + 1u]) || !is_b(code[el + 3u])) continue;
        uint32_t c2_br = bits(code[el + 1u], 3, 0);
        if (c2_br >= 14u) continue;

        int j_m = -1, j_ej = -1;
        uint32_t mid = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, el + 1u, &j_m);
        uint32_t join_e = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, el + 3u, &j_ej);
        if (join_e != p + 3u || mid >= nw || pred_count[mid] != 1u || mid + 2u > nw) continue;
        if (is_label[mid + 1u] || has_reloc[mid] || has_reloc[mid + 1u] || !is_b(code[mid + 1u])) continue;
        int j_mj = -1;
        uint32_t join_m = jump_target_idx(jumps, *jump_count, targets, target_count, base_pc, nw, mid + 1u, &j_mj);
        if (join_m != p + 3u) continue;
        if (!ranges_disjoint(p, p + 3u, el, el + 4u) ||
            !ranges_disjoint(p, p + 3u, mid, mid + 2u) ||
            !ranges_disjoint(el, el + 4u, mid, mid + 2u)) continue;
        if (killed[el] || killed[mid]) continue;

        bool v1_imm = false, v2_imm = false, has_ext = false, ext_signed = false;
        uint32_t v1_r = 0, v2_r = 0, ext_bits = 0;
        uint64_t v1_val = 0, v2_val = 0;
        if (!match_clamp_arm(code[p + 2u], r1, &v1_imm, &v1_r, &v1_val)) continue;
        if (!match_clamp_arm(code[el + 2u], r1, &v2_imm, &v2_r, &v2_val)) continue;
        if (!match_clamp_mid_ext(code[mid], r1, &has_ext, &ext_signed, &ext_bits)) continue;
        if (v1_imm || v2_imm) continue; /* only expand when bounds are already in regs */
        if (v1_r == r1 || v2_r == r1) continue;
        if (!find_unique_movz_const(&movz, code, base_pc, nw, targets, target_count,
                                    jumps, *jump_count, v1_r, p, dynamic_sp, &v1_val, scratch))
            continue;
        if (!find_unique_movz_const(&movz, code, base_pc, nw, targets, target_count,
                                    jumps, *jump_count, v2_r, p, dynamic_sp, &v2_val, scratch))
            continue;
        uint32_t c1_sel = c1_br ^ 1u;
        uint32_t c2_sel = c2_br ^ 1u;
        if (eval_arm_cmp_cond(c2_sel, is64_2, cmn2, v1_val, imm2)) continue;
        if (!const_survives_ext(v1_val, is64_1, has_ext, ext_signed, ext_bits)) continue;
        if (!const_survives_ext(v2_val, is64_1, has_ext, ext_signed, ext_bits)) continue;

        uint32_t nout = 0;
        rep_words[p].w[nout++] = code[p];
        rep_words[p].w[nout++] = encode_csel(is64_1, r1, v1_r, r1, c1_sel);
        rep_words[p].w[nout++] = code[el];
        rep_words[p].w[nout++] = encode_csel(is64_1, r1, v2_r, r1, c2_sel);
        if (has_ext) rep_words[p].w[nout++] = code[mid];
        rep_len[p] = nout;
        extra[p] = nout - 3u;
        total_extra += (nout - 3u);
        for (uint32_t k = 0; k < 4u; ++k) killed[el + k] = 1u;
        for (uint32_t k = 0; k < 2u; ++k) killed[mid + k] = 1u;
        movz.scanned = false;
        jumps[j_e].label = UINT32_MAX;
        jumps[j_m].label = UINT32_MAX;
        jumps[j_ej].label = UINT32_MAX;
        jumps[j_mj].label = UINT32_MAX;
        any_exp = true;
        p += 2u;
    }

    if (!any_exp) return true;

    /* Compact removed jump entries before remapping. */
    {
        uint32_t out = 0;
        for (uint32_t i = 0; i < *jump_count; ++i) {
            if (jumps[i].label != UINT32_MAX) jumps[out++] = jumps[i];
        }
        *jump_count = out;
    }

    uint32_t new_nw = nw + total_extra;
    uint32_t *old_to_new = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
    uint32_t cur = 0;
    for (uint32_t p = 0; p < nw; ++p) {
        old_to_new[p] = cur;
        if (rep_len[p]) {
            for (uint32_t k = 0; k < rep_len[p]; ++k) new_code[cur++] = rep_words[p].w[k];
            old_to_new[p + 1u] = cur;
            old_to_new[p + 2u] = cur;
            p += 2u;
        } else if (killed[p]) {
            new_code[cur++] = NOP_WORD;
        } else {
            new_code[cur++] = code[p];
        }
    }
    old_to_new[nw] = cur;

    for (uint32_t k = 0; k < total_extra; ++k)
        me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
    sec = me_section(e->em->me, e->em->cg->secs.text);
    if (!sec || !me_ok(e->em->me)) return false;
    *sec_p = sec;
    memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
    *end_pc_p = base_pc + new_nw * 4u;

    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        targets[i].pc = base_pc + old_to_new[(targets[i].pc - base_pc) / 4u] * 4u;
    }
    for (uint32_t i = 0; i < *jump_count; ++i) {
        if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
        jumps[i].at = base_pc + old_to_new[(jumps[i].at - base_pc) / 4u] * 4u;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        sec->rels[r].r_address = (int32_t)(base_pc + old_to_new[(addr - base_pc) / 4u] * 4u);
    }
    *expanded_out = true;
    return true;
}

static void pass_peephole_combine(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                  const bool *is_label, const bool *has_reloc,
                                  const EmLabelTarget *targets, uint32_t target_count,
                                  const EmJumpEntry *jumps, uint32_t jump_count,
                                  bool dynamic_sp) {
    uint32_t i = 0;
    while (i < nw) {
        while (i < nw && (has_reloc[i] || is_any_branch_or_term(code[i]) || is_adr(code[i])))
            i++;
        uint32_t start = i;
        while (i < nw && (i == start || !is_label[i]) && !has_reloc[i] &&
               !is_any_branch_or_term(code[i]) && !is_adr(code[i]))
            i++;
        uint32_t end = i;
        if (end - start >= 2u) {
            /* Compact dead NOPs inside this straight-line run first so newly adjacent
             * pairs (e.g. ldp/stp, mul+add, shift+ALU) combine, then pad tail with NOPs
             * so all label/jump/reloc PCs stay invariant until pass_layout_hot_cold. */
            uint32_t len = end - start;
            uint32_t compact = 0;
            for (uint32_t k = 0; k < len; ++k) {
                uint32_t w = code[start + k];
                if (!is_nop(w)) code[start + compact++] = w;
            }
            size_t new_len = compact >= 2u
                ? em_peephole_combine_buf(code + start, compact, NULL, false, NULL)
                : compact;
            for (size_t k = new_len; k < len; ++k) code[start + k] = NOP_WORD;
        }
    }
    /* Fold `add rd, rn, rm[, lsl #sz]; ...; ldr/str rt, [rd]` into register-offset
     * `[rn, rm[, lsl #sz]]` for both GPR and FP accesses when `rd` is dead after the
     * load/store (covering rt != rd, FP loads, and stores missed by local pairing). */
    for (uint32_t a = 0; a < nw; ++a) {
        if (has_reloc[a]) continue;
        uint32_t wa = code[a];
        if ((wa & 0xff200000u) != 0x8b000000u) continue; /* add xD, xN, xM, lsl #amt */
        uint32_t rd = bits(wa, 4, 0), rn = bits(wa, 9, 5), rm = bits(wa, 20, 16);
        if (rd >= 31u || rn >= 31u || rm >= 31u || rd == rn || rd == rm) continue;
        uint64_t rdm = UINT64_C(1) << rd;
        uint64_t base_m = (UINT64_C(1) << rn) | (UINT64_C(1) << rm);
        for (uint32_t k = a + 1u, seen = 0u; k < nw && seen < 6u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen++;
            if (is_any_branch_or_term(wk) || is_adr(wk)) break;
            uint32_t folded = 0u;
            if (em_peephole_fold_scaled_addr(wa, wk, true, &folded)) {
                bool is_fp = (wk & 0x04000000u) != 0u;
                bool is_load = bits(wk, 23, 22) == 1u;
                uint32_t rt = bits(wk, 4, 0);
                if ((is_load && !is_fp && rt == rd) ||
                    reg_dead_from(code, base_pc, nw, k + 1u, rd, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[k] = folded;
                    code[a] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || ((dk.gpr_read | dk.gpr_write) & rdm) || (dk.gpr_write & base_m))
                break;
        }
    }
}

/* ---- Pass 3: Latency-Aware Post-RA Basic-Block List Scheduler ---- */

/* Each edge costs either one cycle or the producer's result latency.
 * Two masks per instruction encode both the successors and that subset
 * of true dependencies, without a separate latency matrix. */
static bool schedule_window(uint32_t *win, uint32_t n, bool dynamic_sp) {
    if (n < 3u || n > 64u) return false;
    InsnDesc descs[64];
    uint64_t succ[64], raw_succ[64];
    uint32_t indeg[64];
    for (uint32_t i = 0; i < n; ++i) {
        descs[i] = describe_insn(win[i], dynamic_sp);
        if (descs[i].barrier) return false;
        succ[i] = raw_succ[i] = 0;
        indeg[i] = 0;
    }

    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t j = i + 1u; j < n; ++j) {
            bool raw = ((descs[i].gpr_write & descs[j].gpr_read) != 0) ||
                       ((descs[i].fpr_write & descs[j].fpr_read) != 0) ||
                       (descs[i].writes_nzcv && descs[j].reads_nzcv) ||
                       (descs[i].writes_sp && descs[j].reads_sp);
            bool war = ((descs[i].gpr_read & descs[j].gpr_write) != 0) ||
                       ((descs[i].fpr_read & descs[j].fpr_write) != 0) ||
                       (descs[i].reads_nzcv && descs[j].writes_nzcv) ||
                       (descs[i].reads_sp && descs[j].writes_sp);
            bool waw = ((descs[i].gpr_write & descs[j].gpr_write) != 0) ||
                       ((descs[i].fpr_write & descs[j].fpr_write) != 0) ||
                       (descs[i].writes_nzcv && descs[j].writes_nzcv) ||
                       (descs[i].writes_sp && descs[j].writes_sp);
            bool mem = mem_may_alias(&descs[i], &descs[j]);
            bool trap_ord = descs[i].may_trap && (descs[j].may_trap || descs[j].mem_store);
            bool store_trap = descs[i].mem_store && descs[j].may_trap;
            if (raw || war || waw || mem || trap_ord || store_trap) {
                succ[i] |= UINT64_C(1) << j;
                indeg[j]++;
                if (raw) raw_succ[i] |= UINT64_C(1) << j;
            }
        }
    }

    /* Longest latency-weighted critical path to sink. */
    uint32_t crit[64], ready_at[64];
    uint64_t candidates = 0;
    for (int i = (int)n - 1; i >= 0; --i) {
        uint32_t best = descs[i].latency;
        uint64_t mask = succ[i];
        while (mask) {
            uint32_t j = (uint32_t)__builtin_ctzll(mask);
            mask &= mask - 1u;
            uint32_t delay = (raw_succ[i] & (UINT64_C(1) << j)) ? descs[i].latency : 1u;
            uint32_t cand = delay + crit[j];
            if (cand > best) best = cand;
        }
        crit[i] = best;
        ready_at[i] = 0;
        if (!indeg[i]) candidates |= UINT64_C(1) << i;
    }

    bool changed = false;
    uint32_t order[64];

    for (uint32_t step = 0; step < n; ++step) {
        uint32_t best = UINT32_MAX;
        for (uint64_t mask = candidates; mask; mask &= mask - 1u) {
            uint32_t i = (uint32_t)__builtin_ctzll(mask);
            if (best == UINT32_MAX) { best = i; continue; }
            bool bi_ready = ready_at[i] <= step;
            bool bb_ready = ready_at[best] <= step;
            if (bi_ready != bb_ready) { if (bi_ready) best = i; continue; }
            if (ready_at[i] != ready_at[best]) { if (ready_at[i] < ready_at[best]) best = i; continue; }
            if (crit[i] != crit[best]) { if (crit[i] > crit[best]) best = i; continue; }
            if (descs[i].latency != descs[best].latency) { if (descs[i].latency > descs[best].latency) best = i; continue; }
            /* Tie-break by original program order for determinism. */
        }
        if (best == UINT32_MAX) return false;
        order[step] = win[best];
        if (best != step) changed = true;
        candidates &= ~(UINT64_C(1) << best);
        uint64_t mask = succ[best];
        while (mask) {
            uint32_t j = (uint32_t)__builtin_ctzll(mask);
            mask &= mask - 1u;
            uint64_t bit = UINT64_C(1) << j;
            if (!--indeg[j]) candidates |= bit;
            uint32_t r = step + ((raw_succ[best] & bit) ? descs[best].latency : 1u);
            if (r > ready_at[j]) ready_at[j] = r;
        }
    }

    if (changed) memcpy(win, order, sizeof(uint32_t) * n);
    return changed;
}

static void pass_schedule_blocks(uint32_t *code, uint32_t nw,
                                 const bool *is_label, const bool *has_reloc,
                                 bool dynamic_sp) {
    uint32_t start = 0;
    for (uint32_t i = 0; i <= nw; ++i) {
        bool end_here = (i == nw) || is_label[i] || has_reloc[i];
        if (!end_here && !describe_insn(code[i], dynamic_sp).barrier) continue;
        if (i > start) {
            /* Strip nothing; schedule strictly within [start, i). */
            uint32_t pos = start;
            while (pos < i) {
                uint32_t chunk = i - pos;
                if (chunk > 64u) chunk = 64u;
                schedule_window(code + pos, chunk, dynamic_sp);
                pos += chunk;
            }
        }
        start = i + 1u;
    }
}

/* ---- Pass 4: Hot/Cold Block Placement & 16B Loop-Header Alignment ---- */

typedef struct LayoutBlock {
    uint32_t start_w;      /* inclusive word offset relative to base_pc */
    uint32_t end_w;        /* exclusive word offset relative to base_pc */
    int32_t fall_succ;     /* block index of natural fallthrough, or -1 */
    int32_t br_succ;       /* block index of unconditional/cond jump, or -1 */
    int32_t cond_succ;     /* block index of cond branch target, or -1 */
    bool is_cold;          /* ends in brk or only traps */
    bool is_loop_header;   /* target of a backward edge */
    bool has_jt;           /* contains an adr; add; br jump table */
    uint16_t first_pred;  /* zero ends the predecessor list */
    bool must_follow_prev; /* previous block has an inline skip landing at this block's entry */
    bool placed;
} LayoutBlock;

/* Layout handles at most 16384 words and 1024 blocks. */
typedef struct LayoutWord {
    uint16_t block, keep_end;
} LayoutWord;

typedef struct LayoutPred {
    uint16_t block, next;
} LayoutPred;

static int32_t layout_target(const LayoutWord *words, uint32_t base_pc, uint32_t nw,
                             const EmLabelTarget *targets, uint32_t target_count,
                             const EmJumpEntry *jumps, uint32_t jump) {
    if (!jump) return -1;
    uint32_t l = jumps[jump - 1u].label;
    if (l >= target_count || !targets[l].placed) return -1;
    uint32_t off = targets[l].pc - base_pc;
    return off < nw * 4u ? words[off / 4u].block : -1;
}

static bool pass_layout_hot_cold(EmFn *e, MeSec *sec, uint32_t base_pc, uint32_t end_pc,
                                 EmLabelTarget *targets, uint32_t target_count,
                                 EmJumpEntry *jumps, uint32_t *jump_count,
                                 bool *inverted_out) {
    if (inverted_out) *inverted_out = false;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 4u || nw > 16384u) return true;
    /* Guard: never reorder if any relocation in [base_pc, end_pc) is non-standard or cannot move cleanly. */
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        if (sec->rels[r].r_length != 2 || (addr & 3u) != 0u) return true;
        /* Only move relocations if they are pcrel branch26 or page/pageoff (all PC-independent). */
        uint32_t rt = sec->rels[r].r_type;
        if (rt != ARM64_RELOC_BRANCH26 && rt != ARM64_RELOC_PAGE21 &&
            rt != ARM64_RELOC_PAGEOFF12 && rt != ARM64_RELOC_GOT_LOAD_PAGE21 &&
            rt != ARM64_RELOC_GOT_LOAD_PAGEOFF12)
            return true;
    }

    Arena *scratch = e->cx->scratch;
    /* Mark distinct block starts, then number them in source order.
     * Every placed target inside the function is a block start. */
    LayoutWord *layout = ONE_NEW_N(scratch, LayoutWord, nw);
    layout[0].block = 1;
    uint32_t nblks = 1;
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed) continue;
        uint32_t off = targets[i].pc - base_pc;
        if (off >= nw * 4u) continue;
        if (off & 3u) return true;
        if (!layout[off / 4u].block) {
            layout[off / 4u].block = 1;
            ++nblks;
        }
    }
    if (nblks < 2u || nblks > 1024u) return true;
    const uint32_t *code = (const uint32_t *)(sec->data + base_pc);
    LayoutBlock *blks = ONE_NEW_N(scratch, LayoutBlock, nblks);
    uint32_t next_block = 0;
    for (uint32_t p = 0; p < nw; ++p) {
        if (layout[p].block) {
            if (next_block) blks[next_block - 1u].end_w = p;
            blks[next_block++] = (LayoutBlock){
                .start_w = p, .fall_succ = -1, .br_succ = -1, .cond_succ = -1,
            };
        }
        layout[p].block = (uint16_t)(next_block - 1u);
    }
    blks[nblks - 1u].end_w = nw;
    uint32_t *jump_at = ONE_NEW_N(scratch, uint32_t, nw);
    index_jumps(jump_at, base_pc, nw, jumps, *jump_count);
    for (uint32_t b = 0; b < nblks; ++b) {
        /* Skip layout if any block contains an `adr` whose offset leaves the block
         * or an unregistered conditional branch whose target leaves the block
         * (e.g. a relaxed `tbz/tbnz/cbz/cbnz/b.cond .+8; b L_true` skip). */
        for (uint32_t p = blks[b].start_w; p < blks[b].end_w; ++p) {
            if (is_adr(code[p])) {
                int64_t off = adr_offset(code[p]);
                if (off != 12 || p + 3u > blks[b].end_w || !is_br(code[p + 2u]))
                    return true;
                blks[b].has_jt = true;
            } else if (is_cond_branch(code[p]) && !jump_at[p]) {
                return true;
            }
        }
        /* Analyze last non-NOP instruction for terminators. */
        if (blks[b].end_w > blks[b].start_w) {
            uint32_t last_idx = blks[b].end_w - 1u;
            while (last_idx > blks[b].start_w && is_nop(code[last_idx])) last_idx--;
            uint32_t lw = code[last_idx];
            if (is_brk(lw)) {
                blks[b].is_cold = true;
            } else if (is_b(lw)) {
                blks[b].br_succ = layout_target(layout, base_pc, nw, targets, target_count,
                                                jumps, jump_at[last_idx]);
                /* Also record a preceding conditional branch (`b.cond L_cont; b L_exit`)
                 * so natural-loop layout sees short-circuit continuation edges. */
                if (last_idx > blks[b].start_w) {
                    uint32_t prev_idx = last_idx - 1u;
                    while (prev_idx > blks[b].start_w && is_nop(code[prev_idx])) prev_idx--;
                    if (is_cond_branch(code[prev_idx]))
                        blks[b].cond_succ = layout_target(layout, base_pc, nw, targets, target_count,
                                                          jumps, jump_at[prev_idx]);
                }
            } else if (is_cond_branch(lw)) {
                if (b + 1u < nblks) blks[b].fall_succ = (int32_t)(b + 1u);
                blks[b].cond_succ = layout_target(layout, base_pc, nw, targets, target_count,
                                                  jumps, jump_at[last_idx]);
            } else if (!is_ret(lw) && !is_br(lw) && b + 1u < nblks) {
                blks[b].fall_succ = (int32_t)(b + 1u);
            }
        }
    }

    bool has_cold = false, has_loop = false;
    for (uint32_t b = 0; b < nblks; ++b) {
        if (blks[b].is_cold) has_cold = true;
        /* Mark loop headers (targets of backward edges). */
        if (blks[b].br_succ >= 0 && (uint32_t)blks[b].br_succ <= b) {
            blks[blks[b].br_succ].is_loop_header = true;
            has_loop = true;
        }
        if (blks[b].cond_succ >= 0 && (uint32_t)blks[b].cond_succ <= b) {
            blks[blks[b].cond_succ].is_loop_header = true;
            has_loop = true;
        }
    }
    /* Include all jumps in blocks containing a jump table. */
    for (uint32_t j = 0; j < *jump_count; ++j) {
        uint32_t off = jumps[j].at - base_pc;
        if (off >= nw * 4u) continue;
        uint32_t b = layout[off / 4u].block;
        if (!blks[b].has_jt) continue;
        int32_t tb = layout_target(layout, base_pc, nw, targets, target_count, jumps, j + 1u);
        if (tb >= 0 && (uint32_t)tb <= b) {
            blks[tb].is_loop_header = true;
            has_loop = true;
        }
    }

    /* Record spans that cannot shrink, including skips into the next block. */
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (jump_at[p] || (!is_cond_branch(w) && !is_b(w))) continue;
        uint32_t dw = inline_branch_target(w, p);
        if (dw > nw) return true;
        uint32_t sb = layout[p].block;
        uint32_t db = dw == nw ? nblks : layout[dw].block;
        if (sb != db) {
            if (dw == blks[sb].end_w && sb + 1u < nblks && db == sb + 1) {
                blks[sb].fall_succ = sb + 1;
                blks[sb + 1].must_follow_prev = true;
            } else {
                return true; /* inline branch crosses an unrelated block boundary */
            }
        }
        uint32_t lo = p < dw ? p : dw;
        uint32_t hi = p < dw ? dw : p;
        if (layout[lo].keep_end < hi) layout[lo].keep_end = (uint16_t)hi;
    }

    /* Only reorder/compact/align when there is a real benefit (cold block, loop header, or dead NOPs). */
    bool has_nop = false;
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_nop(code[p])) { has_nop = true; break; }
    }
    if (!has_cold && !has_loop && !has_nop) return true;
    /* Skip 16B loop-header NOP padding: saves ~4.5 KiB in -O __text and ~2.9 KiB in -Osize
     * with neutral runtime cost across the benchmarks. */
    bool allow_align = false;

    /* Build natural-loop membership so in-loop blocks stay contiguous (short-circuit `&&` loops
     * otherwise kick their hot continuation blocks after the exit block). */
    uint32_t *loop_hdr = ONE_NEW_N(scratch, uint32_t, nblks);
    uint32_t *loop_size = ONE_NEW_N(scratch, uint32_t, nblks);
    for (uint32_t b = 0; b < nblks; ++b) {
        loop_hdr[b] = UINT32_MAX;
        loop_size[b] = UINT32_MAX;
    }
    /* Walk only actual predecessors. Keep discovered members in the
     * queue for the size update, with the header first and never expanded. */
    LayoutPred *preds = NULL;
    if (has_loop) {
        preds = ONE_NEW_N(scratch, LayoutPred, 3u * nblks + 1u);
        uint16_t count = 0;
        for (uint32_t b = 0; b < nblks; ++b) {
            int32_t succ[] = {blks[b].fall_succ, blks[b].br_succ, blks[b].cond_succ};
            for (uint32_t i = 0; i < 3u; ++i) {
                if (succ[i] < 0) continue;
                LayoutBlock *to = &blks[succ[i]];
                preds[++count] = (LayoutPred){(uint16_t)b, to->first_pred};
                to->first_pred = count;
            }
        }
        uint16_t *members = ONE_NEW_N(scratch, uint16_t, nblks);
        bool *seen = ONE_NEW_N(scratch, bool, nblks);
        for (uint32_t b = 0; b < nblks; ++b) {
            int32_t backs[] = {blks[b].br_succ, blks[b].cond_succ};
            for (uint32_t i = 0; i < 2u; ++i) {
                uint32_t h = (uint32_t)backs[i];
                if (h > b) continue;
                uint32_t n = 0;
                members[n++] = (uint16_t)h;
                if (b != h) members[n++] = (uint16_t)b;
                seen[h] = seen[b] = true;
                for (uint32_t q = 1; q < n; ++q) {
                    for (uint16_t k = blks[members[q]].first_pred; k; k = preds[k].next) {
                        uint16_t p = preds[k].block;
                        if (seen[p]) continue;
                        seen[p] = true;
                        members[n++] = p;
                    }
                }
                for (uint32_t q = 0; q < n; ++q) {
                    uint16_t p = members[q];
                    seen[p] = false;
                    if (n < loop_size[p]) {
                        loop_size[p] = n;
                        loop_hdr[p] = h;
                    }
                }
            }
        }
    }

    /* Mark blocks that are entered by fallthrough or an inline skip so they are never placed
     * detached from their predecessor (which would otherwise force a full layout fallback). */
    bool *has_fall_pred = ONE_NEW_N(scratch, bool, nblks);
    for (uint32_t b = 0; b < nblks; ++b) {
        if (blks[b].fall_succ >= 0) has_fall_pred[blks[b].fall_succ] = true;
        if (blks[b].must_follow_prev) has_fall_pred[b] = true;
    }

    /* Build hot-first ordering: keep block 0 first; keep natural loops contiguous by preferring
     * in-loop successors over out-of-loop exits; keep fallthrough chains atomic; push cold blocks last. */
    uint32_t *order = ONE_NEW_N(scratch, uint32_t, nblks);
    uint32_t out_n = 0;
    int32_t cur = 0;
    while (out_n < nblks) {
        if (cur < 0 || blks[cur].placed) {
            cur = -1;
            /* Prefer loop-header chain heads first so each natural loop chains contiguously. */
            for (uint32_t b = 0; b < nblks; ++b) {
                if (!blks[b].placed && !blks[b].is_cold && !has_fall_pred[b] &&
                    (loop_hdr[b] == UINT32_MAX || loop_hdr[b] == b)) {
                    cur = (int32_t)b;
                    break;
                }
            }
            if (cur < 0) {
                for (uint32_t b = 0; b < nblks; ++b) {
                    if (!blks[b].placed && !blks[b].is_cold && !has_fall_pred[b]) {
                        cur = (int32_t)b;
                        break;
                    }
                }
            }
            if (cur < 0) {
                for (uint32_t b = 0; b < nblks; ++b) {
                    if (!blks[b].placed && !has_fall_pred[b]) {
                        cur = (int32_t)b;
                        break;
                    }
                }
            }
            if (cur < 0) {
                for (uint32_t b = 0; b < nblks; ++b) {
                    if (!blks[b].placed) order[out_n++] = b;
                }
                break;
            }
        }
        order[out_n++] = (uint32_t)cur;
        blks[cur].placed = true;
        int32_t next = -1;
        /* Keep inline skip fallthrough pairs glued together so reordering is preserved. */
        if (cur + 1 < (int32_t)nblks && blks[cur + 1].must_follow_prev && !blks[cur + 1].placed) {
            cur = cur + 1;
            continue;
        }
        /* CRITICAL: a block with a real fallthrough edge MUST stay immediately followed by its
         * `fall_succ` (we do not synthesize trampoline `b` instructions here). */
        if (blks[cur].fall_succ >= 0 && !blks[blks[cur].fall_succ].placed) {
            cur = blks[cur].fall_succ;
            continue;
        }
        int32_t cands[3] = {blks[cur].fall_succ, blks[cur].br_succ, blks[cur].cond_succ};
        /* First pass: prefer unplaced non-cold chain-head successor inside the same (or tighter) loop. */
        if (loop_hdr[cur] != UINT32_MAX) {
            for (int ci = 0; ci < 3; ++ci) {
                int32_t s = cands[ci];
                if (s < 0 || blks[s].placed || blks[s].is_cold || has_fall_pred[s]) continue;
                if (loop_hdr[s] == loop_hdr[cur] || loop_size[s] < loop_size[cur]) {
                    if (next < 0) next = s;
                    else if (loop_size[s] < loop_size[next]) next = s;
                    else if (loop_size[s] == loop_size[next] && ci == 2) next = s;
                }
            }
        }
        /* If exiting/stalling inside a loop, prefer an unplaced chain head of that same loop
         * that has no unplaced in-loop predecessor (so join/latch blocks follow their sources). */
        if (next < 0 && loop_hdr[cur] != UINT32_MAX) {
            for (uint32_t b = 0; b < nblks; ++b) {
                if (blks[b].placed || blks[b].is_cold || has_fall_pred[b] ||
                    loop_hdr[b] != loop_hdr[cur])
                    continue;
                bool has_unplaced_pred = false;
                for (uint16_t k = blks[b].first_pred; k; k = preds[k].next) {
                    uint16_t p = preds[k].block;
                    if (blks[p].placed || blks[p].is_cold || loop_hdr[p] != loop_hdr[cur] || p == b)
                        continue;
                    has_unplaced_pred = true;
                    break;
                }
                if (!has_unplaced_pred) {
                    next = (int32_t)b;
                    break;
                }
            }
            if (next < 0) {
                for (uint32_t b = 0; b < nblks; ++b) {
                    if (!blks[b].placed && !blks[b].is_cold && !has_fall_pred[b] &&
                        loop_hdr[b] == loop_hdr[cur]) {
                        next = (int32_t)b;
                        break;
                    }
                }
            }
        }
        if (next < 0) {
            for (int ci = 0; ci < 3; ++ci) {
                int32_t s = cands[ci];
                if (s >= 0 && !blks[s].placed && !blks[s].is_cold && !has_fall_pred[s]) {
                    next = s;
                    break;
                }
            }
        }
        cur = next;
    }

    /* Fall back to original block order if reordering would break any fallthrough or inline skip edge. */
    for (uint32_t i = 0; i < nblks; ++i) {
        uint32_t b = order[i];
        if (blks[b].must_follow_prev && (i == 0u || order[i - 1u] + 1u != b)) {
            for (uint32_t k = 0; k < nblks; ++k) order[k] = k;
            break;
        }
        if (blks[b].fall_succ >= 0 && (i + 1u >= nblks || (int32_t)order[i + 1u] != blks[b].fall_succ)) {
            for (uint32_t k = 0; k < nblks; ++k) order[k] = k;
            break;
        }
    }

    /* Check whether block order changed. */
    bool order_changed = false;
    for (uint32_t i = 0; i < nblks; ++i) {
        if (order[i] != i) { order_changed = true; break; }
    }

    /* Mark NOPs safe to compact out (never touch NOP inside a jump-table block or inline-branch span). */
    bool *drop = ONE_NEW_N(scratch, bool, nw);
    uint32_t keep_end = 0;
    for (uint32_t p = 0; p < nw; ++p) {
        if (layout[p].keep_end > keep_end) keep_end = layout[p].keep_end;
        if (p >= keep_end && is_nop(code[p]) && !blks[layout[p].block].has_jt) drop[p] = true;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr >= base_pc && addr < end_pc) drop[(addr - base_pc) / 4u] = false;
    }
    /* Keep the final word if every word in the function would be dropped (so targets remain < len). */
    bool any_kept = false;
    for (uint32_t p = 0; p < nw; ++p) {
        if (!drop[p]) { any_kept = true; break; }
    }
    if (!any_kept) drop[nw - 1u] = false;
    /* Compute new word offsets (compacting NOPs + optional 16B alignment NOPs before hot loop headers). */
    uint32_t max_new_nw = nw + nblks * 3u;
    uint32_t *new_blk_start = ONE_NEW_N(scratch, uint32_t, nblks);
    uint32_t *new_blk_len = ONE_NEW_N(scratch, uint32_t, nblks);
    uint32_t *old_to_new_w = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t cursor = 0;
    for (uint32_t idx = 0; idx < nblks; ++idx) {
        uint32_t b = order[idx];
        uint32_t kept = 0;
        for (uint32_t p = blks[b].start_w; p < blks[b].end_w; ++p) {
            if (!drop[p]) kept++;
        }
        /* Only add alignment NOPs for non-empty loop headers preceded by an unconditional terminator
         * that does NOT invert into a fallthrough to this block (`cond_br this_b; b exit`). */
        if (allow_align && kept > 0u && blks[b].is_loop_header && !blks[b].is_cold && idx > 0u) {
            uint32_t prev_b = order[idx - 1u];
            if (blks[prev_b].fall_succ < 0 && !blks[b].must_follow_prev &&
                blks[prev_b].cond_succ != (int32_t)b) {
                uint32_t abs_pc = base_pc + cursor * 4u;
                uint32_t pad = ((16u - (abs_pc & 15u)) & 15u) / 4u;
                if (cursor + pad <= max_new_nw) cursor += pad;
            }
        }
        new_blk_start[b] = cursor;
        uint32_t local = 0;
        for (uint32_t p = blks[b].start_w; p < blks[b].end_w; ++p) {
            old_to_new_w[p] = cursor + local;
            if (!drop[p]) local++;
        }
        new_blk_len[b] = local;
        cursor += local;
    }
    old_to_new_w[nw] = cursor;

    if (!order_changed && !has_nop && cursor == nw) return true;

    /* Verify all updated placed label PCs stay in range before mutating state or section length. */
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed) continue;
        if (targets[i].pc < base_pc || targets[i].pc >= end_pc) continue;
        uint32_t old_w = (targets[i].pc - base_pc) / 4u;
        if (cursor > 0u && old_to_new_w[old_w] >= cursor) return true;
    }

    /* Adjust text section size cleanly. */
    if (cursor > nw) {
        uint32_t extra_bytes = (cursor - nw) * 4u;
        for (uint32_t k = 0; k < extra_bytes; k += 4u)
            me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
        sec = me_section(e->em->me, e->em->cg->secs.text);
        if (!sec || !me_ok(e->em->me)) return false;
    }

    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, cursor ? cursor : 1u);
    for (uint32_t k = 0; k < cursor; ++k) new_code[k] = NOP_WORD;
    const uint32_t *old_code = (const uint32_t *)(sec->data + base_pc);
    for (uint32_t idx = 0; idx < nblks; ++idx) {
        uint32_t b = order[idx];
        uint32_t dst = new_blk_start[b];
        for (uint32_t p = blks[b].start_w; p < blks[b].end_w; ++p) {
            if (!drop[p]) new_code[dst++] = old_code[p];
        }
    }

    /* Update placed labels, jumps, and relocations inside [base_pc, end_pc). */
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed) continue;
        if (targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        uint32_t old_w = (targets[i].pc - base_pc) / 4u;
        targets[i].pc = base_pc + old_to_new_w[old_w] * 4u;
    }
    for (uint32_t i = 0; i < *jump_count; ++i) {
        if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
        uint32_t old_w = (jumps[i].at - base_pc) / 4u;
        jumps[i].at = base_pc + old_to_new_w[old_w] * 4u;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        uint32_t old_w = (addr - base_pc) / 4u;
        sec->rels[r].r_address = (int32_t)(base_pc + old_to_new_w[old_w] * 4u);
    }

    if (cursor) memcpy(sec->data + base_pc, new_code, cursor * 4u);
    if (cursor < nw) sec->len = base_pc + cursor * 4u;

    /* Jump sites have moved, but remain fixed through the two folds below. */
    if (cursor > nw) jump_at = ONE_NEW_N(scratch, uint32_t, cursor);
    else memset(jump_at, 0, sizeof(uint32_t) * cursor);
    index_jumps(jump_at, base_pc, cursor, jumps, *jump_count);

    /* Invert `cond_br T; b F` when `T` is now the immediately following block -> `inv_cond_br F; nop`. */
    for (uint32_t idx = 0; idx + 1u < nblks; ++idx) {
        uint32_t b = order[idx];
        if (blks[b].has_jt) continue;
        uint32_t next_b = order[idx + 1u];
        uint32_t b_start = new_blk_start[b];
        uint32_t b_end = b_start + new_blk_len[b];
        if (b_end != new_blk_start[next_b] || b_end - b_start < 2u) continue;
        uint32_t *words = (uint32_t *)(sec->data + base_pc);
        uint32_t br_w = b_end - 1u;
        uint32_t cb_w = b_end - 2u;
        if (!is_b(words[br_w]) || !is_cond_branch(words[cb_w])) continue;
        if (!jump_at[cb_w] || !jump_at[br_w]) continue;
        uint32_t j_cb = jump_at[cb_w] - 1u, j_br = jump_at[br_w] - 1u;
        uint32_t l_t = jumps[j_cb].label, l_f = jumps[j_br].label;
        if (l_t >= target_count || !targets[l_t].placed ||
            l_f >= target_count || !targets[l_f].placed)
            continue;
        if (targets[l_t].pc != base_pc + new_blk_start[next_b] * 4u) continue;
        uint32_t wcb = words[cb_w];
        uint32_t inv_cb = 0u;
        if (is_bcond(wcb)) inv_cb = wcb ^ 1u;
        else if (is_cb(wcb)) inv_cb = wcb ^ 0x01000000u;
        else if (is_tb(wcb)) inv_cb = wcb ^ 0x01000000u;
        else continue;
        /* Ensure `F` is in branch range for `cbz/cbnz` (1MB) or `tbz/tbnz` (32KB). */
        int64_t dist = (int64_t)targets[l_f].pc - (int64_t)(base_pc + cb_w * 4u);
        if (is_tb(wcb) && (dist < -32000 || dist > 32000)) continue;
        if ((is_cb(wcb) || is_bcond(wcb)) && (dist < -900000 || dist > 900000)) continue;
        words[cb_w] = inv_cb;
        words[br_w] = NOP_WORD;
        jumps[j_cb].label = l_f;
        jumps[j_br].label = UINT32_MAX;
        if (inverted_out) *inverted_out = true;
    }
    /* Eliminate redundant fallthrough `b` when a block now falls straight into its target! */
    for (uint32_t idx = 0; idx + 1u < nblks; ++idx) {
        uint32_t b = order[idx];
        if (blks[b].has_jt) continue;
        uint32_t next_b = order[idx + 1u];
        uint32_t b_end = new_blk_start[b] + new_blk_len[b];
        if (b_end == new_blk_start[next_b] && b_end > new_blk_start[b]) {
            uint32_t last_w = b_end - 1u;
            uint32_t *words = (uint32_t *)(sec->data + base_pc);
            if (is_b(words[last_w]) && jump_at[last_w]) {
                uint32_t prev_w = last_w;
                while (prev_w > new_blk_start[b] && is_nop(words[prev_w - 1u])) prev_w--;
                bool skip_guard = (prev_w > new_blk_start[b] &&
                                   is_cond_branch(words[prev_w - 1u]) && !jump_at[prev_w - 1u]);
                uint32_t ji = jump_at[last_w] - 1u;
                if (!skip_guard && jumps[ji].label < target_count && targets[jumps[ji].label].placed &&
                    targets[jumps[ji].label].pc == base_pc + new_blk_start[next_b] * 4u) {
                    words[last_w] = NOP_WORD;
                    jumps[ji].label = UINT32_MAX;
                }
            }
        }
    }
    uint32_t out = 0;
    for (uint32_t i = 0; i < *jump_count; ++i) {
        if (jumps[i].label != UINT32_MAX) jumps[out++] = jumps[i];
    }
    *jump_count = out;
    return true;
}

/* Thread jumps (including jump-table entries) directly through pure `b L2` trampolines. */
static void pass_thread_jumps(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                              const bool *has_reloc,
                              const EmLabelTarget *targets, uint32_t target_count,
                              EmJumpEntry *jumps, uint32_t jump_count) {
    for (uint32_t j = 0; j < jump_count; ++j) {
        uint32_t orig = jumps[j].label;
        if (orig >= target_count || !targets[orig].placed) continue;
        int64_t src_off = (int64_t)jumps[j].at - (int64_t)base_pc;
        uint32_t sw = (src_off >= 0 && (src_off & 3) == 0 && (uint32_t)src_off / 4u < nw)
                          ? code[(uint32_t)src_off / 4u]
                          : 0u;
        uint32_t cur = orig;
        for (uint32_t hop = 0; hop < 8u; ++hop) {
            uint32_t pc = targets[cur].pc;
            if (pc < base_pc || pc >= base_pc + nw * 4u || ((pc - base_pc) & 3u)) break;
            uint32_t w_idx = (pc - base_pc) / 4u;
            while (w_idx < nw && is_nop(code[w_idx])) w_idx++;
            if (w_idx >= nw || has_reloc[w_idx]) break;
            uint32_t tw = code[w_idx];
            uint32_t next = UINT32_MAX;
            if (is_b(tw)) {
                int ji = find_jump_at(jumps, jump_count, base_pc + w_idx * 4u);
                if (ji >= 0) next = jumps[ji].label;
            } else if (jumps[j].kind == EM_JUMP_TB && is_tb(sw) && is_tb(tw)) {
                uint32_t sbit = (bits(sw, 31, 31) << 5) | bits(sw, 23, 19);
                uint32_t tbit = (bits(tw, 31, 31) << 5) | bits(tw, 23, 19);
                if (bits(sw, 4, 0) == bits(tw, 4, 0) && sbit == tbit) {
                    if (bits(sw, 24, 24) == bits(tw, 24, 24)) {
                        int ji = find_jump_at(jumps, jump_count, base_pc + w_idx * 4u);
                        if (ji >= 0) next = jumps[ji].label;
                    } else {
                        uint32_t fall = w_idx + 1u;
                        while (fall < nw && is_nop(code[fall])) fall++;
                        if (fall < nw && !has_reloc[fall] && is_b(code[fall])) {
                            int jf = find_jump_at(jumps, jump_count, base_pc + fall * 4u);
                            if (jf >= 0) next = jumps[jf].label;
                        }
                    }
                }
            } else if (jumps[j].kind == EM_JUMP_CB && is_cb(sw) && is_cb(tw)) {
                if (bits(sw, 31, 31) == bits(tw, 31, 31) && bits(sw, 4, 0) == bits(tw, 4, 0)) {
                    if (bits(sw, 24, 24) == bits(tw, 24, 24)) {
                        int ji = find_jump_at(jumps, jump_count, base_pc + w_idx * 4u);
                        if (ji >= 0) next = jumps[ji].label;
                    } else {
                        uint32_t fall = w_idx + 1u;
                        while (fall < nw && is_nop(code[fall])) fall++;
                        if (fall < nw && !has_reloc[fall] && is_b(code[fall])) {
                            int jf = find_jump_at(jumps, jump_count, base_pc + fall * 4u);
                            if (jf >= 0) next = jumps[jf].label;
                        }
                    }
                }
            }
            if (next == UINT32_MAX || next >= target_count || !targets[next].placed ||
                next == cur || next == orig)
                break;
            cur = next;
        }
        if (cur == orig) continue;
        int64_t dist = (int64_t)targets[cur].pc - (int64_t)jumps[j].at;
        if (jumps[j].kind == EM_JUMP_TB && (dist < -30000 || dist > 30000)) continue;
        if ((jumps[j].kind == EM_JUMP_BCOND || jumps[j].kind == EM_JUMP_CB) &&
            (dist < -1000000 || dist > 1000000)) continue;
        jumps[j].label = cur;
    }
}

/* ---- Pass 0: Immutable frame-slot constant rematerialization ---- */

static inline uint32_t encode_movz(bool is64, uint32_t rd, uint32_t hw, uint32_t imm16) {
    return (is64 ? 0xd2800000u : 0x52800000u) | ((hw & 3u) << 21) | ((imm16 & 0xffffu) << 5) | (rd & 31u);
}

static inline uint32_t encode_movk(bool is64, uint32_t rd, uint32_t hw, uint32_t imm16) {
    return (is64 ? 0xf2800000u : 0x72800000u) | ((hw & 3u) << 21) | ((imm16 & 0xffffu) << 5) | (rd & 31u);
}

/* Count non-zero (and non-0xffff) 16-bit chunks in val and encode in 1 word via
 * movz / movn / orr #log_imm, or 2 words via movz/movn + movk. */
static uint32_t const_chunk_count(uint64_t val, uint32_t out_w[2], bool is64, uint32_t rd) {
    uint32_t hws[4], imms[4], n = 0;
    uint32_t nhws[4], nimms[4], nn = 0;
    uint32_t limit = is64 ? 4u : 2u;
    if (!is64) val &= 0xffffffffULL;
    for (uint32_t h = 0; h < limit; ++h) {
        uint32_t chunk = (uint32_t)((val >> (h * 16u)) & 0xffffu);
        if (chunk) { hws[n] = h; imms[n] = chunk; n++; }
        if (chunk != 0xffffu) { nhws[nn] = h; nimms[nn] = (~chunk) & 0xffffu; nn++; }
    }
    if (n == 0u) {
        if (out_w) out_w[0] = encode_movz(is64, rd, 0u, 0u);
        return 1u;
    }
    if (n == 1u) {
        if (out_w) out_w[0] = encode_movz(is64, rd, hws[0], imms[0]);
        return 1u;
    }
    if (nn == 0u) {
        if (out_w) out_w[0] = (is64 ? 0x92800000u : 0x12800000u) | rd;
        return 1u;
    }
    if (nn == 1u) {
        if (out_w) out_w[0] = (is64 ? 0x92800000u : 0x12800000u) |
                              (nhws[0] << 21) | (nimms[0] << 5) | rd;
        return 1u;
    }
    uint32_t log_enc = 0u;
    if (em_a64_enc_log_imm(is64, val, &log_enc)) {
        if (out_w) out_w[0] = (is64 ? 0xb20003e0u : 0x320003e0u) | log_enc | rd;
        return 1u;
    }
    if (n == 2u) {
        if (out_w) {
            out_w[0] = encode_movz(is64, rd, hws[0], imms[0]);
            out_w[1] = encode_movk(is64, rd, hws[1], imms[1]);
        }
        return 2u;
    }
    if (nn == 2u) {
        if (out_w) {
            out_w[0] = (is64 ? 0x92800000u : 0x12800000u) |
                       (nhws[0] << 21) | (nimms[0] << 5) | rd;
            out_w[1] = encode_movk(is64, rd, nhws[1], (~nimms[1]) & 0xffffu);
        }
        return 2u;
    }
    return n < nn ? n : nn;
}

static bool slot_is_strictly_home(const EmFn *e, int64_t sp_off, uint32_t sz,
                                  const uint8_t *home_mask, const uint8_t *unsafe_mask,
                                  uint32_t fb) {
    (void)e;
    if (sp_off < 0 || sp_off + (int64_t)sz > (int64_t)fb) return false;
    for (uint32_t k = 0; k < sz; ++k) {
        uint32_t idx = (uint32_t)sp_off + k;
        if (!home_mask[idx] || unsafe_mask[idx]) return false;
    }
    return true;
}

/* Returns true if `add x8, sp, #imm` at `p` feeds strictly a call's indirect result (x8). */
static bool is_clean_sret_sp_add(const uint32_t *code, uint32_t nw, uint32_t p,
                                 const bool *is_lbl, bool dynamic_sp) {
    uint32_t w = code[p];
    if (bits(w, 4, 0) != 8u) return false;
    for (uint32_t k = p + 1u; k < nw && k <= p + 12u; ++k) {
        if (is_lbl && is_lbl[k]) return false;
        uint32_t wk = code[k];
        if (is_nop(wk)) continue;
        if (is_bl(wk) || (wk & 0xfffffc1fu) == 0xd63f0000u) return true;
        InsnDesc dk = describe_insn(wk, dynamic_sp);
        if (dk.barrier || (dk.gpr_read & (UINT64_C(1) << 8u)) || (dk.gpr_write & (UINT64_C(1) << 8u)))
            return false;
    }
    return false;
}

/* The pass handles at most 8192 words and a 16 KiB frame. Sizes of
 * candidate scalar loads are powers of two, so they double as mask bits. */
typedef struct RematByte {
    uint16_t last_store, last_other;
    uint8_t load_sizes;
    uint64_t covers;
} RematByte;

typedef struct RematWord {
    uint16_t off, no_expand_end, replacement;
    uint8_t size;
    bool load;
} RematWord;

typedef struct ConstSlotDef {
    uint64_t val;
    uint32_t at, words[2];
    uint8_t length;
    bool entry;
} ConstSlotDef;

/* Process up to 64 stores together, in original order. The same frame-byte
 * index supplies overlapping writes and exact-width load candidates. */
static uint32_t select_remat_loads(RematWord *ins, uint32_t nw, RematByte *bytes,
                                   const ConstSlotDef *defs, uint32_t ndefs,
                                   SchedFlow *flow, uint32_t *work) {
    uint32_t extra = 0;
    for (uint32_t base = 0; base < ndefs; base += 64u) {
        uint32_t end = base + 64u < ndefs ? base + 64u : ndefs;
        uint64_t sizes[9] = {0}, expands = 0, needs_flow = 0;
        for (uint32_t k = base; k < end; ++k) {
            const RematWord *st = &ins[defs[k].at];
            uint64_t bit = UINT64_C(1) << (k - base);
            sizes[st->size] |= bit;
            if (defs[k].length == 2u) expands |= bit;
            for (uint32_t b = st->off; b < st->off + st->size; ++b)
                bytes[b].covers |= bit;
            if (!defs[k].entry) {
                flow[defs[k].at].defined = bit;
                needs_flow |= bit;
            }
        }
        if (needs_flow) {
            for (uint32_t p = 0; p < nw; ++p) {
                const RematWord *st = &ins[p];
                uint64_t mask = 0;
                if (!st->load) {
                    for (uint32_t b = st->off; b < st->off + st->size; ++b)
                        mask |= bytes[b].covers;
                }
                flow[p].blocked = mask & needs_flow & ~flow[p].defined;
            }
            propagate_blocked(flow, nw, work, needs_flow);
        }

        uint32_t next = base;
        uint64_t entry = 0;
        for (uint32_t p = 0; p < nw; ++p) {
            RematWord *ld = &ins[p];
            if (next < end && defs[next].at == p) {
                if (defs[next].entry) entry |= UINT64_C(1) << (next - base);
                ++next;
            }
            if (!ld->load || ld->replacement) continue;
            /* Unsigned offsets are width-aligned, so equal width and a
             * shared first byte imply the same start and end. */
            uint64_t candidates = bytes[ld->off].covers & sizes[ld->size];
            if (ld->no_expand_end) candidates &= ~expands;
            candidates &= entry | (needs_flow ? needs_flow & ~flow[p].blocked : 0);
            if (!candidates) continue;
            uint32_t k = base + (uint32_t)__builtin_ctzll(candidates);
            ld->replacement = (uint16_t)(k + 1u);
            extra += defs[k].length - 1u;
        }
        for (uint32_t k = base; k < end; ++k) {
            const RematWord *st = &ins[defs[k].at];
            for (uint32_t b = st->off; b < st->off + st->size; ++b)
                bytes[b].covers = 0;
            if (!defs[k].entry) flow[defs[k].at].defined = 0;
        }
    }
    return extra;
}

static bool pass_remat_const_slots(EmFn *e, MeSec **sec_p, uint32_t base_pc, uint32_t *end_pc_p,
                                   EmLabelTarget *targets, uint32_t target_count,
                                   EmJumpEntry *jumps, uint32_t jump_count,
                                   bool dynamic_sp, const FrameSlots *frame, Arena *scratch) {
    if (!frame->has_slots || e->plan->base != 29) return true;
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 2u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);

    uint32_t fb = frame->size;
    bool *is_lbl = ONE_NEW_N(scratch, bool, nw + 1u);
    for (uint32_t i = 0; i < target_count; ++i) {
        if (targets[i].placed && targets[i].pc >= base_pc && targets[i].pc <= end_pc)
            is_lbl[(targets[i].pc - base_pc) / 4u] = true;
    }
    uint32_t *at = ONE_NEW_N(scratch, uint32_t, nw);
    index_jumps(at, base_pc, nw, jumps, jump_count);
    RematWord *ins = ONE_NEW_N(scratch, RematWord, nw);
    RematByte *bytes = ONE_NEW_N(scratch, RematByte, fb);
    enum { MAX_DEFS = 512 };
    ConstSlotDef *defs = ONE_NEW_N(scratch, ConstSlotDef, nw < MAX_DEFS ? nw : MAX_DEFS);
    uint32_t ndefs = 0, seen = 0, entry_end = nw;
    bool has_br_or_adr = false, has_load = false, allow_expand = nw <= 2048u;
    bool reg_valid[32] = {[31] = true};
    uint64_t reg_val[32] = {0};

    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (w != 0x910003bfu && d.writes_sp) return true;
        if (w != 0x910003bfu && ((w & 0xff800000u) == 0x91000000u || (w & 0xff800000u) == 0xd1000000u) &&
            bits(w, 9, 5) == 29u) return true;
        if (entry_end == nw && ((p && is_lbl[p]) || is_b(w) || is_cond_branch(w) ||
                                is_br(w) || is_ret(w) || is_brk(w))) entry_end = p;
        if (is_br(w) || is_adr(w)) has_br_or_adr = true;

        /* Record the union of spans that must keep their byte length.
         * A prefix maximum below avoids rescanning nested branch spans. */
        if (allow_expand && is_adr(w)) {
            if (adr_offset(w) != 12 || p + 3u > nw || !is_br(code[p + 2u])) {
                allow_expand = false;
            } else if (ins[p].no_expand_end < p + 3u) {
                ins[p].no_expand_end = (uint16_t)(p + 3u);
            }
        }
        if (allow_expand && (is_b(w) || is_cond_branch(w)) && !at[p]) {
            uint32_t dest = inline_branch_target(w, p);
            if (dest > nw) {
                allow_expand = false;
            } else {
                uint32_t lo = p < dest ? p : dest, hi = p < dest ? dest : p;
                if (ins[lo].no_expand_end <= hi) ins[lo].no_expand_end = (uint16_t)(hi + 1u);
            }
        }

        if (is_lbl[p] || d.barrier) {
            memset(reg_valid, 0, sizeof(reg_valid));
            reg_valid[31] = true;
        }
        if (d.barrier || is_nop(w) || track_mov_const(w, reg_valid, reg_val)) continue;
        if (d.mem_known && d.mem_base_sp) {
            int64_t end = d.mem_off + d.mem_size;
            uint32_t rt = bits(w, 4, 0);
            if (d.mem_store) {
                bool scalar = (w & 0x3fc00000u) == 0x39000000u;
                if (d.mem_off < fb && end > 0) {
                    uint32_t lo = d.mem_off < 0 ? 0u : (uint32_t)d.mem_off;
                    uint32_t hi = end > fb ? fb : (uint32_t)end;
                    ins[p].off = (uint16_t)lo;
                    ins[p].size = (uint8_t)(hi - lo);
                    for (uint32_t b = lo; b < hi; ++b) {
                        bytes[b].last_store = (uint16_t)p;
                        if (!scalar) bytes[b].last_other = (uint16_t)p;
                    }
                }
                /* Count even out-of-frame constants against the original limit. */
                if (scalar && reg_valid[rt] && seen++ < MAX_DEFS && end <= fb) {
                    uint64_t mask = UINT64_MAX >> (64u - d.mem_size * 8u);
                    defs[ndefs++] = (ConstSlotDef){.at = p, .val = reg_val[rt] & mask};
                }
            } else if (d.mem_load && (w & 0x3fc00000u) == 0x39400000u && rt < 31u && end <= fb) {
                ins[p].off = (uint16_t)d.mem_off;
                ins[p].size = (uint8_t)d.mem_size;
                ins[p].load = true;
                bytes[ins[p].off].load_sizes |= ins[p].size;
                has_load = true;
            }
        }
        for (uint64_t mask = d.gpr_write & 0x7fffffffu; mask; mask &= mask - 1u)
            reg_valid[__builtin_ctzll(mask)] = false;
    }
    if (!ndefs || !has_load) return true;

    uint16_t *escapes = NULL;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) imm = -imm;
        if (imm < 0 || imm >= fb) continue;
        if (is_clean_sret_sp_add(code, nw, p, is_lbl, dynamic_sp)) {
            /* Only the tail of the result home is exposed. Bytes outside
             * a home cannot be candidates for rematerialization. */
            if (frame->slot_end[imm]) expose_bytes(frame, &escapes, (uint32_t)imm, frame->slot_end[imm]);
        } else {
            FrameSpan span = frame->values[imm];
            if (span.hi) expose_bytes(frame, &escapes, span.lo, span.hi);
            else expose_bytes(frame, &escapes, (uint32_t)imm, fb);
        }
    }

    const uint8_t *unsafe_mask = escape_mask(frame, escapes, frame->reserved_or_addr);

    /* Only strict homes can be loaded here. Unknown stores cannot alias
     * those homes. For a known write, the last index per byte tells us
     * whether a later store disqualifies this definition altogether or
     * only rules out the straight-line entry shortcut. */
    uint32_t kept = 0;
    bool needs_flow = false;
    for (uint32_t k = 0; k < ndefs; ++k) {
        ConstSlotDef def = defs[k];
        const RematWord *st = &ins[def.at];
        if (!(bytes[st->off].load_sizes & st->size) ||
            !slot_is_strictly_home(e, st->off, st->size, frame->home, unsafe_mask, fb)) continue;
        bool other = false;
        def.entry = def.at < entry_end;
        for (uint32_t b = st->off; b < st->off + st->size; ++b) {
            if (bytes[b].last_store > def.at) def.entry = false;
            if (bytes[b].last_other > def.at) other = true;
        }
        if (other || (has_br_or_adr && !def.entry)) continue;
        def.length = (uint8_t)const_chunk_count(def.val, def.words, st->size == 8u, 0);
        if (def.length > (allow_expand ? 2u : 1u)) continue;
        if (!def.entry) needs_flow = true;
        defs[kept++] = def;
    }
    if (!kept) return true;
    if (allow_expand) {
        uint16_t end = 0;
        for (uint32_t p = 0; p < nw; ++p) {
            if (ins[p].no_expand_end > end) end = ins[p].no_expand_end;
            ins[p].no_expand_end = p < end ? end : 0;
        }
    }

    SchedFlow *flow = NULL;
    uint32_t *work = NULL;
    if (needs_flow) {
        flow = ONE_NEW_N(scratch, SchedFlow, nw);
        build_sched_flow(flow, code, base_pc, nw, targets, target_count, jumps, at);
        work = at;
    }
    uint32_t total_extra = select_remat_loads(ins, nw, bytes, defs, kept, flow, work);

    /* The low five bits of each materialization encode the destination.
     * Only rewrite in place when the layout stays fixed. */
    if (!total_extra) {
        for (uint32_t p = 0; p < nw; ++p) {
            if (!ins[p].replacement) continue;
            const ConstSlotDef *def = &defs[ins[p].replacement - 1u];
            code[p] = def->words[0] | bits(code[p], 4, 0);
        }
        return true;
    }

    /* Expand section cleanly and remap targets, jumps, and relocations. */
    uint32_t new_nw = nw + total_extra;
    uint32_t *old_to_new = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
    uint32_t cur = 0;
    for (uint32_t p = 0; p < nw; ++p) {
        old_to_new[p] = cur;
        if (!ins[p].replacement) {
            new_code[cur++] = code[p];
            continue;
        }
        const ConstSlotDef *def = &defs[ins[p].replacement - 1u];
        for (uint32_t i = 0; i < def->length; ++i)
            new_code[cur++] = def->words[i] | bits(code[p], 4, 0);
    }
    old_to_new[nw] = cur;

    for (uint32_t k = 0; k < total_extra; ++k)
        me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
    sec = me_section(e->em->me, e->em->cg->secs.text);
    if (!sec || !me_ok(e->em->me)) return false;
    *sec_p = sec;
    memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
    *end_pc_p = base_pc + new_nw * 4u;

    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        targets[i].pc = base_pc + old_to_new[(targets[i].pc - base_pc) / 4u] * 4u;
    }
    for (uint32_t i = 0; i < jump_count; ++i) {
        if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
        jumps[i].at = base_pc + old_to_new[(jumps[i].at - base_pc) / 4u] * 4u;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        sec->rels[r].r_address = (int32_t)(base_pc + old_to_new[(addr - base_pc) / 4u] * 4u);
    }
    return true;
}

/* ---- Pass 1.5: Dead non-escaping EM_HOME_SLOT frame store elimination ---- */

/* Returns true if `add rd, sp, #imm` at `p` is never loaded through or passed to a call
 * (only used as the base of `str` or stored into a known-dead slot). */
static bool scratch_dead_at_target(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                   uint32_t idx, uint32_t rd,
                                   const bool *is_label,
                                   const EmLabelTarget *targets, uint32_t target_count,
                                   const EmJumpEntry *jumps, uint32_t jump_count,
                                   bool dynamic_sp) {
    if (reg_dead_from(code, base_pc, nw, idx, rd, is_label,
                      targets, target_count, jumps, jump_count, dynamic_sp, 0))
        return true;
    /* AAPCS64: x9..x15 are caller-saved scratch registers, clobbered by any bl/blr. */
    if (rd >= 9u && rd <= 15u) {
        uint64_t rmask = UINT64_C(1) << rd;
        for (uint32_t p = idx; p < nw && p < idx + 6u; ++p) {
            uint32_t w = code[p];
            if (is_nop(w)) continue;
            if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) return true;
            InsnDesc d = describe_insn(w, dynamic_sp);
            if (d.gpr_read & rmask) return false;
            if (d.gpr_write & rmask) return true;
            if (d.barrier) return false;
        }
    }
    return false;
}

static bool is_write_only_sp_add(const uint32_t *code, uint32_t base_pc, uint32_t nw, uint32_t p,
                                 const bool *is_label,
                                 const EmLabelTarget *targets, uint32_t target_count,
                                 const EmJumpEntry *jumps, uint32_t jump_count,
                                 bool dynamic_sp,
                                 const uint8_t *read_mask, const uint8_t *home_mask,
                                 const uint8_t *frame_addr_mask, const uint8_t *unsafe_mask,
                                 uint32_t fb) {
    uint32_t rd = bits(code[p], 4, 0);
    if (rd >= 29u || rd == 18u) return false;
    uint64_t rmask = UINT64_C(1) << rd;
    for (uint32_t k = p + 1u; k < nw && k <= p + 32u; ++k) {
        if (is_label && is_label[k]) return false;
        uint32_t wk = code[k];
        if (is_nop(wk)) continue;
        if (is_cond_branch(wk)) {
            uint32_t tidx = nw;
            int ji = find_jump_at(jumps, jump_count, base_pc + k * 4u);
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            }
            if (tidx >= nw) return false;
            return scratch_dead_at_target(code, base_pc, nw, k + 1u, rd, is_label,
                                          targets, target_count, jumps, jump_count, dynamic_sp) &&
                   scratch_dead_at_target(code, base_pc, nw, tidx, rd, is_label,
                                          targets, target_count, jumps, jump_count, dynamic_sp);
        }
        InsnDesc dk = describe_insn(wk, dynamic_sp);
        if (dk.barrier) return false;
        if (dk.gpr_read & rmask) {
            bool is_gpr_uimm = (wk & 0x3f800000u) == 0x39000000u;
            bool is_gpr_stp = (wk & 0x7fc00000u) == 0x29000000u;
            /* Allow `str rd, [sp, #off]` / `stp rd, rd, [sp, #off]` when slot is strictly unread home. */
            if (is_gpr_uimm && dk.mem_store && dk.mem_known && dk.mem_base_sp &&
                bits(wk, 23, 22) == 0u && bits(wk, 4, 0) == rd && bits(wk, 9, 5) == 31u) {
                if (dk.mem_off < 0 || dk.mem_off + (int64_t)dk.mem_size > (int64_t)fb) return false;
                for (uint32_t j = 0; j < dk.mem_size; ++j) {
                    uint32_t idx = (uint32_t)dk.mem_off + j;
                    bool is_home = home_mask[idx] || (frame_addr_mask && frame_addr_mask[idx]);
                    if (!is_home || unsafe_mask[idx] || read_mask[idx])
                        return false;
                }
            } else if (is_gpr_stp && dk.mem_store && dk.mem_known && dk.mem_base_sp &&
                       bits(wk, 4, 0) == rd && bits(wk, 14, 10) == rd && bits(wk, 9, 5) == 31u) {
                if (dk.mem_off < 0 || dk.mem_off + (int64_t)dk.mem_size > (int64_t)fb) return false;
                for (uint32_t j = 0; j < dk.mem_size; ++j) {
                    uint32_t idx = (uint32_t)dk.mem_off + j;
                    bool is_home = home_mask[idx] || (frame_addr_mask && frame_addr_mask[idx]);
                    if (!is_home || unsafe_mask[idx] || read_mask[idx])
                        return false;
                }
            } else if (is_gpr_uimm && dk.mem_store && bits(wk, 23, 22) == 0u &&
                       bits(wk, 9, 5) == rd && bits(wk, 4, 0) != rd) {
                /* `str val, [rd, #off]` writes into the slot; never reads or escapes rd. */
            } else {
                return false;
            }
        }
        if (dk.gpr_write & rmask) return true;
    }
    return false;
}

/* Prove an `add/sub rd, sp, #imm` (rd in x9..x17) is consumed strictly by
 * constant-offset GPR ldr/str/ldp/stp instructions within [0, fb) and never
 * escapes its value. When `record_reads` is true, marks loaded byte ranges
 * into `read_mask`. */
static bool is_local_copy_sp_add(const uint32_t *code, uint32_t base_pc, uint32_t nw, uint32_t p,
                                 const bool *is_label,
                                 const EmLabelTarget *targets, uint32_t target_count,
                                 const EmJumpEntry *jumps, uint32_t jump_count,
                                 bool dynamic_sp, uint8_t *read_mask, uint32_t fb) {
    uint32_t w = code[p];
    uint32_t rd = bits(w, 4, 0);
    if (rd < 9u || rd > 17u) return false;
    int64_t base_imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
    if ((w & 0xff800000u) == 0xd1000000u) base_imm = -base_imm;
    if (base_imm < 0 || base_imm >= (int64_t)fb) return false;
    uint64_t rmask = UINT64_C(1) << rd;
    bool any_mem = false;
    for (uint32_t k = p + 1u; k < nw && k <= p + 32u; ++k) {
        if (is_label && is_label[k]) {
            return any_mem && reg_dead_from(code, base_pc, nw, k, rd, is_label,
                                            targets, target_count, jumps, jump_count,
                                            dynamic_sp, 0);
        }
        uint32_t wk = code[k];
        if (is_nop(wk)) continue;
        if (is_cond_branch(wk) || is_b(wk)) {
            return any_mem && reg_dead_from(code, base_pc, nw, k, rd, is_label,
                                            targets, target_count, jumps, jump_count,
                                            dynamic_sp, 0);
        }
        InsnDesc dk = describe_insn(wk, dynamic_sp);
        if (dk.barrier) {
            return any_mem && reg_dead_from(code, base_pc, nw, k, rd, is_label,
                                            targets, target_count, jumps, jump_count,
                                            dynamic_sp, 0);
        }
        if ((wk & 0x3f800000u) == 0x39000000u && bits(wk, 9, 5) == rd &&
            (dk.mem_load || dk.mem_store)) {
            uint32_t opc = bits(wk, 23, 22);
            if (opc > 1u) return false;
            uint32_t rt = bits(wk, 4, 0);
            if (dk.mem_store && rt == rd) return false;
            uint32_t sz = 1u << bits(wk, 31, 30);
            int64_t off = base_imm + (int64_t)bits(wk, 21, 10) * (int64_t)sz;
            if (off < 0 || off + (int64_t)sz > (int64_t)fb) return false;
            if (dk.mem_load) {
                for (uint32_t b = 0; b < sz; ++b) read_mask[(uint32_t)off + b] = 1u;
            }
            any_mem = true;
            if (dk.mem_load && rt == rd) return true;
            continue;
        }
        if ((wk & 0x7f800000u) == 0x29000000u && bits(wk, 9, 5) == rd &&
            (dk.mem_load || dk.mem_store)) {
            uint32_t rt1 = bits(wk, 4, 0), rt2 = bits(wk, 14, 10);
            if (dk.mem_store && (rt1 == rd || rt2 == rd)) return false;
            uint32_t esz = bits(wk, 31, 31) ? 8u : 4u;
            uint32_t sz = esz * 2u;
            int64_t off = base_imm + (int64_t)((int32_t)(wk << 10) >> 25) * (int64_t)esz;
            if (off < 0 || off + (int64_t)sz > (int64_t)fb) return false;
            if (dk.mem_load) {
                for (uint32_t b = 0; b < sz; ++b) read_mask[(uint32_t)off + b] = 1u;
            }
            any_mem = true;
            if (dk.mem_load && (rt1 == rd || rt2 == rd)) return true;
            continue;
        }
        if (dk.gpr_read & rmask) return false;
        if (dk.gpr_write & rmask) return any_mem;
    }
    return any_mem && reg_dead_from(code, base_pc, nw, p + 33u, rd, is_label,
                                    targets, target_count, jumps, jump_count,
                                    dynamic_sp, 0);
}

static bool is_will_throw_seq(const EmFn *e, const uint32_t *code, uint32_t base_pc,
                              uint32_t nw, uint32_t p, const bool *is_label,
                              const bool *has_reloc) {
    if (p + 3u >= nw) return false;
    if (code[p] != 0xf81f0ff5u || code[p + 3u] != 0xf84107f5u) return false;
    if (is_label && (is_label[p + 1u] || is_label[p + 2u] || is_label[p + 3u])) return false;
    if (has_reloc && (has_reloc[p] || has_reloc[p + 1u] || has_reloc[p + 3u])) return false;
    bool m64 = false;
    uint32_t mrd = 0u, mrn = 0u;
    if (!is_mov_reg(code[p + 1u], &m64, &mrd, &mrn) || !m64 || mrd != 21u || mrn >= 29u)
        return false;
    if (!is_bl(code[p + 2u])) return false;
    const MeSec *sec = g_dead_sec;
    if (!e || !e->em || !e->em->me || !sec) return false;
    const MeBuilder *me = e->em->me;
    uint32_t call_pc = base_pc + (p + 2u) * 4u;
    for (size_t i = 0; i < sec->nrels; ++i) {
        const struct relocation_info *rel = &sec->rels[i];
        if ((uint32_t)rel->r_address != call_pc) continue;
        if (rel->r_type != ARM64_RELOC_BRANCH26 || !rel->r_extern) return false;
        if (rel->r_symbolnum >= me->nsyms) return false;
        const char *name = me->syms[rel->r_symbolnum].name;
        return name && (strcmp(name, "_swift_willThrow") == 0 ||
                        strcmp(name, "swift_willThrow") == 0);
    }
    return false;
}

typedef struct {
    uint32_t entry, taken;
    uint16_t off;
    uint8_t size;
    bool store, stop, unknown, dead_after, back, inline_entry;
} Spill;

typedef struct {
    uint16_t off;
    uint8_t size;
    bool extended;
} FrameCopy;

typedef struct {
    FrameCopy reg[29];
    bool known;
} FrameCopies;

/* Preserve only facts shared by every incoming edge. Start loop headers
 * empty so the result of a first iteration cannot justify a later use. */
static void common_copies(FrameCopies *in, const FrameCopies *from) {
    if (!in->known) {
        *in = *from;
        return;
    }
    for (unsigned r = 0; r < 29; ++r) {
        FrameCopy *a = in->reg + r;
        const FrameCopy *b = from->reg + r;
        if (a->off != b->off || a->size != b->size) a->size = 0;
        a->extended &= b->extended;
    }
}

static uint32_t forwarded_load(const FrameCopies *state, uint32_t rt, uint32_t off, uint32_t size) {
    for (unsigned j = 0; j <= 29; ++j) {
        unsigned r = j == 0 ? rt : j - 1;
        if (r == 18) continue;
        const FrameCopy *c = state->reg + r;
        if (c->size != size || c->off != off) continue;
        if (r == rt && (size == 8 || c->extended)) return NOP_WORD;
        if (size == 8 || size == 4)
            return (size == 8 ? 0xaa0003e0u : 0x2a0003e0u) | (r << 16) | rt;
        return (size == 2 ? 0x53003c00u : 0x53001c00u) | (r << 5) | rt;
    }
    return 0;
}

/* Store forwarding normally stops at labels. Reuse the spill graph to
 * carry an exact register copy through branches and simple joins. Only
 * preserved registers holding private bytes survive an ordinary call. */
static void forward_frame_copies(uint32_t *code, uint32_t nw, const bool *has_reloc,
                                 const Spill *ins, uint32_t rows, uint32_t top,
                                 const uint8_t *stable, const FrameSpan *spans, Arena *a) {
    if (rows < 2 || rows > 1024) return;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_br(w) || ((is_b(w) || is_cond_branch(w)) && (!ins[p].taken || has_reloc[p]))) return;
    }
    FrameCopies *in = ONE_NEW_N(a, FrameCopies, rows);
    FrameCopies cur = {.known = true};
    bool fall = true;
    for (uint32_t p = 0; p < nw; ++p) {
        const Spill *s = ins + p;
        if (s->back) {
            cur = (FrameCopies){.known = true};
        } else if (s->entry && in[s->entry].known) {
            if (fall) common_copies(&cur, in + s->entry);
            else cur = in[s->entry];
        } else if (!fall) {
            cur = (FrameCopies){.known = true};
        }
        uint32_t w = code[p];
        fall = !is_b(w) && !is_ret(w) && !is_brk(w);
        if (is_b(w) || is_cond_branch(w)) {
            common_copies(in + s->taken, &cur);
            continue;
        }
        if (is_nop(w)) continue;
        if (is_bl(w)) {
            for (unsigned r = 0; r < 29; ++r) {
                FrameCopy *c = cur.reg + r;
                /* Leave out the context, error and async registers. */
                if (r < 23 && r != 19) c->size = 0;
                for (uint32_t j = 0; j < c->size; ++j)
                    if (!stable[c->off + j]) c->size = 0;
            }
            continue;
        }
        if (is_adrp(w) || is_adr(w)) {
            unsigned rd = bits(w, 4, 0);
            if (rd < 29) cur.reg[rd].size = 0;
            continue;
        }
        InsnDesc d = describe_insn(w, false);
        if ((has_reloc[p] && !(d.mem_load && !d.reads_sp)) || d.barrier || d.writes_sp ||
            (d.mem_store && (!d.mem_known || !d.mem_base_sp))) {
            cur = (FrameCopies){.known = true};
            continue;
        }
        uint32_t rt = bits(w, 4, 0), rn;
        bool wide;
        if (is_mov_reg(w, &wide, &rt, &rn) && rt < 29 && rt != 18) {
            FrameCopy src = rn < 29 ? cur.reg[rn] : (FrameCopy){0};
            if (!wide && src.size == 8) src.size = 0;
            cur.reg[rt] = src;
            continue;
        }
        /* Taking an interior address exposes the whole object, including
         * any bytes it shares with an earlier occupant of the frame. */
        if (d.mem_store || (d.reads_sp && !d.mem_load)) {
            int64_t lo = d.mem_off, hi = lo + d.mem_size;
            if (!d.mem_store) {
                uint32_t off = bits(w, 21, 10);
                if ((w & 0xffc003e0u) != 0x910003e0u || off >= top || !spans[off].hi) {
                    cur = (FrameCopies){.known = true};
                    continue;
                }
                lo = spans[off].lo;
                hi = spans[off].hi;
            }
            for (unsigned r = 0; r < 29; ++r) {
                FrameCopy *c = cur.reg + r;
                if (c->off < hi && lo < c->off + c->size) c->size = 0;
            }
        }
        bool pair = (w & 0x7f800000u) == 0x29000000u;
        bool single = (w & 0x3f800000u) == 0x39000000u || (w & 0x3fa00c00u) == 0x38000000u;
        uint32_t rt2 = bits(w, 14, 10);
        if ((!pair && !single) || !d.mem_known || !d.mem_base_sp || d.mem_off < 0 ||
            (!d.mem_load && !d.mem_store) || !d.mem_size || d.mem_off + d.mem_size > top ||
            rt >= 29 || rt == 18 || (pair && (rt2 >= 29 || rt2 == 18 || rt == rt2))) {
            for (uint64_t wr = d.gpr_write & 0x1fffffffu; wr; wr &= wr - 1)
                cur.reg[__builtin_ctzll(wr)].size = 0;
            continue;
        }
        uint32_t off = (uint32_t)d.mem_off, size = d.mem_size >> pair;
        if (d.mem_load) {
            uint32_t lo = forwarded_load(&cur, rt, off, size);
            if (!pair) {
                if (lo) code[p] = lo;
            } else {
                uint32_t hi = forwarded_load(&cur, rt2, off + size, size);
                if (lo == NOP_WORD || hi == NOP_WORD) {
                    bool upper = lo == NOP_WORD;
                    uint32_t move = upper ? hi : lo;
                    uint32_t imm = off / size + upper;
                    code[p] = move ? move : (size == 8 ? 0xf94003e0u : 0xb94003e0u) |
                                            (imm << 10) | (upper ? rt2 : rt);
                }
            }
        }
        cur.reg[rt] = (FrameCopy){(uint16_t)off, (uint8_t)size, d.mem_load};
        if (pair) cur.reg[rt2] = (FrameCopy){(uint16_t)(off + size), (uint8_t)size, d.mem_load};
    }
}

/* A private word need not reach memory when an already saved register
 * is free through its last read. Do not cross another entry, a stack
 * address calculation or a partial access. */
static void forward_spills(const EmFn *e, uint32_t *code, uint32_t base_pc, uint32_t nw,
                           const bool *labels, const bool *reloc, const Spill *ins,
                           const EmLabelTarget *targets, uint32_t target_count,
                           const EmJumpEntry *jumps, uint32_t jump_count) {
    uint32_t saved = 0;
    for (uint32_t r = 19; r <= 28; ++r)
        if ((r == 19 || r >= 23) && e->plan->saved[r]) saved |= 1u << r;
    if (!saved) return;
    for (uint32_t p = 1; p < nw; ++p) {
        uint32_t w = code[p];
        if (!ins[p].dead_after || reloc[p] || (w & 0xffc003e0u) != 0xf94003e0u) continue;
        uint32_t dst = w & 31u, off = ins[p].off;
        if (dst >= 29 || ins[p].size != 8) continue;
        uint32_t avail = saved;
        for (uint32_t q = p; q && p - q < 40 && avail;) {
            if (labels[q] || ins[q].inline_entry) break;
            uint32_t x = code[--q];
            if (is_nop(x)) continue;
            if (is_bl(x) || (x & 0xfffffc1fu) == 0xd63f0000u) {
                if (!is_bl(x)) avail &= ~(1u << bits(x, 9, 5));
                continue;
            }
            if (is_adrp(x)) {
                avail &= ~(1u << (x & 31u));
                continue;
            }
            InsnDesc d = describe_insn(x, false);
            if (d.barrier || d.writes_sp || (d.reads_sp && (!d.mem_known || !d.mem_base_sp))) break;
            if ((d.mem_load || d.mem_store) && (!d.mem_known || !d.mem_base_sp) &&
                !(reloc[q] && d.mem_load && !d.reads_sp)) break;
            if (d.mem_known && d.mem_base_sp && d.mem_off < off + 8 && d.mem_off + d.mem_size > off) {
                if (!ins[q].store || ins[q].off != off || ins[q].size != 8 ||
                    (x & 0xffc003e0u) != 0xf90003e0u) break;
                uint32_t src = x & 31u;
                while (avail) {
                    uint32_t r = (avail & (1u << dst)) ? dst : (uint32_t)__builtin_ctz(avail);
                    avail &= ~(1u << r);
                    if (r != dst && r != src && !reg_dead_from(code, base_pc, nw, p + 1, r, labels,
                        targets, target_count, jumps, jump_count, false, 0)) continue;
                    code[q] = src == r ? NOP_WORD : 0xaa0003e0u | (src << 16) | r;
                    code[p] = dst == r ? NOP_WORD : 0xaa0003e0u | (r << 16) | dst;
                    break;
                }
                break;
            }
            avail &= ~(uint32_t)(d.gpr_read | d.gpr_write);
        }
    }
}

/* A local switch jumps to one of a run of direct branches. Liveness
 * across the dispatch is the union of their targets. Treat each entry
 * except the last like a conditional branch with a fallthrough edge.
 * Require the complete run up to the next label or the function end. */
static uint32_t spill_table(const uint32_t *code, const bool *label, const bool *reloc,
                            Spill *ins, uint32_t p, uint32_t nw) {
    if (p + 7 > nw || label[p + 1] || label[p + 2] ||
        reloc[p] || reloc[p + 1] || reloc[p + 2]) return 0;
    unsigned r = code[p] & 31u;
    if ((r != 10 && r != 11) || code[p] != (0x10000060u | r) ||
        code[p + 1] != (0x8b000800u | ((r - 1) << 16) | (r << 5) | r) ||
        code[p + 2] != (0xd61f0000u | (r << 5))) return 0;
    uint32_t q = p + 3;
    while (q < nw && is_b(code[q])) {
        if (reloc[q] || !ins[q].taken) return 0;
        ++q;
    }
    if (q < p + 7 || (q < nw && !label[q])) return 0;
    for (uint32_t j = p + 3; j < q; ++j) ins[j].inline_entry = true;
    ins[q - 1].stop = true;
    return q - 1;
}

/* A slot can have many occupants, including adjacent narrow fields.
 * Propagate one bit per byte, keeping rows only at branch destinations.
 * A partial write kills just its own bytes. An unknown edge, address
 * escape or indirect read must never justify dropping a store. */
static void prune_spill_stores(const EmFn *e, uint32_t *code, uint32_t base_pc, uint32_t nw,
                               const bool *is_label, const bool *has_reloc,
                               const EmLabelTarget *targets, uint32_t target_count,
                               const EmJumpEntry *jumps, uint32_t jump_count,
                               const uint8_t *home, const uint8_t *unsafe, const uint8_t *frame,
                               const uint8_t *indirect, const uint8_t *stable, const FrameSpan *spans,
                               uint32_t top, Arena *a) {
    if (nw > 8192 || !top) return;
    Spill *ins = ONE_NEW_N(a, Spill, nw);
    uint32_t rows = 1, words = (top + 63) / 64;
    for (uint32_t j = 0; j < jump_count; ++j) {
        const EmJumpEntry *br = &jumps[j];
        if (br->at < base_pc || (br->at - base_pc) / 4 >= nw || br->label >= target_count) continue;
        const EmLabelTarget *dst = &targets[br->label];
        if (!dst->placed || dst->pc < base_pc || ((dst->pc | br->at) & 3u)) continue;
        uint32_t pos = (dst->pc - base_pc) / 4;
        if (pos >= nw) continue;
        if (!ins[pos].entry) ins[pos].entry = rows++;
        uint32_t at = (br->at - base_pc) / 4;
        if (pos <= at) ins[pos].back = true;
        ins[at].taken = ins[pos].entry;
    }
    if ((uint64_t)rows * words > 131072) return;
    forward_frame_copies(code, nw, has_reloc, ins, rows, top, stable, spans, a);
    bool any = false, known_entries = true;
    for (uint32_t p = 0; p < nw; ++p) {
        Spill *s = &ins[p];
        uint32_t w = code[p];
        if ((w & 0xffffffe0u) == 0x10000060u) {
            uint32_t last = spill_table(code, is_label, has_reloc, ins, p, nw);
            if (last) {
                p = last;
                continue;
            }
        }
        if (is_br(w) || is_b(w) || is_cond_branch(w)) {
            s->unknown = has_reloc[p] || is_br(w) || !s->taken;
            if (s->unknown) {
                /* Inline loops have a fixed backward displacement and
                 * no jump entry. Keep all slots live at the branch and
                 * forbid forwarding across the loop entry. */
                int32_t delta = (int32_t)(w << 8) >> 13;
                if (!has_reloc[p] && is_cb(w) && delta < 0 && (uint32_t)-delta <= p &&
                    find_jump_at(jumps, jump_count, base_pc + 4u * p) < 0)
                    ins[p - (uint32_t)-delta].inline_entry = true;
                else known_entries = false;
            }
            s->stop = !is_cond_branch(w);
            continue;
        }
        s->taken = 0;
        if (is_ret(w) || is_brk(w) ||
            (w == 0x910003bfu && p + 2 < nw && code[p + 1] == 0xa8c17bfdu && is_ret(code[p + 2]))) {
            s->stop = true;
            continue;
        }
        InsnDesc d = describe_insn(w, false);
        if (d.barrier && !is_bl(w) && (w & 0xfffffc1fu) != 0xd63f0000u && !is_adrp(w))
            s->unknown = true;
        if (!d.mem_known || !d.mem_base_sp || d.mem_off < 0 || (uint64_t)d.mem_off >= top) continue;
        if (!d.mem_size || d.mem_size > 32) return;
        uint32_t off = (uint32_t)d.mem_off;
        if (d.mem_store) {
            if (has_reloc[p] || off + d.mem_size > top) continue;
            bool removable = true;
            for (uint32_t k = off; k < off + d.mem_size; ++k)
                if ((!home[k] && !frame[k]) || unsafe[k] || indirect[k]) removable = false;
            if (!removable) continue;
            s->store = true;
            any = true;
        } else if (!d.mem_load) continue;
        s->off = (uint16_t)off;
        s->size = (uint8_t)(d.mem_size < top - off ? d.mem_size : top - off);
    }
    if (!any) return;
    /* Row zero is the running set. Start every pass at an unknown
     * fallthrough and update the other rows only at their labels. */
    uint64_t *live = ONE_NEW_N(a, uint64_t, (size_t)rows * words);
    size_t bytes = words * sizeof(*live);
    for (unsigned round = 0; round < 32; ++round) {
        bool changed = false;
        memset(live, 0xff, bytes);
        for (uint32_t p = nw; p--;) {
            Spill *s = &ins[p];
            if (s->unknown) {
                memset(live, 0xff, bytes);
            } else {
                if (s->stop) memset(live, 0, bytes);
                if (s->taken) {
                    const uint64_t *other = live + s->taken * words;
                    for (uint32_t k = 0; k < words; ++k) live[k] |= other[k];
                }
            }
            s->dead_after = s->size != 0;
            for (uint32_t k = s->off, end = k + s->size; k < end;) {
                uint32_t n = 64u - (k & 63u);
                if (n > end - k) n = end - k;
                uint64_t mask = ((UINT64_C(1) << n) - 1) << (k & 63u);
                if (live[k / 64] & mask) s->dead_after = false;
                if (s->store) live[k / 64] &= ~mask;
                else live[k / 64] |= mask;
                k += n;
            }
            if (s->entry) {
                uint64_t *entry = live + s->entry * words;
                if (memcmp(entry, live, bytes)) {
                    memcpy(entry, live, bytes);
                    changed = true;
                }
            }
        }
        if (changed) continue;
        for (uint32_t p = 0; p < nw; ++p)
            if (ins[p].store && ins[p].dead_after) code[p] = NOP_WORD;
        if (known_entries && e->cx->options->optimize == ONE_LEVEL_SPEED)
            forward_spills(e, code, base_pc, nw, is_label, has_reloc, ins, targets, target_count,
                           jumps, jump_count);
        return;
    }
}

static void pass_dse_frame_slots(const EmFn *e, uint32_t *code, uint32_t base_pc, uint32_t nw,
                                 const bool *is_label, const bool *has_reloc,
                                 const EmLabelTarget *targets, uint32_t target_count,
                                 const EmJumpEntry *jumps, uint32_t jump_count,
                                 bool dynamic_sp, const FrameSlots *frame, Arena *scratch) {
    if (!frame->size || e->plan->base != 29) return;
    uint32_t fb = frame->size;
    uint32_t data_top = fb - e->plan->save_bytes;
    uint8_t *home_mask = frame->home;
    /* The write-only checks observe earlier escapes in instruction order. */
    uint8_t *unsafe_mask = memcpy(frame->unsafe, frame->reserved, fb);
    const uint8_t *frame_addr_mask = frame->addr;
    uint8_t *read_mask = ONE_NEW_N(scratch, uint8_t, fb);
    uint8_t *indirect = ONE_NEW_N(scratch, uint8_t, fb);

    /* First pass: bail on sp adjustments, non-add/sub sp reads, x29 address-taking,
     * or non-save x29 loads; record all sp reads (including constant-offset [sp, x16]). */
    bool cvalid[32];
    uint64_t cval[32];
    memset(cvalid, 0, sizeof(cvalid));
    memset(cval, 0, sizeof(cval));
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_label && is_label[p])
            memset(cvalid, 0, sizeof(cvalid));
        if (has_reloc[p]) {
            uint32_t wr = code[p];
            if (is_adrp(wr)) {
                uint32_t rd = bits(wr, 4, 0);
                if (rd < 31u) cvalid[rd] = false;
                continue;
            }
            InsnDesc dr = describe_insn(wr, dynamic_sp);
            if (dr.writes_sp || (dr.reads_sp && !dr.mem_load && !dr.mem_store)) return;
            if (dr.reads_sp && dr.mem_load) return;
            if (dr.barrier) {
                memset(cvalid, 0, sizeof(cvalid));
            } else if (dr.gpr_write) {
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (dr.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
                }
            }
            continue;
        }
        if (is_will_throw_seq(e, code, base_pc, nw, p, is_label, has_reloc)) {
            memset(cvalid, 0, sizeof(cvalid));
            p += 3u;
            continue;
        }
        uint32_t w = code[p];
        if (is_nop(w) || w == 0x910003bfu) continue;
        if (is_b(w) || is_br(w) || is_bl(w) || is_ret(w) || is_brk(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            memset(cvalid, 0, sizeof(cvalid));
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.writes_sp) return;
        if ((w & 0xff800000u) == 0x91000000u || (w & 0xff800000u) == 0xd1000000u) {
            if (bits(w, 9, 5) == 29u) return;
            uint32_t rd = bits(w, 4, 0);
            if (rd < 31u) cvalid[rd] = false;
            continue;
        }
        if (d.reads_sp && !d.mem_load && !d.mem_store) return;
        bool is_gpr_reg = (w & 0x3f20fc00u) == 0x38206800u;
        bool eff_known = d.mem_known;
        bool eff_base_sp = d.mem_base_sp;
        int64_t eff_off = d.mem_off;
        uint32_t eff_size = d.mem_size;
        if (is_gpr_reg && !eff_known && bits(w, 9, 5) == 31u) {
            uint32_t rm = bits(w, 20, 16);
            if (rm < 31u && cvalid[rm]) {
                int64_t roff = (int64_t)cval[rm];
                uint32_t sz = 1u << bits(w, 31, 30);
                if (roff >= 0 && roff + (int64_t)sz <= (int64_t)fb) {
                    eff_known = true;
                    eff_base_sp = true;
                    eff_off = roff;
                    eff_size = sz;
                }
            }
        }
        if (d.reads_sp && d.mem_load && (!eff_known || eff_off < 0)) return;
        if (d.mem_load && eff_known && eff_base_sp && eff_off >= 0) {
            for (uint32_t k = 0; k < eff_size && (uint32_t)eff_off + k < fb; ++k) {
                read_mask[(uint32_t)eff_off + k] = 1u;
                if (!d.mem_known) indirect[(uint32_t)eff_off + k] = 1u;
            }
        } else if (d.mem_load && eff_known && !eff_base_sp &&
                   eff_off < -(int64_t)e->plan->save_bytes) {
            return;
        }
        if (d.barrier) {
            memset(cvalid, 0, sizeof(cvalid));
        } else if (!track_mov_const(w, cvalid, cval)) {
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(w, &m64, &mrd, &mrn) && mrd < 31u) {
                if (mrn == 31u) {
                    cval[mrd] = 0u;
                    cvalid[mrd] = true;
                } else if (m64 && mrn < 31u && cvalid[mrn]) {
                    cval[mrd] = cval[mrn];
                    cvalid[mrd] = true;
                } else {
                    cvalid[mrd] = false;
                }
            } else if (d.gpr_write) {
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (d.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
                }
            }
        }
    }

    /* Pass 1b: record read ranges for local inline copy_bytes `add rd, sp, #imm` pointers
     * before write-only / DSE checks inspect `read_mask`. */
    bool *local_copy_ok = ONE_NEW_N(scratch, bool, nw);
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w) || w == 0x910003bfu) continue;
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        if (is_local_copy_sp_add(code, base_pc, nw, p, is_label, targets, target_count,
                                 jumps, jump_count, dynamic_sp, indirect, fb)) {
            local_copy_ok[p] = true;
        }
    }

    for (uint32_t k = 0; k < fb; ++k) read_mask[k] |= indirect[k];

    /* Second pass: check every add/sub rd, sp, #imm strictly.
     * Bail on any non-sret, non-write-only sp address escape targeting an EM_HOME_SLOT;
     * if it only targets EM_HOME_FRAME_ADDR / non-slot storage, mark all frame_addr
     * bytes unsafe while still eliminating strictly unread EM_HOME_SLOT stores. */
    bool any_frame_addr_escape = false;
    uint32_t temp_size = e->plan->scratch_bytes, temp_off = e->plan->scratch_offset;
    bool direct_temps = temp_size && temp_size <= temp_off && temp_off <= data_top;
    uint32_t temp_start = direct_temps ? data_top - temp_off : 0;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w) || w == 0x910003bfu) continue;
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        uint32_t rd = bits(w, 4, 0);
        int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) imm = -imm;
        if (bits(w, 22, 22) != 0u && rd < 31u) {
            direct_temps = false;
            /* Large-offset stack address: resolve every trailing `add/sub rD, rd, #lo`
             * or `[rd, #lo]` offset in the block before looking up slot spans, so
             * `sp + 0x1000 + 0xb80` never aliases slot 0x1000 and reused bases mark all spans. */
            int64_t base_imm = imm;
            uint64_t rmask = UINT64_C(1) << rd;
            bool exact = true, folded_any = false, rd_live_escape = false;
            int64_t extra_offs[8];
            uint32_t n_extra = 0u;
            for (uint32_t k = p + 1u; k < nw && k <= p + 8u; ++k) {
                if (is_label && is_label[k]) {
                    if (!folded_any) exact = false;
                    break;
                }
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                if (has_reloc[k]) {
                    if (is_adrp(wk)) {
                        if (bits(wk, 4, 0) == rd) break;
                        continue;
                    }
                    InsnDesc dr = describe_insn(wk, dynamic_sp);
                    if (dr.barrier || dr.writes_sp || (dr.reads_sp && !dr.mem_load && !dr.mem_store) ||
                        (dr.gpr_read & rmask)) {
                        if (!folded_any) exact = false;
                        break;
                    }
                    if (dr.gpr_write & rmask) break;
                    continue;
                }
                if (((wk & 0xff800000u) == 0x91000000u || (wk & 0xff800000u) == 0xd1000000u) &&
                    bits(wk, 9, 5) == rd) {
                    int64_t lo = (int64_t)bits(wk, 21, 10) << (bits(wk, 22, 22) ? 12 : 0);
                    int64_t delta = ((wk & 0xff800000u) == 0xd1000000u) ? -lo : lo;
                    if (bits(wk, 4, 0) == rd) {
                        base_imm += delta;
                        folded_any = true;
                        continue;
                    }
                    if (n_extra < 8u) extra_offs[n_extra++] = base_imm + delta;
                    else { exact = false; break; }
                    folded_any = true;
                    continue;
                }
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.mem_known && !dk.mem_base_sp &&
                    (((wk & 0x3f800000u) == 0x39000000u) || ((wk & 0x3f200c00u) == 0x38000000u)) &&
                    bits(wk, 9, 5) == rd && !(dk.mem_store && bits(wk, 4, 0) == rd)) {
                    if (n_extra < 8u) extra_offs[n_extra++] = base_imm + dk.mem_off;
                    else { exact = false; break; }
                    folded_any = true;
                    continue;
                }
                if (dk.barrier) {
                    if (!folded_any && !is_bl(wk) && (wk & 0xfffffc1fu) != 0xd63f0000u) exact = false;
                    break;
                }
                if (dk.gpr_read & rmask) {
                    rd_live_escape = true;
                    if (!folded_any) exact = false;
                    break;
                }
                if (dk.gpr_write & rmask) break;
            }
            if (!exact) return;
            if (n_extra > 0u) {
                for (uint32_t ei = 0u; ei < n_extra; ++ei) {
                    int64_t eo = extra_offs[ei];
                    if (eo < 0 || eo >= (int64_t)fb) return;
                    if (home_mask[(uint32_t)eo] || frame_addr_mask[(uint32_t)eo]) {
                        FrameSpan span = frame->objects[eo];
                        if (!span.hi) return;
                        memset(unsafe_mask + span.lo, 1, span.hi - span.lo);
                    } else {
                        any_frame_addr_escape = true;
                    }
                }
                if (!rd_live_escape && base_imm == imm) continue;
            }
            imm = base_imm;
        }
        if (imm < 0 || imm >= (int64_t)fb) return;
        if (local_copy_ok[p]) continue;
        if (direct_temps && imm >= temp_start && imm < temp_start + temp_size) {
            /* Edge copies reuse the temporary area. The indirect result
             * buffer of an immediately following call is write-only. Do
             * not infer which bytes the callee actually overwrites. */
            if (rd == 8 && p + 1 < nw && !is_label[p + 1] && is_bl(code[p + 1])) continue;
            direct_temps = false;
        }
        if (is_clean_sret_sp_add(code, nw, p, is_label, dynamic_sp)) {
            /* A local used only as an indirect result is not a read.
             * Leave its old contents live through the call if any path
             * still needs them. Do not assume a particular write size. */
            if (frame_addr_mask[(uint32_t)imm]) continue;
            if (!home_mask[(uint32_t)imm]) {
                for (uint32_t k = (uint32_t)imm; k < fb && !home_mask[k]; ++k)
                    unsafe_mask[k] = 1u;
                continue;
            }
            uint32_t end = frame->slot_end[imm];
            memset(unsafe_mask + imm, 1, end - imm);
            continue;
        }
        if (is_write_only_sp_add(code, base_pc, nw, p, is_label, targets, target_count,
                                 jumps, jump_count, dynamic_sp, read_mask, home_mask,
                                 frame_addr_mask, unsafe_mask, fb)) {
            continue;
        }
        if (home_mask[(uint32_t)imm] || frame_addr_mask[(uint32_t)imm]) {
            FrameSpan span = frame->objects[imm];
            if (!span.hi) return;
            memset(unsafe_mask + span.lo, 1, span.hi - span.lo);
            continue;
        }
        any_frame_addr_escape = true;
    }
    if (any_frame_addr_escape) {
        for (uint32_t k = 0; k < fb; ++k) {
            if (frame_addr_mask[k]) unsafe_mask[k] = 1u;
        }
    }
    /* Exclude the shared edge scratch, even when eligible for DSE. */
    uint8_t *stable = ONE_NEW_N(scratch, uint8_t, data_top);
    for (uint32_t k = e->plan->outgoing_bytes; k < data_top; ++k)
        stable[k] = home_mask[k] && !unsafe_mask[k] && !frame_addr_mask[k] && !indirect[k];
    if (direct_temps) {
        home_mask = ONE_NEW_N(scratch, uint8_t, fb);
        memcpy(home_mask, frame->home, fb);
        memset(home_mask + temp_start, 1, temp_size);
    }

    memset(cvalid, 0, sizeof(cvalid));
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_label && is_label[p])
            memset(cvalid, 0, sizeof(cvalid));
        if (has_reloc[p]) {
            uint32_t wr = code[p];
            if (is_adrp(wr)) {
                uint32_t rd = bits(wr, 4, 0);
                if (rd < 31u) cvalid[rd] = false;
                continue;
            }
            InsnDesc dr = describe_insn(wr, dynamic_sp);
            if (dr.barrier) {
                memset(cvalid, 0, sizeof(cvalid));
            } else if (dr.gpr_write) {
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (dr.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
                }
            }
            continue;
        }
        if (is_will_throw_seq(e, code, base_pc, nw, p, is_label, has_reloc)) {
            memset(cvalid, 0, sizeof(cvalid));
            p += 3u;
            continue;
        }
        uint32_t w = code[p];
        if (is_nop(w)) continue;
        if (is_b(w) || is_br(w) || is_bl(w) || is_ret(w) || is_brk(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            memset(cvalid, 0, sizeof(cvalid));
            continue;
        }
        bool is_gpr_uimm = (w & 0x3f800000u) == 0x39000000u;
        bool is_gpr_unsc = (w & 0x3f200c00u) == 0x38000000u;
        bool is_gpr_reg = (w & 0x3f20fc00u) == 0x38206800u;
        bool is_gpr_stp = (w & 0x7fc00000u) == 0x29000000u;
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (is_gpr_uimm || is_gpr_unsc || is_gpr_reg || is_gpr_stp) {
            bool eff_known = d.mem_known;
            bool eff_base_sp = d.mem_base_sp;
            int64_t eff_off = d.mem_off;
            uint32_t eff_size = d.mem_size;
            if (is_gpr_reg && !eff_known && bits(w, 9, 5) == 31u) {
                uint32_t rm = bits(w, 20, 16);
                if (rm < 31u && cvalid[rm]) {
                    int64_t roff = (int64_t)cval[rm];
                    uint32_t sz = 1u << bits(w, 31, 30);
                    if (roff >= 0 && roff + (int64_t)sz <= (int64_t)fb) {
                        eff_known = true;
                        eff_base_sp = true;
                        eff_off = roff;
                        eff_size = sz;
                    }
                }
            }
            if (d.mem_store && eff_known && eff_base_sp && eff_off >= 0 &&
                ((!is_gpr_uimm && !is_gpr_unsc && !is_gpr_reg) || bits(w, 23, 22) == 0u) &&
                eff_off + (int64_t)eff_size <= (int64_t)data_top) {
                bool dead = true;
                for (uint32_t k = 0; k < eff_size; ++k) {
                    uint32_t idx = (uint32_t)eff_off + k;
                    if ((!home_mask[idx] && !frame_addr_mask[idx]) ||
                        unsafe_mask[idx] || read_mask[idx]) {
                        dead = false;
                        break;
                    }
                }
                if (dead) {
                    code[p] = NOP_WORD;
                    continue;
                }
            }
        }
        if (d.barrier) {
            memset(cvalid, 0, sizeof(cvalid));
        } else if (!track_mov_const(w, cvalid, cval)) {
            bool m64 = false;
            uint32_t mrd = 0, mrn = 0;
            if (is_mov_reg(w, &m64, &mrd, &mrn) && mrd < 31u) {
                if (mrn == 31u) {
                    cval[mrd] = 0u;
                    cvalid[mrd] = true;
                } else if (m64 && mrn < 31u && cvalid[mrn]) {
                    cval[mrd] = cval[mrn];
                    cvalid[mrd] = true;
                } else {
                    cvalid[mrd] = false;
                }
            } else if (d.gpr_write) {
                for (uint32_t r = 0; r < 31u; ++r) {
                    if (d.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
                }
            }
        }
    }

    prune_spill_stores(e, code, base_pc, nw, is_label, has_reloc, targets, target_count, jumps, jump_count,
                       home_mask, unsafe_mask, frame_addr_mask, indirect, stable, frame->forward, data_top, scratch);

    /* Also eliminate stores through a proven write-only `add rd, sp, #imm` whose
     * resolved stack offset is strictly unread non-unsafe EM_HOME_SLOT or EM_HOME_FRAME_ADDR. */
    for (uint32_t p = 0; p < nw; ++p) {
        if (has_reloc[p]) continue;
        uint32_t w = code[p];
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        uint32_t rd = bits(w, 4, 0);
        if (rd >= 29u || rd == 18u) continue;
        if (!is_write_only_sp_add(code, base_pc, nw, p, is_label, targets, target_count,
                                  jumps, jump_count, dynamic_sp, read_mask, home_mask,
                                  frame_addr_mask, unsafe_mask, fb))
            continue;
        int64_t base_imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) base_imm = -base_imm;
        uint64_t rmask = UINT64_C(1) << rd;
        for (uint32_t k = p + 1u; k < nw && k <= p + 32u; ++k) {
            if (is_label && is_label[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if (is_cond_branch(wk) || has_reloc[k]) break;
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if ((wk & 0x3f800000u) == 0x39000000u && dk.mem_store && bits(wk, 23, 22) == 0u &&
                bits(wk, 9, 5) == rd && bits(wk, 4, 0) != rd) {
                uint32_t sz = 1u << bits(wk, 31, 30);
                int64_t off = base_imm + (int64_t)bits(wk, 21, 10) * (int64_t)sz;
                if (off >= 0 && off + (int64_t)sz <= (int64_t)fb) {
                    bool dead = true;
                    for (uint32_t j = 0; j < sz; ++j) {
                        uint32_t idx = (uint32_t)off + j;
                        if ((!home_mask[idx] && !frame_addr_mask[idx]) || unsafe_mask[idx] || read_mask[idx]) {
                            dead = false;
                            break;
                        }
                    }
                    if (dead) code[k] = NOP_WORD;
                }
            } else if (dk.gpr_read & rmask) {
                break;
            }
            if (dk.gpr_write & rmask) break;
        }
    }
}

static void pass_dse_overwrite_local(const EmFn *e, uint32_t *code, uint32_t base_pc,
                                      uint32_t nw, const bool *is_label, const bool *has_reloc,
                                      const EmLabelTarget *targets, uint32_t target_count,
                                      const EmJumpEntry *jumps, uint32_t jump_count,
                                      bool dynamic_sp, const FrameSlots *frame) {
    if (!frame->size) return;
    uint32_t fb = frame->size;
    const uint8_t *home_mask = frame->home;
    uint16_t *escapes = NULL;
    /* Mark exact home/frame_addr spans touched by any `add/sub rd, sp, #imm` unsafe so
     * unrelated address-taken slots (e.g. local structs) do not block local overwrite DSE. */
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w) || w == 0x910003bfu) continue;
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) imm = -imm;
        if (imm < 0 || imm >= (int64_t)fb) return;
        uint32_t end = frame->values[imm].hi;
        expose_bytes(frame, &escapes, (uint32_t)imm, end ? end : fb);
    }
    const uint8_t *unsafe_mask = escape_mask(frame, escapes, frame->reserved);

    typedef struct PendStore {
        int64_t off;
        uint32_t size;
        uint32_t idx;
    } PendStore;
    enum { MAX_PEND = 24 };
    PendStore pend[MAX_PEND];
    bool cvalid[32];
    uint64_t cval[32];
    uint32_t pending = 0;
    memset(cvalid, 0, sizeof(cvalid));
    memset(cval, 0, sizeof(cval));

    for (uint32_t p = 0; p < nw; ++p) {
        if ((is_label && is_label[p]) || has_reloc[p]) {
            pending = 0;
            memset(cvalid, 0, sizeof(cvalid));
            if (has_reloc[p]) continue;
        }
        if (is_will_throw_seq(e, code, base_pc, nw, p, is_label, has_reloc)) {
            pending = 0;
            memset(cvalid, 0, sizeof(cvalid));
            p += 3u;
            continue;
        }
        uint32_t w = code[p];
        if (is_nop(w)) continue;
        if (is_b(w) && pending) {
            int j_b = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            uint32_t tgt = nw;
            if (j_b >= 0 && jumps[j_b].label < target_count && targets[jumps[j_b].label].placed &&
                targets[jumps[j_b].label].pc >= base_pc && targets[jumps[j_b].label].pc < base_pc + nw * 4u) {
                tgt = (targets[jumps[j_b].label].pc - base_pc) / 4u;
            }
            if (tgt < nw) {
                for (uint32_t q = tgt; pending && q < nw && q < tgt + 24u; ++q) {
                    if (q > tgt && is_label && is_label[q]) break;
                    if (has_reloc[q]) break;
                    uint32_t wq = code[q];
                    if (is_nop(wq)) continue;
                    if (is_b(wq) || is_cond_branch(wq) || is_br(wq) || is_bl(wq) || is_ret(wq) ||
                        is_brk(wq) || (wq & 0xfffffc1fu) == 0xd63f0000u)
                        break;
                    InsnDesc dq = describe_insn(wq, dynamic_sp);
                    if (dq.barrier || dq.writes_sp) break;
                    if (dq.reads_sp && !dq.mem_load && !dq.mem_store) break;
                    if (dq.reads_sp && dq.mem_load && !dq.mem_known) break;
                    if (dq.mem_load && dq.mem_known && dq.mem_base_sp && dq.mem_off >= 0) {
                        for (uint32_t live = pending; live; live &= live - 1u) {
                            uint32_t s = (uint32_t)__builtin_ctz(live);
                            if (dq.mem_off < pend[s].off + (int64_t)pend[s].size &&
                                dq.mem_off + (int64_t)dq.mem_size > pend[s].off)
                                pending &= ~(1u << s);
                        }
                    } else if (dq.mem_store && dq.mem_known && dq.mem_base_sp && dq.mem_off >= 0 &&
                               (((wq & 0x3f800000u) == 0x39000000u) ||
                                ((wq & 0x3f200c00u) == 0x38000000u) ||
                                ((wq & 0x7fc00000u) == 0x29000000u) ||
                                (((wq & 0x3fc00000u) == 0x3d000000u ||
                                  (wq & 0x3fe00c00u) == 0x3c000000u) &&
                                 (bits(wq, 31, 30) == 2u || bits(wq, 31, 30) == 3u)))) {
                        for (uint32_t live = pending; live; live &= live - 1u) {
                            uint32_t s = (uint32_t)__builtin_ctz(live);
                            if (dq.mem_off <= pend[s].off &&
                                dq.mem_off + (int64_t)dq.mem_size >= pend[s].off + (int64_t)pend[s].size) {
                                code[pend[s].idx] = NOP_WORD;
                                pending &= ~(1u << s);
                            } else if (dq.mem_off < pend[s].off + (int64_t)pend[s].size &&
                                       dq.mem_off + (int64_t)dq.mem_size > pend[s].off) {
                                pending &= ~(1u << s);
                            }
                        }
                    }
                }
            }
            pending = 0;
            memset(cvalid, 0, sizeof(cvalid));
            continue;
        }
        if (is_b(w) || is_cond_branch(w) || is_br(w) || is_bl(w) || is_ret(w) || is_brk(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            pending = 0;
            memset(cvalid, 0, sizeof(cvalid));
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier || d.writes_sp || (d.reads_sp && !d.mem_load && !d.mem_store)) {
            pending = 0;
            memset(cvalid, 0, sizeof(cvalid));
            continue;
        }
        bool is_gpr_uimm = (w & 0x3f800000u) == 0x39000000u;
        bool is_gpr_unsc = (w & 0x3f200c00u) == 0x38000000u;
        bool is_gpr_reg = (w & 0x3f20fc00u) == 0x38206800u;
        bool is_gpr_stp = (w & 0x7fc00000u) == 0x29000000u;
        bool is_fp_str = ((w & 0x3fc00000u) == 0x3d000000u || (w & 0x3fe00c00u) == 0x3c000000u) &&
                         (bits(w, 31, 30) == 2u || bits(w, 31, 30) == 3u);
        bool eff_known = d.mem_known;
        bool eff_base_sp = d.mem_base_sp;
        int64_t eff_off = d.mem_off;
        uint32_t eff_size = d.mem_size;
        if (is_gpr_reg && !eff_known && bits(w, 9, 5) == 31u) {
            uint32_t rm = bits(w, 20, 16);
            if (rm < 31u && cvalid[rm]) {
                int64_t roff = (int64_t)cval[rm];
                uint32_t sz = 1u << bits(w, 31, 30);
                if (roff >= 0 && roff + (int64_t)sz <= (int64_t)fb) {
                    eff_known = true;
                    eff_base_sp = true;
                    eff_off = roff;
                    eff_size = sz;
                }
            }
        }
        if (d.reads_sp && d.mem_load && !eff_known) {
            pending = 0;
        } else if (d.mem_load && eff_known && eff_base_sp && eff_off >= 0) {
            for (uint32_t live = pending; live; live &= live - 1u) {
                uint32_t s = (uint32_t)__builtin_ctz(live);
                if (eff_off < pend[s].off + (int64_t)pend[s].size &&
                    eff_off + (int64_t)eff_size > pend[s].off)
                    pending &= ~(1u << s);
            }
        } else if (d.mem_store && eff_known && eff_base_sp && eff_off >= 0 &&
                   (((is_gpr_uimm || is_gpr_unsc || is_gpr_reg) && bits(w, 23, 22) == 0u) ||
                    is_gpr_stp || is_fp_str) &&
                   eff_off + (int64_t)eff_size <= (int64_t)fb) {
            bool safe_home = true;
            for (uint32_t k = 0; k < eff_size; ++k) {
                uint32_t idx = (uint32_t)eff_off + k;
                if (!home_mask[idx] || unsafe_mask[idx]) { safe_home = false; break; }
            }
            for (uint32_t live = pending; live; live &= live - 1u) {
                uint32_t s = (uint32_t)__builtin_ctz(live);
                if (safe_home && eff_off <= pend[s].off &&
                    eff_off + (int64_t)eff_size >= pend[s].off + (int64_t)pend[s].size) {
                    code[pend[s].idx] = NOP_WORD;
                    pending &= ~(1u << s);
                } else if (eff_off < pend[s].off + (int64_t)pend[s].size &&
                           eff_off + (int64_t)eff_size > pend[s].off) {
                    pending &= ~(1u << s);
                }
            }
            uint32_t free_slots = ~pending & ((1u << MAX_PEND) - 1u);
            if (safe_home && free_slots) {
                uint32_t slot = (uint32_t)__builtin_ctz(free_slots);
                pend[slot] = (PendStore){.off = eff_off, .size = eff_size, .idx = p};
                pending |= 1u << slot;
            }
        } else if (d.mem_store && d.reads_sp && !eff_known) {
            pending = 0;
        }
        if (!track_mov_const(w, cvalid, cval) && d.gpr_write) {
            for (uint32_t r = 0; r < 31u; ++r) {
                if (d.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
            }
        }
    }
}

/* Returns true if `bl` at `pc` targets a module-local metadata access stub
 * (`l_ma_<digits>`) that unconditionally writes x0..x2 before reading them. */
static bool is_local_meta_stub_bl(const EmFn *e, const MeSec *sec, uint32_t pc) {
    if (!e || !e->em || !e->em->me || !e->em->cg || !sec) return false;
    const MeBuilder *me = e->em->me;
    for (size_t i = 0; i < sec->nrels; ++i) {
        const struct relocation_info *rel = &sec->rels[i];
        if ((uint32_t)rel->r_address != pc) continue;
        if (rel->r_type != ARM64_RELOC_BRANCH26 || !rel->r_extern) return false;
        if (rel->r_symbolnum >= me->nsyms) return false;
        const MeSym *sym = &me->syms[rel->r_symbolnum];
        if (!sym->name) return false;
        if (sym->sec_idx >= 0 && sym->is_ext) return false;
        if (strncmp(sym->name, "l_ma_", 5) != 0 || sym->name[5] == '\0') return false;
        for (const char *q = sym->name + 5; *q; ++q) {
            if (*q < '0' || *q > '9') return false;
        }
        if (sym->sec_idx == e->em->cg->secs.text) {
            if (sym->sec_off + 24u > sec->len || (sym->sec_off & 3u)) return false;
            const uint32_t *sw = (const uint32_t *)(sec->data + sym->sec_off);
            if ((sw[0] & 0x9f00001fu) != 0x90000000u) return false; /* adrp x0, ... */
            if ((sw[1] & 0xffc003ffu) != 0x91000000u) return false; /* add  x0, x0, #... */
            if ((sw[2] & 0x9f00001fu) != 0x90000001u) return false; /* adrp x1, ... */
            if ((sw[3] & 0xffc003ffu) != 0x91000021u) return false; /* add  x1, x1, #... */
            if ((sw[4] & 0xffe0001fu) != 0xd2800002u) return false; /* movz x2, #imm */
            if ((sw[5] & 0xfc000000u) != 0x14000000u) return false; /* b    ... */
            return true;
        }
        return (sym->sec_idx < 0);
    }
    return false;
}

/* Conservative dead-reg check for x2..x8: only treats blr as killing r when
 * every blr emitter in the function has a verified GPR argument mask excluding r,
 * and treats verified module-local metadata access stubs as killing x0..x2. */
static bool reg_dead_strict_rec(const EmFn *e, const MeSec *sec,
                                const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                uint32_t idx, uint32_t r, uint32_t ret_dead_mask,
                                bool blr_exact, uint32_t blr_read_mask,
                                const bool *is_label,
                                const EmLabelTarget *targets, uint32_t target_count,
                                const EmJumpEntry *jumps, uint32_t jump_count,
                                bool dynamic_sp, VisitBlock *visited, uint32_t *steps_left) {
    uint64_t mask = UINT64_C(1) << r;
    uint32_t p = idx;
    while (p < nw) {
        if (test_and_set_visited(visited, p)) return true;
        if (*steps_left == 0u) return false;
        (*steps_left)--;
        uint32_t w = code[p];
        if (is_nop(w) || w == 0x910003bfu || w == 0xa8c17bfdu) { p++; continue; }
        if (is_brk(w)) return true;
        if (is_ret(w)) return ((ret_dead_mask >> r) & 1u) != 0;
        if ((w & 0xfffffc1fu) == 0xd63f0000u) {
            if (blr_exact && bits(w, 9, 5) != 8u && r >= 2u && r <= 8u && !((blr_read_mask >> r) & 1u))
                return true;
            return false;
        }
        if (is_bl(w)) {
            if (r <= 7u && known_bl_kills_reg(e, sec, base_pc + p * 4u, r))
                return true;
            return false;
        }
        if (is_b(w)) {
            uint32_t tidx = nw;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + p * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
                if (delta == 0) return false;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx < nw) { p = tidx; continue; }
            return false;
        }
        if ((w & 0x1f000000u) == 0x10000000u) {
            if (bits(w, 4, 0) == r) return true;
            p++;
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.gpr_read & mask) return false;
        if (d.gpr_write & mask) return true;
        if (is_cond_branch(w)) {
            uint32_t tidx = nw;
            int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + p * 4u) : -1;
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                uint32_t tpc = targets[jumps[ji].label].pc;
                if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
            } else {
                int64_t delta = is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= nw) return false;
            return reg_dead_strict_rec(e, sec, code, base_pc, nw, p + 1u, r, ret_dead_mask,
                                       blr_exact, blr_read_mask, is_label,
                                       targets, target_count, jumps, jump_count, dynamic_sp,
                                       visited, steps_left) &&
                   reg_dead_strict_rec(e, sec, code, base_pc, nw, tidx, r, ret_dead_mask,
                                       blr_exact, blr_read_mask, is_label,
                                       targets, target_count, jumps, jump_count, dynamic_sp,
                                       visited, steps_left);
        }
        if (is_br(w)) {
            /* Look through inline PC-relative jump-table sleds. */
            if (p < 2u) return false;
            uint32_t rt = bits(w, 9, 5);
            uint32_t w_adr = code[p - 2u];
            uint32_t w_add = code[p - 1u];
            if ((w_adr & 0x9fffffe0u) != 0x10000060u || bits(w_adr, 4, 0) != rt) return false;
            if ((w_add & 0xffe0fc00u) != 0x8b000800u ||
                bits(w_add, 4, 0) != rt || bits(w_add, 9, 5) != rt)
                return false;
            uint32_t sled_start = p + 1u;
            uint32_t sled_end = sled_start;
            while (sled_end < nw && is_b(code[sled_end])) sled_end++;
            if (sled_end - sled_start < 2u) return false;
            uint32_t seen_tgt[32];
            uint32_t nseen = 0u;
            for (uint32_t q = sled_start; q < sled_end; ++q) {
                uint32_t bw = code[q];
                uint32_t tidx = nw;
                int ji = (targets && jumps) ? find_jump_at(jumps, jump_count, base_pc + q * 4u) : -1;
                if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed) {
                    uint32_t tpc = targets[jumps[ji].label].pc;
                    if (tpc >= base_pc && ((tpc - base_pc) & 3u) == 0u) tidx = (tpc - base_pc) / 4u;
                } else {
                    int64_t delta = (int64_t)((int32_t)(bw << 6) >> 6) * 4;
                    if (delta == 0) return false;
                    int64_t dest = (int64_t)q * 4 + delta;
                    if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
                }
                if (tidx >= nw) return false;
                bool dup = false;
                for (uint32_t s = 0; s < nseen; ++s) {
                    if (seen_tgt[s] == tidx) { dup = true; break; }
                }
                if (dup) continue;
                if (nseen < 32u) seen_tgt[nseen++] = tidx;
                if (!reg_dead_strict_rec(e, sec, code, base_pc, nw, tidx, r, ret_dead_mask,
                                         blr_exact, blr_read_mask, is_label,
                                         targets, target_count, jumps, jump_count, dynamic_sp,
                                         visited, steps_left))
                    return false;
            }
            return true;
        }
        if (d.barrier) return false;
        p++;
    }
    return false;
}

static bool compute_blr_gpr_read_mask(EmFn *e, uint32_t *mask_out) {
    *mask_out = 0x1fcu;
    if (!e || !e->f) return false;
    uint32_t mask = 0u;
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        const IrBlock *bb = e->f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_END_APPLY_OP || i->op == IR_ABORT_APPLY_OP) {
                mask |= 0x3u;
                continue;
            }
            if (i->op != IR_APPLY_OP && i->op != IR_TRY_APPLY_OP && i->op != IR_BEGIN_APPLY_OP)
                continue;
            if (i->op == IR_APPLY_OP && em_can_fold_literal_apply(e, i)) continue;
            if (!i->operand_count || !i->operands[0]) return false;
            bool is_direct = i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP;
            const AbiCall *c = em_call_plan(e, i);
            if (!c || !c->sig) return false;
            bool may_blr = (!is_direct) || (c->sig->rep == IR_REP_BLOCK);
            if (!may_blr) continue;
            if (c->is_async || c->resume) return false;
            if (c->results.indirect) mask |= (1u << 8);
            if (c->may_throw && c->status_spot.where == ABI_X && c->status_spot.reg < 32u)
                mask |= (1u << c->status_spot.reg);
            for (uint32_t aj = 0; aj < c->arg_count; ++aj) {
                const AbiArg *a = &c->args[aj];
                if (a->kind == ABI_ARG_CONTEXT) continue;
                if (a->kind == ABI_ARG_BLOCK) { mask |= 1u; continue; }
                for (uint32_t k = 0; k < a->count; ++k) {
                    if (a->spots[k].where != ABI_X) continue;
                    uint8_t rr = a->spots[k].reg;
                    if (rr < 32u) mask |= (1u << rr);
                    if (a->pieces[k].cls == ABI_PAIR && rr + 1u < 32u)
                        mask |= (1u << (rr + 1u));
                }
            }
        }
    }
    *mask_out = mask;
    return true;
}

/* Eliminate pure dead writes to caller-saved scratch (x9..x17) and unused x2..x8. */
static bool pass_dead_scratch(EmFn *e, const MeSec *sec,
                              uint32_t *code, uint32_t base_pc, uint32_t nw,
                              const bool *is_label, const bool *has_reloc,
                              const EmLabelTarget *targets, uint32_t target_count,
                              const EmJumpEntry *jumps, uint32_t jump_count,
                              bool dynamic_sp, Arena *scratch) {
    uint32_t ret_dead_mask = compute_ret_dead_mask(e);
    uint32_t blr_read_mask = 0x1fcu;
    bool blr_exact = compute_blr_gpr_read_mask(e, &blr_read_mask);
    VisitBlock *visited = (ret_dead_mask || blr_exact) ? new_visits(scratch, nw) : NULL;
    bool changed = false;
    for (int iter = 0; iter < 3; ++iter) {
        bool any = false;
        for (uint32_t p = 0; p < nw; ++p) {
            if (has_reloc[p]) continue;
            uint32_t w = code[p];
            if (is_nop(w)) continue;
            if ((w & 0x7fc00000u) == 0x29400000u) {
                uint32_t rt1 = bits(w, 4, 0), rt2 = bits(w, 14, 10), rn = bits(w, 9, 5);
                bool safe_addr = (rn == 31u);
                if (!safe_addr && rn < 29u && bits(w, 31, 31)) {
                    /* Also allow dropping dead 64-bit `ldp x9..17, x9..17, [rn, #off]` if the exact
                     * same 16-byte range is unconditionally loaded later in this same BB before rn changes. */
                    int64_t off_a = (int64_t)((int32_t)(w << 10) >> 25) * 8;
                    uint64_t rnm = UINT64_C(1) << rn;
                    bool lo_seen = false, hi_seen = false;
                    for (uint32_t q = p + 1u, seen_q = 0u; q < nw && seen_q < 24u; ++q) {
                        if (is_label && is_label[q]) break;
                        uint32_t wq = code[q];
                        if (is_nop(wq)) continue;
                        seen_q++;
                        if (is_any_branch_or_term(wq)) break;
                        InsnDesc dq = describe_insn(wq, dynamic_sp);
                        if (dq.barrier || (dq.gpr_write & rnm)) break;
                        if (dq.mem_store && !(dq.mem_known && dq.mem_base_sp)) break;
                        if ((wq & 0xffc00000u) == 0x6d400000u && bits(wq, 9, 5) == rn) {
                            int64_t oq = (int64_t)((int32_t)(wq << 10) >> 25) * 8;
                            if (oq == off_a) { lo_seen = true; hi_seen = true; break; }
                        } else if ((wq & 0xffc00000u) == 0xfd400000u && bits(wq, 9, 5) == rn) {
                            int64_t oq = (int64_t)bits(wq, 21, 10) * 8;
                            if (oq == off_a) lo_seen = true;
                            if (oq == off_a + 8) hi_seen = true;
                            if (lo_seen && hi_seen) break;
                        }
                    }
                    safe_addr = (lo_seen && hi_seen);
                }
                if (safe_addr && rt1 >= 9u && rt1 <= 17u && rt2 >= 9u && rt2 <= 17u &&
                    reg_dead_from(code, base_pc, nw, p + 1u, rt1, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0) &&
                    reg_dead_from(code, base_pc, nw, p + 1u, rt2, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[p] = NOP_WORD;
                    any = true;
                    changed = true;
                }
                continue;
            }
            uint32_t rd = 31u;
            bool is_pure_scratch = false;
            bool sf = false;
            uint32_t rm = 0, hw = 0, imm = 0, cond = 0;
            if (is_mov_reg(w, &sf, &rd, &rm)) {
                is_pure_scratch = true;
            } else if (is_movz_any(w, &sf, &rd, &hw, &imm) ||
                       is_movn_any(w, &sf, &rd, &hw, &imm) ||
                       is_movk_any(w, &sf, &rd, &hw, &imm)) {
                is_pure_scratch = true;
            } else if ((w & 0x7f8003e0u) == 0x320003e0u) {
                rd = bits(w, 4, 0);
                is_pure_scratch = true;
            } else if (is_cset(w, &rd, &cond)) {
                is_pure_scratch = true;
            } else if (((w & 0xff800000u) == 0x91000000u || (w & 0xff800000u) == 0xd1000000u) &&
                       bits(w, 9, 5) == 31u) {
                rd = bits(w, 4, 0);
                is_pure_scratch = true;
            } else if ((w & 0x3f800000u) == 0x39000000u && bits(w, 23, 22) == 1u &&
                       bits(w, 9, 5) == 31u) {
                rd = bits(w, 4, 0);
                is_pure_scratch = true;
            }
            if (!is_pure_scratch) continue;
            if (rd >= 9u && rd <= 17u) {
                if (reg_dead_from(code, base_pc, nw, p + 1u, rd, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[p] = NOP_WORD;
                    any = true;
                    changed = true;
                }
            } else if (rd >= 2u && rd <= 8u && visited) {
                reset_visits(visited, nw);
                uint32_t steps = 256u;
                if (reg_dead_strict_rec(e, sec, code, base_pc, nw, p + 1u, rd, ret_dead_mask,
                                        blr_exact, blr_read_mask, is_label,
                                        targets, target_count, jumps, jump_count, dynamic_sp,
                                        visited, &steps)) {
                    code[p] = NOP_WORD;
                    any = true;
                    changed = true;
                }
            }
        }
        if (!any) break;
    }
    return changed;
}

/* Decode unsigned-offset 32/64-bit GPR or 32/64/128-bit FP/SIMD load/store. */
static bool decode_ldst_uimm_pair(uint32_t w, bool *is_fp_out, bool *is_load_out,
                                  uint32_t *sz_log2_out, uint32_t *rt_out,
                                  uint32_t *rn_out, int64_t *off_out) {
    if ((w & 0x3b000000u) != 0x39000000u) return false;
    bool fp = bits(w, 26, 26) != 0u;
    uint32_t sz_bits = bits(w, 31, 30);
    uint32_t opc = bits(w, 23, 22);
    uint32_t sz_log2 = 0u;
    bool is_load = false;
    if (!fp) {
        if ((sz_bits != 2u && sz_bits != 3u) || opc > 1u) return false;
        sz_log2 = sz_bits;
        is_load = (opc == 1u);
    } else if (sz_bits == 0u && (opc == 2u || opc == 3u)) {
        sz_log2 = 4u;
        is_load = (opc == 3u);
    } else if ((sz_bits == 2u || sz_bits == 3u) && opc <= 1u) {
        sz_log2 = sz_bits;
        is_load = (opc == 1u);
    } else {
        return false;
    }
    if (is_fp_out) *is_fp_out = fp;
    if (is_load_out) *is_load_out = is_load;
    if (sz_log2_out) *sz_log2_out = sz_log2;
    if (rt_out) *rt_out = bits(w, 4, 0);
    if (rn_out) *rn_out = bits(w, 9, 5);
    if (off_out) *off_out = (int64_t)bits(w, 21, 10) * (INT64_C(1) << sz_log2);
    return true;
}

static bool uimm_pair_disjoint(uint32_t rn_a, int64_t off_a, uint32_t sz_a,
                               uint32_t w_b, const InsnDesc *db) {
    if (!db->mem_load && !db->mem_store) return true;
    if ((w_b & 0x3b000000u) == 0x39000000u && bits(w_b, 9, 5) == rn_a) {
        bool fp = bits(w_b, 26, 26) != 0u;
        uint32_t sz_bits = bits(w_b, 31, 30);
        uint32_t opc = bits(w_b, 23, 22);
        uint32_t bsz = 0u;
        if (!fp) {
            bsz = 1u << sz_bits;
        } else if (opc < 2u) {
            bsz = 1u << sz_bits;
        } else if (sz_bits == 0u) {
            bsz = 16u;
        } else {
            return false;
        }
        int64_t bo = (int64_t)bits(w_b, 21, 10) * (int64_t)bsz;
        return (off_a + (int64_t)sz_a <= bo) || (bo + (int64_t)bsz <= off_a);
    }
    return false;
}

/* Canonicalize straight-line GPR base copies (`mov xD, xS`), constant offsets (`add/sub xD, xS, #imm`),
 * and dead post-index writebacks (`ldr/str rT, [xB], #simm9`) so `pass_pair_ldst_window` pairs
 * adjacent accesses into `ldp`/`stp` and dead address-temp copies vanish. */
static void pass_canon_base_aliases(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                    const bool *is_label, const bool *has_reloc,
                                    const EmLabelTarget *targets, uint32_t target_count,
                                    const EmJumpEntry *jumps, uint32_t jump_count,
                                    bool dynamic_sp) {
    uint32_t i = 0u;
    while (i < nw) {
        while (i < nw && (has_reloc[i] || is_any_branch_or_term(code[i]) || is_adr(code[i])))
            i++;
        uint32_t start = i;
        while (i < nw && (i == start || !is_label[i]) && !has_reloc[i] &&
               !is_any_branch_or_term(code[i]) && !is_adr(code[i]))
            i++;
        uint32_t end = i;
        if (end - start < 2u) continue;

        uint32_t base_of[32];
        int64_t off_of[32];
        uint32_t def_idx[32];
        uint32_t post_orig_base[32];
        int64_t post_orig_off[32];
        for (int r = 0; r < 32; ++r) {
            base_of[r] = 31u;
            off_of[r] = 0;
            def_idx[r] = UINT32_MAX;
            post_orig_base[r] = 31u;
            post_orig_off[r] = 0;
        }
        bool changed = false;

        for (uint32_t p = start; p < end; ++p) {
            uint32_t w = code[p];
            if (is_nop(w)) continue;
            InsnDesc d = describe_insn(w, dynamic_sp);
            if (d.barrier) {
                for (int r = 0; r < 32; ++r) {
                    base_of[r] = 31u;
                    off_of[r] = 0;
                    def_idx[r] = UINT32_MAX;
                }
                continue;
            }
            bool m64 = false;
            uint32_t mrd = 0u, mrs = 0u;
            if (is_mov_reg(w, &m64, &mrd, &mrs) && m64 && mrd < 29u && mrs < 29u && mrd != mrs) {
                uint32_t cb = (base_of[mrs] < 29u) ? base_of[mrs] : mrs;
                int64_t co = (base_of[mrs] < 29u) ? off_of[mrs] : 0;
                for (int k = 0; k < 29; ++k) {
                    if (base_of[k] == mrd) { base_of[k] = 31u; off_of[k] = 0; }
                }
                if (cb != mrd) {
                    base_of[mrd] = cb;
                    off_of[mrd] = co;
                    def_idx[mrd] = p;
                } else {
                    base_of[mrd] = 31u;
                    off_of[mrd] = 0;
                    def_idx[mrd] = UINT32_MAX;
                }
                continue;
            }
            if (((w & 0xff800000u) == 0x91000000u || (w & 0xff800000u) == 0xd1000000u)) {
                uint32_t ard = bits(w, 4, 0), arn = bits(w, 9, 5);
                if (ard < 29u && arn < 29u && ard != arn) {
                    int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
                    if ((w & 0x40000000u) != 0u) imm = -imm;
                    uint32_t cb = (base_of[arn] < 29u) ? base_of[arn] : arn;
                    int64_t co = ((base_of[arn] < 29u) ? off_of[arn] : 0) + imm;
                    for (int k = 0; k < 29; ++k) {
                        if (base_of[k] == ard) { base_of[k] = 31u; off_of[k] = 0; }
                    }
                    if (cb != ard) {
                        base_of[ard] = cb;
                        off_of[ard] = co;
                        def_idx[ard] = p;
                    } else {
                        base_of[ard] = 31u;
                        off_of[ard] = 0;
                        def_idx[ard] = UINT32_MAX;
                    }
                    continue;
                }
            }
            bool fp = false, ld = false;
            uint32_t sz_log2 = 0u, rt = 0u, rn = 0u;
            int64_t uoff = 0;
            if (decode_ldst_uimm_pair(w, &fp, &ld, &sz_log2, &rt, &rn, &uoff)) {
                if (rn < 29u && base_of[rn] < 29u && base_of[rn] != rn) {
                    int64_t noff = uoff + off_of[rn];
                    int64_t sz = INT64_C(1) << sz_log2;
                    if (noff >= 0 && (noff & (sz - 1)) == 0 && (noff >> sz_log2) <= 0xfff) {
                        code[p] = (w & ~((0xfffu << 10) | (0x1fu << 5))) |
                                  ((uint32_t)(noff >> sz_log2) << 10) | (base_of[rn] << 5);
                        changed = true;
                    }
                }
                if (ld && !fp && rt < 29u) {
                    base_of[rt] = 31u;
                    off_of[rt] = 0;
                    def_idx[rt] = UINT32_MAX;
                    for (int k = 0; k < 29; ++k) {
                        if (base_of[k] == rt) { base_of[k] = 31u; off_of[k] = 0; }
                    }
                }
                continue;
            }
            /* GPR register-offset load/store (option=011 LSL): rewrite zero-offset base copy. */
            if ((w & 0x3b20fc00u) == 0x38206800u) {
                uint32_t rrn = bits(w, 9, 5), rrm = bits(w, 20, 16), rrt = bits(w, 4, 0);
                if (rrn < 29u && base_of[rrn] < 29u && off_of[rrn] == 0 && base_of[rrn] != rrm) {
                    code[p] = (w & ~(0x1fu << 5)) | (base_of[rrn] << 5);
                    changed = true;
                }
                if (bits(w, 23, 22) != 0u && rrt < 29u) {
                    base_of[rrt] = 31u;
                    off_of[rrt] = 0;
                    def_idx[rrt] = UINT32_MAX;
                    for (int k = 0; k < 29; ++k) {
                        if (base_of[k] == rrt) { base_of[k] = 31u; off_of[k] = 0; }
                    }
                }
                continue;
            }
            /* Post-index 64-bit GPR ldr/str rT, [xB], #simm9: track updated offset and remember
             * original base so a dead writeback can be folded back to unsigned-offset. */
            if ((w & 0xffa00c00u) == 0xf8000400u) {
                uint32_t opc = bits(w, 23, 22);
                uint32_t prt = bits(w, 4, 0), prn = bits(w, 9, 5);
                if ((opc == 0u || opc == 1u) && prn < 29u && prt != prn) {
                    int64_t simm9 = (int64_t)((int32_t)(w << 11) >> 23);
                    uint32_t cb = (base_of[prn] < 29u) ? base_of[prn] : prn;
                    int64_t old_off = (base_of[prn] < 29u) ? off_of[prn] : 0;
                    for (int k = 0; k < 29; ++k) {
                        if (base_of[k] == prn) { base_of[k] = 31u; off_of[k] = 0; }
                    }
                    if (opc == 1u && prt < 29u) {
                        base_of[prt] = 31u;
                        off_of[prt] = 0;
                        def_idx[prt] = UINT32_MAX;
                        for (int k = 0; k < 29; ++k) {
                            if (base_of[k] == prt) { base_of[k] = 31u; off_of[k] = 0; }
                        }
                    }
                    if (cb != prn && cb != prt && old_off >= 0 && (old_off & 7) == 0 &&
                        (old_off >> 3) <= 0xfff) {
                        base_of[prn] = cb;
                        off_of[prn] = old_off + simm9;
                        post_orig_base[prn] = cb;
                        post_orig_off[prn] = old_off;
                        def_idx[prn] = p;
                    } else {
                        base_of[prn] = 31u;
                        off_of[prn] = 0;
                        def_idx[prn] = UINT32_MAX;
                    }
                    continue;
                }
            }
            if (d.gpr_write) {
                for (int r = 0; r < 29; ++r) {
                    if (d.gpr_write & (UINT64_C(1) << r)) {
                        base_of[r] = 31u;
                        off_of[r] = 0;
                        def_idx[r] = UINT32_MAX;
                    }
                }
                for (int k = 0; k < 29; ++k) {
                    if (base_of[k] < 29u && (d.gpr_write & (UINT64_C(1) << base_of[k]))) {
                        base_of[k] = 31u;
                        off_of[k] = 0;
                    }
                }
            }
        }

        if (!changed) continue;
        /* Drop now-dead `mov`/`add/sub` copies, then fold now-dead post-index writebacks back to
         * plain unsigned-offset loads/stores so `pass_pair_ldst_window` pairs them into `ldp`/`stp`. */
        for (int pass = 0; pass < 2; ++pass) {
            for (uint32_t p = end; p > start;) {
                p--;
                uint32_t w = code[p];
                if (is_nop(w)) continue;
                bool m64 = false;
                uint32_t rd = 0u, rs = 0u;
                bool is_alias_def = (is_mov_reg(w, &m64, &rd, &rs) && m64 && rd < 29u && rs < 29u) ||
                                    (((w & 0xff800000u) == 0x91000000u || (w & 0xff800000u) == 0xd1000000u) &&
                                     bits(w, 4, 0) < 29u && bits(w, 9, 5) < 29u && bits(w, 4, 0) != bits(w, 9, 5));
                if (is_alias_def) {
                    rd = bits(w, 4, 0);
                    if (reg_dead_from(code, base_pc, nw, p + 1u, rd, is_label,
                                      targets, target_count, jumps, jump_count, dynamic_sp, 0))
                        code[p] = NOP_WORD;
                } else if (pass == 1 && (w & 0xffa00c00u) == 0xf8000400u) {
                    uint32_t opc = bits(w, 23, 22), prt = bits(w, 4, 0), prn = bits(w, 9, 5);
                    if ((opc == 0u || opc == 1u) && prn < 29u && prt != prn &&
                        def_idx[prn] == p && post_orig_base[prn] < 29u &&
                        reg_dead_from(code, base_pc, nw, p + 1u, prn, is_label,
                                      targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                        uint32_t uopc = (opc == 1u) ? 0xf9400000u : 0xf9000000u;
                        code[p] = uopc | ((uint32_t)(post_orig_off[prn] >> 3) << 10) |
                                  (post_orig_base[prn] << 5) | prt;
                    }
                }
            }
        }
    }
}

/* Eliminate exact duplicate `cmp`/`cmn` instructions within a straight-line BB and fuse
 * consecutive `b.cc1 L; b.cc2 L` branches targeting the same label into one combined condition. */
static void pass_dedup_cmp_branches(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                    const bool *is_br_target, const bool *has_reloc,
                                    const EmLabelTarget *targets, uint32_t target_count,
                                    EmJumpEntry *jumps, uint32_t *jump_count_p,
                                    bool dynamic_sp) {
    uint32_t last_cmp = 0u;
    uint64_t last_rmask = 0u;
    for (uint32_t i = 0u; i < nw; ++i) {
        if (is_br_target[i] || has_reloc[i]) {
            last_cmp = 0u;
            last_rmask = 0u;
            if (has_reloc[i]) continue;
        }
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if (is_bcond(w)) continue;
        if (is_b(w) || is_bl(w) || is_br(w) || is_ret(w) || is_brk(w) || is_cb(w) || is_tb(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            last_cmp = 0u;
            last_rmask = 0u;
            continue;
        }
        bool is_cmp_imm = ((w & 0x7f80001fu) == 0x7100001fu || (w & 0x7f80001fu) == 0x3100001fu);
        bool is_cmp_reg = ((w & 0x7fe0001fu) == 0x6b00001fu || (w & 0x7fe0001fu) == 0x2b00001fu);
        if (is_cmp_imm || is_cmp_reg) {
            if (last_cmp != 0u && w == last_cmp) {
                code[i] = NOP_WORD;
                continue;
            }
            last_cmp = w;
            uint32_t rn = bits(w, 9, 5);
            last_rmask = (rn < 31u) ? (UINT64_C(1) << rn) : 0u;
            if (is_cmp_reg) {
                uint32_t rm = bits(w, 20, 16);
                if (rm < 31u) last_rmask |= UINT64_C(1) << rm;
            }
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier || d.writes_nzcv || (d.gpr_write & last_rmask)) {
            last_cmp = 0u;
            last_rmask = 0u;
        }
    }
    uint32_t jump_count = *jump_count_p;
    bool fused = false;
    for (uint32_t i = 0u; i + 1u < nw; ++i) {
        if (has_reloc[i] || !is_bcond(code[i])) continue;
        int j1 = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        if (j1 < 0 || jumps[j1].label >= target_count || !targets[jumps[j1].label].placed) continue;
        uint32_t k = i + 1u;
        while (k < nw && is_nop(code[k]) && !is_br_target[k]) k++;
        if (k >= nw || is_br_target[k] || has_reloc[k] || !is_bcond(code[k])) continue;
        int j2 = find_jump_at(jumps, jump_count, base_pc + k * 4u);
        if (j2 < 0 || jumps[j2].label != jumps[j1].label) continue;
        uint32_t c1 = bits(code[i], 3, 0), c2 = bits(code[k], 3, 0);
        uint32_t lo = c1 < c2 ? c1 : c2, hi = c1 < c2 ? c2 : c1;
        uint32_t new_w = 0u;
        uint32_t new_kind = EM_JUMP_BCOND;
        if (c1 == c2) new_w = encode_bcond(c1);
        else if (lo == 0u && hi == 11u) new_w = encode_bcond(13u); /* eq|lt -> le */
        else if (lo == 0u && hi == 12u) new_w = encode_bcond(10u); /* eq|gt -> ge */
        else if (lo == 0u && hi == 3u)  new_w = encode_bcond(9u);  /* eq|lo -> ls */
        else if (lo == 0u && hi == 8u)  new_w = encode_bcond(2u);  /* eq|hi -> hs */
        else if (lo == 0u && hi == 1u) { new_w = 0x14000000u; new_kind = EM_JUMP_B; }
        else continue;
        code[i] = new_w;
        jumps[j1].kind = (uint8_t)new_kind;
        code[k] = NOP_WORD;
        jumps[j2].label = UINT32_MAX;
        fused = true;
    }
    if (fused) {
        uint32_t out = 0u;
        for (uint32_t j = 0u; j < jump_count; ++j) {
            if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
        }
        *jump_count_p = out;
        jump_count = out;
    }
    /* Drop redundant `and r1, rS, rM; mov r2, rS; cmp r1, #0; ccmp r2, #0, #4, eq; b.ne L`
     * immediately following an identical proven-false `cmp r1, #0; ccmp r2, #0, #4, eq; b.ne`. */
    bool ccmp_changed = false;
    bool have_pair = false;
    uint32_t pr1 = 31u, pr2 = 31u, ps = 31u, pm = 31u;
    uint64_t pmask = 0u;
    for (uint32_t i = 0u; i + 2u < nw; ++i) {
        if (is_br_target[i] || has_reloc[i]) {
            have_pair = false;
            if (has_reloc[i]) continue;
        }
        uint32_t w0 = code[i];
        if (is_nop(w0)) continue;
        if (have_pair && i + 4u < nw &&
            !is_br_target[i + 1u] && !is_br_target[i + 2u] &&
            !is_br_target[i + 3u] && !is_br_target[i + 4u] &&
            !has_reloc[i + 1u] && !has_reloc[i + 2u] &&
            !has_reloc[i + 3u] && !has_reloc[i + 4u]) {
            uint32_t w_and = code[i], w_mov = code[i + 1u];
            uint32_t w_cmp = code[i + 2u], w_ccmp = code[i + 3u], w_br = code[i + 4u];
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            bool and_ok = (w_and & 0xffe0fc00u) == 0x8a000000u &&
                          bits(w_and, 4, 0) == pr1 &&
                          ((bits(w_and, 9, 5) == ps && bits(w_and, 20, 16) == pm) ||
                           (bits(w_and, 9, 5) == pm && bits(w_and, 20, 16) == ps));
            bool mov_ok = is_mov_reg(w_mov, &m64, &mrd, &mrn) && m64 && mrd == pr2 && mrn == ps;
            bool cmp_ok = w_cmp == (0xf100001fu | (pr1 << 5));
            bool ccmp_ok = w_ccmp == (0xfa400804u | (pr2 << 5));
            bool br_ok = is_bcond(w_br) && bits(w_br, 3, 0) == 1u; /* b.ne */
            if (and_ok && mov_ok && cmp_ok && ccmp_ok && br_ok) {
                int j_drop = find_jump_at(jumps, jump_count, base_pc + (i + 4u) * 4u);
                if (j_drop >= 0) {
                    /* Verify NZCV is dead (or overwritten before read) after the dropped b.ne. */
                    bool nzcv_dead = false;
                    for (uint32_t q = i + 5u; q < nw && q <= i + 16u; ++q) {
                        uint32_t wq = code[q];
                        if (is_nop(wq)) continue;
                        if (is_bl(wq) || is_ret(wq) || is_brk(wq) ||
                            (wq & 0xfffffc1fu) == 0xd63f0000u) {
                            nzcv_dead = true;
                            break;
                        }
                        if (is_bcond(wq)) break;
                        InsnDesc dq = describe_insn(wq, dynamic_sp);
                        if (dq.reads_nzcv) break;
                        if (dq.writes_nzcv) { nzcv_dead = true; break; }
                        if (dq.barrier) break;
                    }
                    code[i + 4u] = NOP_WORD;
                    jumps[j_drop].label = UINT32_MAX;
                    code[i] = NOP_WORD;
                    code[i + 1u] = NOP_WORD;
                    if (nzcv_dead) {
                        code[i + 2u] = NOP_WORD;
                        code[i + 3u] = NOP_WORD;
                    }
                    ccmp_changed = true;
                    i += 4u;
                    continue;
                }
            }
        }
        if ((w0 & 0xfffffc1fu) == 0xf100001fu &&
            !is_br_target[i + 1u] && !is_br_target[i + 2u] &&
            !has_reloc[i + 1u] && !has_reloc[i + 2u]) {
            uint32_t r1 = bits(w0, 9, 5);
            uint32_t w1 = code[i + 1u], w2 = code[i + 2u];
            if (r1 < 29u && (w1 & 0xfffffc1fu) == 0xfa400804u &&
                is_bcond(w2) && bits(w2, 3, 0) == 1u) {
                uint32_t r2 = bits(w1, 9, 5);
                if (r2 < 29u && r1 != r2) {
                    /* Look back up to 4 insns for `and r1, rS, rM` and `mov r2, rS` in either order. */
                    uint32_t and_rn = 31u, and_rm = 31u, r2_src = r2;
                    bool got_and = false, got_r2 = false;
                    for (uint32_t b = 1u; b <= 4u && i >= b; ++b) {
                        uint32_t kb = i - b;
                        if (is_br_target[kb + 1u] || has_reloc[kb]) break;
                        uint32_t wb = code[kb];
                        if (is_nop(wb)) continue;
                        bool m64 = false;
                        uint32_t mrd = 0u, mrn = 0u;
                        if (!got_r2 && is_mov_reg(wb, &m64, &mrd, &mrn) && m64 && mrd == r2 && mrn < 29u) {
                            if (got_and && (mrd == and_rn || mrd == and_rm)) break;
                            r2_src = mrn;
                            got_r2 = true;
                            if (got_and) break;
                            continue;
                        }
                        if (!got_and && (wb & 0xffe0fc00u) == 0x8a000000u && bits(wb, 4, 0) == r1) {
                            uint32_t rn = bits(wb, 9, 5), rm = bits(wb, 20, 16);
                            if (rn < 29u && rm < 29u) {
                                if (got_r2 && (r1 == r2_src)) break;
                                and_rn = rn;
                                and_rm = rm;
                                got_and = true;
                                if (got_r2) break;
                                continue;
                            }
                            break;
                        }
                        InsnDesc db = describe_insn(wb, dynamic_sp);
                        if (db.barrier) break;
                        if (!got_and && (db.gpr_write & (UINT64_C(1) << r1))) break;
                        if (!got_r2 && (db.gpr_write & (UINT64_C(1) << r2))) break;
                        if (got_and && (db.gpr_write & ((UINT64_C(1) << and_rn) | (UINT64_C(1) << and_rm)))) break;
                        if (got_r2 && (db.gpr_write & (UINT64_C(1) << r2_src))) break;
                    }
                    uint32_t fs = 31u, fm = 31u;
                    if (got_and && r2_src < 29u) {
                        if (and_rn == r2_src) { fs = and_rn; fm = and_rm; }
                        else if (and_rm == r2_src) { fs = and_rm; fm = and_rn; }
                    }
                    if (fs < 29u && fm < 29u) {
                        have_pair = true;
                        pr1 = r1; pr2 = r2; ps = fs; pm = fm;
                        pmask = (UINT64_C(1) << r1) | (UINT64_C(1) << r2) |
                                (UINT64_C(1) << fs) | (UINT64_C(1) << fm);
                        i += 2u;
                        continue;
                    }
                }
            }
        }
        InsnDesc d = describe_insn(w0, dynamic_sp);
        if (d.barrier || (d.gpr_write & pmask)) have_pair = false;
    }
    if (ccmp_changed) {
        uint32_t out = 0u;
        for (uint32_t j = 0u; j < jump_count; ++j) {
            if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
        }
        *jump_count_p = out;
    }
}

/* Pair adjacent and near-adjacent same-base 32/64-bit GPR and 32/64/128-bit FP/SIMD
 * unsigned-offset ldr/str instructions within straight-line basic blocks into ldp/stp. */
static void pass_fold_fmov_store(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                 const bool *is_label, const bool *has_reloc,
                                 const EmLabelTarget *targets, uint32_t target_count,
                                 const EmJumpEntry *jumps, uint32_t jump_count,
                                 bool dynamic_sp) {
    struct {
        bool valid, is64, used_store, used_other;
        uint8_t fpr;
        uint32_t fmov_idx;
    } fm[32];
    memset(fm, 0, sizeof(fm));
    for (uint32_t i = 0; i < nw; ++i) {
        if (is_label[i] || has_reloc[i]) {
            memset(fm, 0, sizeof(fm));
            if (has_reloc[i]) continue;
        }
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if (is_any_branch_or_term(w) || is_adr(w)) {
            for (uint32_t r = 0; r < 31u; ++r) {
                if (fm[r].valid && fm[r].used_store && !fm[r].used_other &&
                    reg_dead_from(code, base_pc, nw, i, r, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0))
                    code[fm[r].fmov_idx] = NOP_WORD;
            }
            memset(fm, 0, sizeof(fm));
            continue;
        }
        bool is_fmov64 = (w & 0xfffffc00u) == 0x9e660000u; /* fmov xD, dN */
        bool is_fmov32 = (w & 0xfffffc00u) == 0x1e260000u; /* fmov wD, sN */
        if (is_fmov64 || is_fmov32) {
            uint32_t rd = bits(w, 4, 0), fn = bits(w, 9, 5);
            if (rd < 31u) {
                if (fm[rd].valid && fm[rd].used_store && !fm[rd].used_other)
                    code[fm[rd].fmov_idx] = NOP_WORD;
                fm[rd].valid = true;
                fm[rd].is64 = is_fmov64;
                fm[rd].used_store = false;
                fm[rd].used_other = false;
                fm[rd].fpr = (uint8_t)fn;
                fm[rd].fmov_idx = i;
            }
            continue;
        }
        bool is_str64 = (w & 0xffc00000u) == 0xf9000000u;
        bool is_str32 = (w & 0xffc00000u) == 0xb9000000u;
        if (is_str64 || is_str32) {
            uint32_t rt = bits(w, 4, 0), rn = bits(w, 9, 5);
            if (rt < 31u && rn != rt && fm[rt].valid && fm[rt].is64 == is_str64) {
                uint32_t op = is_str64 ? 0xfd000000u : 0xbd000000u;
                code[i] = op | (w & 0x003fffe0u) | (uint32_t)fm[rt].fpr;
                fm[rt].used_store = true;
                if (rn < 31u && fm[rn].valid) fm[rn].used_other = true;
                continue;
            }
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier) {
            memset(fm, 0, sizeof(fm));
            continue;
        }
        for (uint32_t r = 0; r < 31u; ++r) {
            if (!fm[r].valid) continue;
            if (d.gpr_read & (UINT64_C(1) << r)) fm[r].used_other = true;
            if (d.gpr_write & (UINT64_C(1) << r)) {
                if (fm[r].used_store && !fm[r].used_other)
                    code[fm[r].fmov_idx] = NOP_WORD;
                fm[r].valid = false;
            } else if (d.fpr_write & (1u << fm[r].fpr)) {
                if (fm[r].used_store && !fm[r].used_other &&
                    reg_dead_from(code, base_pc, nw, i + 1u, r, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0))
                    code[fm[r].fmov_idx] = NOP_WORD;
                fm[r].valid = false;
            }
        }
    }
}

/* Only the final pairing pass may change the base of a stack access.
 * Prove the fixed distance from the frame pointer to the stack pointer,
 * including the entire body. A teardown can only lead to a return. */
static uint32_t pair_frame_bias(const EmFn *e, const uint32_t *setup,
                                const uint32_t *code, uint32_t nw) {
    if (e->frame != EM_SYNC || !e->plan || e->plan->base != 29 || e->plan->frameless ||
        e->plan->dynamic_sp || e->plan->frame_bytes <= 256u ||
        setup[0] != 0xa9bf7bfdu || setup[1] != 0x910003fdu ||
        (setup[2] & 0xffc003ffu) != 0xd10003ffu ||
        bits(setup[2], 21, 10) != e->plan->frame_bytes) return 0;
    for (uint32_t k = 0; k < nw; ++k) {
        uint32_t w = code[k];
        if (w == 0x910003bfu) {
            while (++k < nw && is_nop(code[k])) {}
            if (k == nw || code[k] != 0xa8c17bfdu) return 0;
            while (++k < nw && is_nop(code[k])) {}
            if (k == nw || code[k] != 0xd65f03c0u) return 0;
            continue;
        }
        if (is_any_branch_or_term(w) || (w & 0xfffffc1fu) == 0xd63f0000u) continue;
        if ((is_adr(w) || is_adrp(w)) && bits(w, 4, 0) != 29u) continue;
        InsnDesc d = describe_insn(w, false);
        if (d.barrier || d.writes_sp || (d.gpr_write & (UINT64_C(1) << 29))) return 0;
    }
    return e->plan->frame_bytes;
}

static void pass_pair_ldst_window(uint32_t *code, uint32_t nw,
                                  const bool *is_label, const bool *has_reloc,
                                  bool dynamic_sp, uint32_t bias) {
    uint32_t i = 0u;
    while (i < nw) {
        while (i < nw && (has_reloc[i] || is_any_branch_or_term(code[i]) || is_adr(code[i])))
            i++;
        uint32_t start = i;
        while (i < nw && (i == start || !is_label[i]) && !has_reloc[i] &&
               !is_any_branch_or_term(code[i]) && !is_adr(code[i]))
            i++;
        uint32_t end = i;
        if (end - start < 2u) continue;
        for (uint32_t a = start; a < end; ++a) {
            uint32_t wa = code[a];
            if (is_nop(wa)) continue;
            bool afp = false, ald = false;
            uint32_t asz_log2 = 0, rt1 = 0, rn = 0;
            int64_t off1 = 0;
            if (!decode_ldst_uimm_pair(wa, &afp, &ald, &asz_log2, &rt1, &rn, &off1)) continue;
            if (!afp && ald && rt1 == 31u) continue;
            InsnDesc da = describe_insn(wa, dynamic_sp);
            if (da.barrier) continue;
            int64_t elem = INT64_C(1) << asz_log2;
            uint64_t rn_mask = (rn < 31u) ? (UINT64_C(1) << rn) : 0u;
            uint32_t seen_non_nop = 0u;
            for (uint32_t b = a + 1u; b < end && seen_non_nop < 16u; ++b) {
                uint32_t wb = code[b];
                if (is_nop(wb)) continue;
                seen_non_nop++;
                bool bfp = false, bld = false;
                uint32_t bsz_log2 = 0, rt2 = 0, rn2 = 0;
                int64_t off2 = 0;
                if (!decode_ldst_uimm_pair(wb, &bfp, &bld, &bsz_log2, &rt2, &rn2, &off2)) continue;
                if (bfp != afp || bsz_log2 != asz_log2 || bld != ald || rn2 != rn) continue;
                if (ald && (rt1 == rt2 || (!afp && (rt2 == 31u || rt1 == rn || rt2 == rn)))) continue;
                int64_t lo = off1 < off2 ? off1 : off2;
                int64_t hi = off1 < off2 ? off2 : off1;
                if (hi - lo != elem || lo < 0) continue;
                uint32_t base = rn;
                if (!em_a64_pair_off_ok(asz_log2, lo)) {
                    if (rn != 31u || hi + elem > bias || !em_a64_pair_off_ok(asz_log2, lo - bias))
                        continue;
                    base = 29u;
                    lo -= bias;
                }
                InsnDesc db = describe_insn(wb, dynamic_sp);
                if (db.barrier) continue;
                uint64_t rt1_mask = (!afp && rt1 == 31u) ? 0u : (UINT64_C(1) << rt1);
                uint64_t rt2_mask = (!afp && rt2 == 31u) ? 0u : (UINT64_C(1) << rt2);
                /* Option 1: hoist b up to immediately after a (emit pair at a, NOP b). */
                bool can_hoist = true;
                for (uint32_t k = a + 1u; k < b; ++k) {
                    uint32_t wk = code[k];
                    if (is_nop(wk)) continue;
                    InsnDesc dk = describe_insn(wk, dynamic_sp);
                    if (dk.barrier || dk.writes_sp || (rn_mask && (dk.gpr_write & rn_mask))) {
                        can_hoist = false;
                        break;
                    }
                    uint64_t k_r = afp ? dk.fpr_read : dk.gpr_read;
                    uint64_t k_w = afp ? dk.fpr_write : dk.gpr_write;
                    if (ald) {
                        if ((k_r | k_w) & rt2_mask) { can_hoist = false; break; }
                        if (dk.mem_store && mem_may_alias(&db, &dk) &&
                            !uimm_pair_disjoint(rn, off2, (uint32_t)elem, wk, &dk)) {
                            can_hoist = false;
                            break;
                        }
                        if (db.may_trap && (dk.may_trap || dk.mem_store)) { can_hoist = false; break; }
                    } else {
                        if (k_w & rt2_mask) { can_hoist = false; break; }
                        if ((dk.mem_load || dk.mem_store) && mem_may_alias(&db, &dk) &&
                            !uimm_pair_disjoint(rn, off2, (uint32_t)elem, wk, &dk)) {
                            can_hoist = false;
                            break;
                        }
                        if (db.may_trap && (dk.may_trap || dk.mem_store)) { can_hoist = false; break; }
                    }
                }
                /* Option 2: sink a down to immediately before b (NOP a, emit pair at b). */
                bool can_sink = false;
                if (!can_hoist) {
                    can_sink = true;
                    for (uint32_t k = a + 1u; k < b; ++k) {
                        uint32_t wk = code[k];
                        if (is_nop(wk)) continue;
                        InsnDesc dk = describe_insn(wk, dynamic_sp);
                        if (dk.barrier || dk.writes_sp || (rn_mask && (dk.gpr_write & rn_mask))) {
                            can_sink = false;
                            break;
                        }
                        uint64_t k_r = afp ? dk.fpr_read : dk.gpr_read;
                        uint64_t k_w = afp ? dk.fpr_write : dk.gpr_write;
                        if (ald) {
                            if ((k_r | k_w) & rt1_mask) { can_sink = false; break; }
                            if (dk.mem_store && mem_may_alias(&da, &dk) &&
                                !uimm_pair_disjoint(rn, off1, (uint32_t)elem, wk, &dk)) {
                                can_sink = false;
                                break;
                            }
                            if (da.may_trap && (dk.may_trap || dk.mem_store)) { can_sink = false; break; }
                        } else {
                            if (k_w & rt1_mask) { can_sink = false; break; }
                            if ((dk.mem_load || dk.mem_store) && mem_may_alias(&da, &dk) &&
                                !uimm_pair_disjoint(rn, off1, (uint32_t)elem, wk, &dk)) {
                                can_sink = false;
                                break;
                            }
                            if (da.may_trap && (dk.may_trap || dk.mem_store)) { can_sink = false; break; }
                        }
                    }
                }
                if (can_hoist || can_sink) {
                    uint32_t prt1 = off1 < off2 ? rt1 : rt2;
                    uint32_t prt2 = off1 < off2 ? rt2 : rt1;
                    uint32_t pair_w = 0u;
                    if (!afp) {
                        pair_w = ald
                            ? em_a64_ldp_gpr(asz_log2 == 3u, (int)prt1, (int)prt2, (int)base, (int32_t)lo, EM_ADDR_OFFSET)
                            : em_a64_stp_gpr(asz_log2 == 3u, (int)prt1, (int)prt2, (int)base, (int32_t)lo, EM_ADDR_OFFSET);
                    } else {
                        uint32_t wbits = (uint32_t)elem * 8u;
                        pair_w = ald
                            ? em_a64_ldp_fp(wbits, (int)prt1, (int)prt2, (int)base, (int32_t)lo, EM_ADDR_OFFSET)
                            : em_a64_stp_fp(wbits, (int)prt1, (int)prt2, (int)base, (int32_t)lo, EM_ADDR_OFFSET);
                    }
                    if (can_hoist) {
                        code[a] = pair_w;
                        code[b] = NOP_WORD;
                    } else {
                        code[a] = NOP_WORD;
                        code[b] = pair_w;
                    }
                    break;
                }
            }
        }
    }
}

/* Hoist & pair a delayed 64-bit FP `ldr dT, [xBase, #off+8]` with an earlier `ldr d1, [xBase, #off]`
 * when hoisting is blocked solely by scratch reuse of `dT`, renaming `dT` to a free caller-saved
 * FPR unused anywhere in the function and dead at return. */
static void pass_pair_ldst_rename_fp(uint32_t *code, uint32_t nw,
                                     const bool *is_label, const bool *has_reloc,
                                     bool dynamic_sp) {
    uint32_t fn_fp_used = 0u;
    for (uint32_t p = 0u; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w)) continue;
        InsnDesc d = describe_insn(w, dynamic_sp);
        fn_fp_used |= d.fpr_read | d.fpr_write;
    }
    /* Only pick a register unused in the function AND not an ABI return register.
     * Since the load and all renamed consumers live in one call-free basic block,
     * a register with zero uses anywhere in the function is safe even when cold blocks call. */
    uint32_t ret_mask = abi_ret_live_v0_v7_mask(g_dead_fn);
    uint32_t free_fr = 32u;
    for (uint32_t r = 16u; r <= 31u; ++r) {
        if (!(fn_fp_used & (1u << r))) { free_fr = r; break; }
    }
    if (free_fr >= 32u) {
        for (uint32_t r = 0u; r < 8u; ++r) {
            if (!(fn_fp_used & (1u << r)) && !(ret_mask & (1u << r))) { free_fr = r; break; }
        }
    }
    if (free_fr >= 32u) return;

    for (uint32_t a = 0u; a + 2u < nw; ++a) {
        if (has_reloc[a]) continue;
        uint32_t wa = code[a];
        bool afp = false, ald = false;
        uint32_t asz = 0u, rt1 = 0u, rn = 0u;
        int64_t off1 = 0;
        if (!decode_ldst_uimm_pair(wa, &afp, &ald, &asz, &rt1, &rn, &off1)) continue;
        if (!afp || !ald || asz != 3u) continue;
        if (!em_a64_pair_off_ok(3u, off1)) continue;
        uint64_t rnm = UINT64_C(1) << rn;
        for (uint32_t b = a + 2u; b < nw && b <= a + 20u; ++b) {
            if (is_label[b] || has_reloc[b]) break;
            uint32_t wb = code[b];
            if (is_nop(wb)) continue;
            if (is_any_branch_or_term(wb) || is_adr(wb)) break;
            bool bfp = false, bld = false;
            uint32_t bsz = 0u, rt2 = 0u, rn2 = 0u;
            int64_t off2 = 0;
            if (decode_ldst_uimm_pair(wb, &bfp, &bld, &bsz, &rt2, &rn2, &off2) &&
                bfp && bld && bsz == 3u && rn2 == rn && off2 == off1 + 8 && rt2 != rt1) {
                /* Verify no writes to rn and no aliasing stores in (a, b), and no reads/writes to free_fr. */
                InsnDesc db = describe_insn(wb, dynamic_sp);
                bool ok = true;
                for (uint32_t k = a + 1u; k < b; ++k) {
                    if (is_nop(code[k])) continue;
                    InsnDesc dk = describe_insn(code[k], dynamic_sp);
                    if (dk.barrier || (dk.gpr_write & rnm)) { ok = false; break; }
                    if (dk.mem_store && mem_may_alias(&db, &dk) &&
                        !uimm_pair_disjoint(rn, off2, 8u, code[k], &dk)) { ok = false; break; }
                }
                if (!ok) break;
                /* Rename uses of rt2 after b until next write to rt2 (within same BB). */
                uint32_t rt2m = 1u << rt2;
                uint32_t use_idxs[8], nuses = 0u;
                bool ren_ok = true;
                for (uint32_t k = b + 1u; k < nw && k <= b + 8u; ++k) {
                    if (is_label[k] || has_reloc[k]) { ren_ok = false; break; }
                    uint32_t wk = code[k];
                    if (is_nop(wk)) continue;
                    InsnDesc dk = describe_insn(wk, dynamic_sp);
                    if (dk.fpr_read & rt2m) {
                        /* Only rename 2-source FP arith (fadd/fsub/fmul/fdiv/fnmul). */
                        if ((wk & 0x5f200c00u) == 0x1e200800u && bits(wk, 4, 0) != rt2) {
                            if (nuses < 8u) use_idxs[nuses++] = k;
                            else { ren_ok = false; break; }
                        } else {
                            ren_ok = false;
                            break;
                        }
                    }
                    if (dk.fpr_write & rt2m) break;
                    if (dk.barrier || is_any_branch_or_term(wk)) { ren_ok = false; break; }
                }
                if (!ren_ok || nuses == 0u) break;
                /* Rewrite loads -> ldp rt1, free_fr, [rn, #off1] and rename rt2 -> free_fr in consumers. */
                code[a] = em_a64_ldp_fp(64u, (int)rt1, (int)free_fr, (int)rn, (int32_t)off1, EM_ADDR_OFFSET);
                code[b] = NOP_WORD;
                for (uint32_t u = 0u; u < nuses; ++u) {
                    uint32_t wk = code[use_idxs[u]];
                    if (bits(wk, 9, 5) == rt2) wk = (wk & ~(0x1fu << 5)) | (free_fr << 5);
                    if (bits(wk, 20, 16) == rt2) wk = (wk & ~(0x1fu << 16)) | (free_fr << 16);
                    code[use_idxs[u]] = wk;
                }
                return; /* one clean pair per pass */
            }
            InsnDesc dk = describe_insn(wb, dynamic_sp);
            if (dk.barrier || (dk.gpr_write & rnm)) break;
        }
    }
}

/* Count all accesses touching each aligned eight-byte slot. The load
 * and store of a successful rewrite are the only two touching their
 * slot, so removing them cannot affect any later candidate. */
typedef struct SinkSlot {
    uint16_t accesses, load;
} SinkSlot;

static SinkSlot *index_sink_slots(const uint32_t *code, uint32_t nw, uint32_t fb, Arena *scratch) {
    SinkSlot *slots = ONE_NEW_N(scratch, SinkSlot, (fb + 7u) / 8u);
    for (uint32_t p = 0; p < nw; ++p) {
        InsnDesc d = describe_insn(code[p], false);
        if (!d.mem_known || !d.mem_base_sp || (!d.mem_load && !d.mem_store)) continue;
        int64_t end = d.mem_off + d.mem_size;
        if (end <= 0 || d.mem_off >= fb) continue;
        uint32_t lo = d.mem_off < 0 ? 0u : (uint32_t)d.mem_off;
        uint32_t hi = end > fb ? fb : (uint32_t)end;
        for (uint32_t b = lo / 8u; b * 8u < hi; ++b) ++slots[b].accesses;
        if (d.mem_load && d.mem_size == 8u && d.mem_off >= 0 && !(lo & 7u))
            slots[lo / 8u].load = (uint16_t)(p + 1u);
    }
    return slots;
}

typedef struct SinkNode {
    SchedEdges edges;
    uint32_t first_jump, next_jump; /* one-based incoming branch list */
    uint16_t reached[2], visited;
} SinkNode;

static SinkNode *build_sink_graph(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                  const EmLabelTarget *targets, uint32_t target_count,
                                  const EmJumpEntry *jumps, uint32_t jump_count,
                                  uint32_t *work, Arena *scratch) {
    index_jumps(work, base_pc, nw, jumps, jump_count);
    SinkNode *nodes = ONE_NEW_N(scratch, SinkNode, nw);
    for (uint32_t p = 0; p < nw; ++p) {
        nodes[p].edges = sched_edges(code[p], p, base_pc, nw, targets, target_count, jumps, work[p]);
        uint32_t dest = nodes[p].edges.next[1];
        if (dest < nw) {
            nodes[p].next_jump = nodes[dest].first_jump;
            nodes[dest].first_jump = p + 1u;
        }
    }
    return nodes;
}

/* The safety walk uses only tracked edges. Dominance includes inline
 * branches too, so repeat with those edges only if one was encountered.
 * Each candidate has a distinct nonzero store index, used as a visit stamp. */
static bool sink_dominates(SinkNode *nodes, uint32_t st, uint32_t use, uint32_t *work) {
    for (unsigned all = 0; all < 2; ++all) {
        bool skipped = false;
        uint32_t count = 0;
        nodes[use].reached[all] = (uint16_t)st;
        work[count++] = use;
        while (count) {
            uint32_t p = work[--count];
            if (!p) return false;
            if (p - 1u != st && nodes[p - 1u].edges.next[0] == p &&
                nodes[p - 1u].reached[all] != st) {
                nodes[p - 1u].reached[all] = (uint16_t)st;
                work[count++] = p - 1u;
            }
            for (uint32_t j = nodes[p].first_jump; j; j = nodes[j - 1u].next_jump) {
                SinkNode *pred = &nodes[j - 1u];
                if (j - 1u == st || pred->reached[all] == st) continue;
                if (!all && !pred->edges.tracked) {
                    skipped = true;
                    continue;
                }
                pred->reached[all] = (uint16_t)st;
                work[count++] = j - 1u;
            }
        }
        if (!skipped) break;
    }
    return true;
}

static bool sink_path_safe_dfs(const uint32_t *code, uint32_t nw, uint32_t idx,
                               uint32_t st_idx, uint32_t use_idx, uint32_t base_r,
                               SinkNode *nodes, const uint8_t *home_mask, const uint8_t *unsafe_mask,
                               uint32_t fb, bool dynamic_sp, uint32_t *steps) {
    uint64_t bmask = UINT64_C(1) << base_r;
    uint32_t p = idx;
    while (p < nw) {
        if (p == use_idx || p == st_idx) return true;
        if (nodes[p].reached[0] != st_idx) return true;
        if (*steps == 0u) return false;
        (*steps)--;
        if (nodes[p].visited == st_idx) return true;
        nodes[p].visited = (uint16_t)st_idx;
        uint32_t w = code[p];
        if (is_nop(w)) { p++; continue; }
        if (w == 0x910003bfu || w == 0xa8c17bfdu) { p++; continue; } /* epilogue mov sp, x29 / ldp x29, x30, [sp], #16 */
        if (is_ret(w) || is_brk(w)) return true;
        if (is_bl(w) || is_br(w) || (w & 0xfffffc1fu) == 0xd63f0000u) return false;
        if (is_b(w)) {
            if (!nodes[p].edges.tracked) return false;
            p = nodes[p].edges.next[1];
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.gpr_write & bmask) return false;
        if (d.mem_store) {
            if (!d.mem_known || !d.mem_base_sp || d.mem_off < 0 ||
                d.mem_off + (int64_t)d.mem_size > (int64_t)fb)
                return false;
            for (uint32_t k = 0; k < d.mem_size; ++k) {
                uint32_t byte_i = (uint32_t)d.mem_off + k;
                if (!home_mask[byte_i] || unsafe_mask[byte_i]) return false;
            }
        }
        if (is_cond_branch(w)) {
            if (!nodes[p].edges.tracked) return false;
            if (!sink_path_safe_dfs(code, nw, nodes[p].edges.next[1], st_idx, use_idx, base_r,
                                    nodes, home_mask, unsafe_mask, fb, dynamic_sp, steps))
                return false;
            p++;
            continue;
        }
        if (d.barrier || d.writes_sp) return false;
        p++;
    }
    return true;
}

/* Sink a single-def, single-use `ldr xR, [xB, #off]; str xR, [sp, #slot]` whose sole
 * read is `ldr xU, [sp, #slot]; fmov dT, xU` directly to `ldr dT, [xB, #off]`. */
static void pass_sink_single_slot_fp_load(const EmFn *e, uint32_t *code, uint32_t base_pc,
                                          uint32_t nw, const bool *is_br_target,
                                          const bool *has_reloc,
                                          const EmLabelTarget *targets, uint32_t target_count,
                                          const EmJumpEntry *jumps, uint32_t jump_count,
                                          bool dynamic_sp, const FrameSlots *frame, Arena *scratch) {
    if (!e || dynamic_sp || nw < 4u || nw > 8192u) return;
    const uint8_t *home_mask = NULL, *unsafe_mask = NULL;
    uint32_t fb = 0u;
    if (!build_stlf_home_masks(e, code, nw, frame, &home_mask, &unsafe_mask, &fb))
        return;
    SinkSlot *slots = NULL;
    SinkNode *nodes = NULL;
    uint32_t *work = NULL;
    for (uint32_t st = 1u; st < nw; ++st) {
        if (has_reloc[st]) continue;
        uint32_t ws = code[st];
        if ((ws & 0xffc00000u) != 0xf9000000u || bits(ws, 9, 5) != 31u) continue;
        uint32_t rx = bits(ws, 4, 0);
        int64_t soff = (int64_t)bits(ws, 21, 10) * 8;
        if (rx >= 29u || rx == 18u || soff < 0 || soff + 8 > (int64_t)fb) continue;
        if (!slot_is_strictly_home(e, soff, 8u, home_mask, unsafe_mask, fb)) continue;
        /* Locate immediately preceding `ldr xR, [xB, #src_off]` in the same straight-line block. */
        uint32_t ld = st;
        while (ld > 0u) {
            if (is_br_target[ld]) { ld = UINT32_MAX; break; }
            ld--;
            if (!is_nop(code[ld])) break;
        }
        if (ld == UINT32_MAX || ld >= st || has_reloc[ld]) continue;
        uint32_t wl = code[ld];
        if ((wl & 0xffc00000u) != 0xf9400000u || bits(wl, 4, 0) != rx) continue;
        uint32_t rb = bits(wl, 9, 5);
        uint32_t imm12 = bits(wl, 21, 10);
        if (rb >= 29u || rb == 18u || rb == rx) continue;
        if (!slots) slots = index_sink_slots(code, nw, fb, scratch);
        SinkSlot slot = slots[soff / 8];
        if (slot.accesses != 2u || !slot.load) continue;
        uint32_t use_i = slot.load - 1u;
        if (has_reloc[use_i]) continue;
        uint32_t wu = code[use_i];
        if ((wu & 0xffc00000u) != 0xf9400000u || bits(wu, 9, 5) != 31u) continue;
        uint32_t ru = bits(wu, 4, 0);
        if (ru >= 29u || ru == 18u) continue;
        uint32_t fm = use_i + 1u;
        while (fm < nw && !is_br_target[fm] && is_nop(code[fm])) fm++;
        if (fm >= nw || is_br_target[fm] || has_reloc[fm]) continue;
        uint32_t wf = code[fm];
        if ((wf & 0xfffffc00u) != 0x9e670000u || bits(wf, 9, 5) != ru) continue;
        uint32_t vt = bits(wf, 4, 0);
        if (!reg_dead_from(code, base_pc, nw, fm + 1u, ru, is_br_target,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        if (!nodes) {
            work = ONE_NEW_N(scratch, uint32_t, nw);
            nodes = build_sink_graph(code, base_pc, nw, targets, target_count, jumps, jump_count,
                                     work, scratch);
        }
        if (!sink_dominates(nodes, st, use_i, work)) continue;
        uint32_t steps = 256u;
        if (!sink_path_safe_dfs(code, nw, st + 1u, st, use_i, rb, nodes,
                                home_mask, unsafe_mask, fb, dynamic_sp, &steps))
            continue;
        code[use_i] = 0xfd400000u | (imm12 << 10) | (rb << 5) | vt;
        code[fm] = NOP_WORD;
        code[st] = NOP_WORD;
        if (reg_dead_from(code, base_pc, nw, ld + 1u, rx, is_br_target,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0))
            code[ld] = NOP_WORD;
    }
}

/* Fold `fneg dA, dX` into subsequent `fmul` inside the same basic block:
 *   fmul dD, dA, dA -> fmul dD, dX, dX
 *   fmul dD, dA, dY -> fnmul dD, dX, dY  (and symmetric)
 * Dead `fneg` instructions are then NOPed. */
static void pass_fold_fneg_fmul(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                const bool *is_br_target, const bool *has_reloc,
                                const EmLabelTarget *targets, uint32_t target_count,
                                const EmJumpEntry *jumps, uint32_t jump_count,
                                bool dynamic_sp, Arena *scratch) {
    bool neg_valid[32];
    uint32_t neg_src[32], neg_ft[32], neg_idx[32];
    memset(neg_valid, 0, sizeof(neg_valid));
    for (uint32_t i = 0; i < nw; ++i) {
        if (is_br_target[i] || has_reloc[i]) {
            memset(neg_valid, 0, sizeof(neg_valid));
            if (has_reloc[i]) continue;
        }
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if (is_any_branch_or_term(w) || is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) {
            memset(neg_valid, 0, sizeof(neg_valid));
            continue;
        }
        /* Match scalar fneg s/d: 0x1e214000 / 0x1e614000 */
        if ((w & 0xffbffc00u) == 0x1e214000u) {
            uint32_t ft = bits(w, 23, 22);
            uint32_t rn = bits(w, 9, 5);
            uint32_t rd = bits(w, 4, 0);
            for (uint32_t r = 0; r < 32u; ++r) {
                if (neg_valid[r] && neg_src[r] == rd) neg_valid[r] = false;
            }
            if (rn != rd) {
                neg_valid[rd] = true;
                neg_src[rd] = rn;
                neg_ft[rd] = ft;
                neg_idx[rd] = i;
            } else {
                neg_valid[rd] = false;
            }
            continue;
        }
        /* Match scalar fmul s/d: 0x1e200800 / 0x1e600800 */
        if ((w & 0xff20fc00u) == 0x1e200800u && bits(w, 23, 22) != 2u) {
            uint32_t ft = bits(w, 23, 22);
            uint32_t rm = bits(w, 20, 16);
            uint32_t rn = bits(w, 9, 5);
            uint32_t rd = bits(w, 4, 0);
            bool n_neg = neg_valid[rn] && neg_ft[rn] == ft;
            bool m_neg = neg_valid[rm] && neg_ft[rm] == ft;
            if (n_neg && m_neg) {
                code[i] = (w & 0xffe0fc00u) | (neg_src[rm] << 16) | (neg_src[rn] << 5) | rd;
            } else if (n_neg) {
                code[i] = (w & 0xffe0fc00u) | (1u << 15) | (rm << 16) | (neg_src[rn] << 5) | rd;
            } else if (m_neg) {
                code[i] = (w & 0xffe0fc00u) | (1u << 15) | (neg_src[rm] << 16) | (rn << 5) | rd;
            }
            for (uint32_t r = 0; r < 32u; ++r) {
                if (r == rd || (neg_valid[r] && neg_src[r] == rd)) neg_valid[r] = false;
            }
            continue;
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier) {
            memset(neg_valid, 0, sizeof(neg_valid));
            continue;
        }
        if (d.fpr_write) {
            for (uint32_t r = 0; r < 32u; ++r) {
                if ((d.fpr_write & (1u << r)) || (neg_valid[r] && (d.fpr_write & (1u << neg_src[r]))))
                    neg_valid[r] = false;
            }
        }
    }
    /* Remove any scalar fneg whose output is now dead. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t w = code[i];
        if ((w & 0xffbffc00u) != 0x1e214000u) continue;
        uint32_t rd = bits(w, 4, 0);
        if (fpr_dead_from(code, base_pc, nw, i + 1u, rd, targets, target_count,
                          jumps, jump_count, dynamic_sp))
            code[i] = NOP_WORD;
    }
    (void)neg_idx;
    (void)scratch;
}

/* Fold `fcmp dN/sN, dM/sM` -> `fcmp dN/sN, #0.0` when dM/sM has a single definition
 * in the function (`fmov dM, xzr` / `fmov sM, wzr`) that dominates the compare. */
static void pass_fold_global_fp_zero_fcmp(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                          const bool *has_reloc,
                                          const EmLabelTarget *targets, uint32_t target_count,
                                          const EmJumpEntry *jumps, uint32_t jump_count,
                                          bool dynamic_sp, Arena *scratch) {
    RegDominance dom = {0};
    uint32_t def_cnt[32];
    uint32_t def_idx[32] = {0};
    uint8_t def_is64[32];
    bool has_call = false;
    memset(def_cnt, 0, sizeof(def_cnt));
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w)) continue;
        if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) {
            has_call = true;
            continue;
        }
        /* Ignore epilogue callee-saved FP restores `ldp dA, dB, [x29, #-imm]`. */
        if ((w & 0xffc00000u) == 0x6d400000u && bits(w, 9, 5) == 29u && bits(w, 21, 21) != 0u)
            continue;
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.fpr_write) {
            for (uint32_t r = 0; r < 32u; ++r) {
                if (d.fpr_write & (1u << r)) {
                    def_cnt[r]++;
                    def_idx[r] = p;
                    def_is64[r] = ((w & 0xffffffe0u) == 0x9e6703e0u) ? 2u :
                                  ((w & 0xffffffe0u) == 0x1e2703e0u) ? 1u : 0u;
                }
            }
        }
    }
    for (uint32_t p = 0; p < nw; ++p) {
        if (has_reloc[p]) continue;
        uint32_t w = code[p];
        if ((w & 0xff20fc1fu) != 0x1e202000u || bits(w, 23, 22) == 2u) continue;
        uint32_t ft = bits(w, 23, 22);
        uint32_t rm = bits(w, 20, 16);
        if (def_cnt[rm] != 1u || def_is64[rm] != (ft == 1u ? 2u : 1u)) continue;
        if (has_call && !(rm >= 8u && rm <= 15u)) continue;
        if (!reg_def_dominates(&dom, def_idx, rm, p, code, base_pc, nw,
                               targets, target_count, jumps, jump_count, scratch))
            continue;
        code[p] = (w & 0xffe0ffffu) | 0x08u;
    }
}

/* Fold consecutive floating-point range checks targeting the same label:
 *   fcmp vA, vB
 *   [optional pure fmov vD, vS dead on L and disjoint from vC/vD2]
 *   b.cc1 L
 *   fcmp vC, vD2
 *   b.cc2 L
 * into:
 *   fcmp vA, vB
 *   fccmp vC, vD2, #nzcv, (cc1 ^ 1)
 *   b.cc2 L
 *   [optional pure fmov vD, vS]
 * Preserves IEEE-754 ordered/unordered (NaN) behavior bit-for-bit. */
static bool nzcv_for_cond_true(uint32_t cond, uint32_t *nzcv_out) {
    switch (cond) {
    case 0u: *nzcv_out = 0x4u; return true; /* eq: Z=1 */
    case 1u: *nzcv_out = 0x0u; return true; /* ne: Z=0 */
    case 2u: *nzcv_out = 0x2u; return true; /* hs: C=1 */
    case 3u: *nzcv_out = 0x0u; return true; /* lo: C=0 */
    case 4u: *nzcv_out = 0x8u; return true; /* mi: N=1 */
    case 5u: *nzcv_out = 0x0u; return true; /* pl: N=0 */
    case 8u: *nzcv_out = 0x2u; return true; /* hi: C=1,Z=0 */
    case 9u: *nzcv_out = 0x0u; return true; /* ls: C=0 */
    case 10u: *nzcv_out = 0x0u; return true; /* ge: N==V */
    case 11u: *nzcv_out = 0x8u; return true; /* lt: N!=V */
    case 12u: *nzcv_out = 0x0u; return true; /* gt: Z=0,N==V */
    case 13u: *nzcv_out = 0x4u; return true; /* le: Z=1 */
    default: return false;
    }
}

static void pass_fold_fccmp(uint32_t *code, uint32_t base_pc, uint32_t nw,
                            const bool *is_br_target, const bool *has_reloc,
                            const EmLabelTarget *targets, uint32_t target_count,
                            EmJumpEntry *jumps, uint32_t *jump_count_p,
                            bool dynamic_sp, Arena *scratch) {
    uint32_t jump_count = *jump_count_p;
    for (uint32_t i = 0; i + 3u < nw; ++i) {
        if (has_reloc[i] || has_reloc[i + 1u] || has_reloc[i + 2u] || has_reloc[i + 3u]) continue;
        uint32_t w0 = code[i];
        /* fcmp sN/dN, sM/dM (not #0.0, not fcmpe) */
        if ((w0 & 0xff20fc1fu) != 0x1e202000u) continue;
        uint32_t ty = bits(w0, 23, 22);
        if (ty == 2u) continue;

        /* Allow 0 or 1 pure fmov between fcmp and b.cc1. */
        uint32_t fmov_idx = UINT32_MAX;
        uint32_t fmov_word = 0u, fmov_rd = 32u;
        uint32_t br1 = i + 1u;
        if (is_br_target[br1]) continue;
        bool f64 = false;
        uint32_t fd = 0u, fs = 0u;
        if (is_fmov_reg_scalar(code[br1], &f64, &fd, &fs)) {
            if (br1 + 3u >= nw || is_br_target[br1 + 1u] || has_reloc[br1 + 1u]) continue;
            fmov_idx = br1;
            fmov_word = code[br1];
            fmov_rd = fd;
            br1++;
        }
        if (!is_bcond(code[br1])) continue;
        uint32_t fc2 = br1 + 1u, br2 = br1 + 2u;
        if (br2 >= nw || is_br_target[fc2] || is_br_target[br2] || has_reloc[fc2] || has_reloc[br2]) continue;
        uint32_t w2 = code[fc2];
        if ((w2 & 0xff20fc1fu) != 0x1e202000u || bits(w2, 23, 22) != ty) continue;
        if (!is_bcond(code[br2])) continue;
        uint32_t cc1 = bits(code[br1], 3, 0);
        uint32_t cc2 = bits(code[br2], 3, 0);
        uint32_t nzcv = 0u;
        if (cc1 >= 14u || !nzcv_for_cond_true(cc2, &nzcv)) continue;
        int j1 = find_jump_at(jumps, jump_count, base_pc + br1 * 4u);
        int j2 = find_jump_at(jumps, jump_count, base_pc + br2 * 4u);
        if (j1 < 0 || j2 < 0 || jumps[j1].label != jumps[j2].label) continue;
        uint32_t lbl = jumps[j1].label;
        if (lbl >= target_count || !targets[lbl].placed || targets[lbl].pc < base_pc) continue;
        uint32_t tidx = (targets[lbl].pc - base_pc) / 4u;
        if (tidx > nw) continue;

        uint32_t rn2 = bits(w2, 9, 5), rm2 = bits(w2, 20, 16);
        if (fmov_idx != UINT32_MAX) {
            /* fmov must not overwrite fc2 inputs or be live on L. */
            if (fmov_rd == rn2 || fmov_rd == rm2) continue;
            (void)scratch;
            if (!fpr_dead_from(code, base_pc, nw, tidx, fmov_rd,
                               targets, target_count, jumps, jump_count, dynamic_sp))
                continue;
            /* Place: fcmp; fccmp; b.cc2 L; fmov (executes only when condition holds!) */
            uint32_t fccmp = 0x1e200400u | (ty << 22) | (rm2 << 16) | ((cc1 ^ 1u) << 12) | (rn2 << 5) | nzcv;
            uint32_t br2_word = code[br2];
            code[fmov_idx] = fccmp;
            code[br1] = br2_word;
            code[fc2] = fmov_word;
            code[br2] = NOP_WORD;
            jumps[j2].at = base_pc + br1 * 4u;
            jumps[j1] = jumps[jump_count - 1u];
            jump_count--;
            *jump_count_p = jump_count;
        } else {
            uint32_t fccmp = 0x1e200400u | (ty << 22) | (rm2 << 16) | ((cc1 ^ 1u) << 12) | (rn2 << 5) | nzcv;
            code[br1] = fccmp;
            code[fc2] = NOP_WORD;
            jumps[j1] = jumps[jump_count - 1u];
            jump_count--;
            *jump_count_p = jump_count;
        }
    }
}

/* Strength-reduce `movz xK, #stride; madd xPtr, xIdx, xK, xBase` at a loop header into
 * preheader `mov xPtr, xBase` (when xIdx == 0 on entry) and latch `add xPtr, xPtr, #stride`
 * (when xIdx increments by 1 at latch). Keeps total instruction count neutral while removing
 * `movz` + 3-cycle `madd` from every iteration. */
static bool pass_strength_reduce_loop_madd(EmFn *e, MeSec **sec_p, uint32_t base_pc, uint32_t *end_pc_p,
                                           const bool *is_br_target, const bool *has_reloc,
                                           EmLabelTarget *targets, uint32_t target_count,
                                           EmJumpEntry *jumps, uint32_t jump_count,
                                           bool dynamic_sp, Arena *scratch, bool *changed_out) {
    *changed_out = false;
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 8u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_adr(code[p])) return true;
        if ((is_b(code[p]) || is_cond_branch(code[p])) &&
            find_jump_at(jumps, jump_count, base_pc + p * 4u) < 0)
            return true;
    }

    /* Collect dominating global constants in x19..x28 via track_mov_const
     * (handles movz with any hw, movn, and orr xD, xzr, #log_imm; ignores epilogue ldp restores). */
    RegDominance dom = {0};
    bool gconst_ok[32];
    bool gconst_last[32]; /* last non-restore writer is the constant definition */
    uint64_t gconst_val[32];
    uint32_t gconst_cnt[32];
    uint32_t gconst_def[32];
    memset(gconst_ok, 0, sizeof(gconst_ok));
    memset(gconst_last, 0, sizeof(gconst_last));
    memset(gconst_val, 0, sizeof(gconst_val));
    memset(gconst_cnt, 0, sizeof(gconst_cnt));
    memset(gconst_def, 0, sizeof(gconst_def));
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w)) continue;
        InsnDesc d = describe_insn(w, dynamic_sp);
        for (uint32_t r = 19u; r <= 28u; ++r) {
            if (!(d.gpr_write & (UINT64_C(1) << r))) continue;
            if ((w & 0xffc003e0u) == 0xa94003a0u) continue; /* epilogue ldp [x29, #off] */
            gconst_cnt[r]++;
            bool tv[32] = {0};
            uint64_t tval[32] = {0};
            tv[31] = true;
            if (track_mov_const(w, tv, tval) && tv[r]) {
                gconst_ok[r] = (gconst_cnt[r] == 1u);
                gconst_last[r] = true;
                gconst_val[r] = tval[r];
                gconst_def[r] = p;
            } else {
                gconst_ok[r] = false;
                gconst_last[r] = false;
            }
        }
    }
    gconst_ok[31] = true;
    gconst_val[31] = 0u;

    uint32_t *pred_cnt = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    count_preds(base_pc, nw, targets, target_count, jumps, jump_count, pred_cnt);

    VisitBlock *in_loop = NULL;
    uint32_t *work = NULL;
    for (uint32_t tail = 4u; tail < nw; ++tail) {
        if (!is_bcond(code[tail]) || has_reloc[tail]) continue;
        int j_back = -1;
        uint32_t hdr = jump_target_idx(jumps, jump_count, targets, target_count, base_pc, nw, tail, &j_back);
        if (hdr < 2u || hdr + 3u >= tail || tail - hdr > 64u || pred_cnt[hdr] != 1u) continue;
        if (has_reloc[hdr] || has_reloc[hdr + 1u] || is_br_target[hdr + 1u]) continue;
        /* Entry must be fallthrough from hdr-1 (not an unconditional branch/ret). */
        if (is_b(code[hdr - 1u]) || is_ret(code[hdr - 1u]) || is_br(code[hdr - 1u]) || is_brk(code[hdr - 1u]))
            continue;
        /* Match header: movz xK, #stride ; madd xPtr, xIdx, xK, xBase */
        bool k64 = false;
        uint32_t rk = 0u, stride = 0u;
        if (!is_movz_imm16(code[hdr], &k64, &rk, &stride) || stride == 0u || stride > 4095u || rk >= 29u)
            continue;
        uint32_t wm = code[hdr + 1u];
        /* 64-bit madd: 0x9b000000 */
        if ((wm & 0xffe08000u) != 0x9b000000u) continue;
        uint32_t rptr = bits(wm, 4, 0), rn = bits(wm, 9, 5), rm = bits(wm, 20, 16), rbase = bits(wm, 14, 10);
        if (rptr >= 29u || rbase >= 29u || rbase == rptr || rbase == rk) continue;
        uint32_t ridx = 31u;
        if (rm == rk && rn != rk) ridx = rn;
        else if (rn == rk && rm != rk) ridx = rm;
        else continue;
        if (ridx == rptr || ridx == rbase || ridx == rk) continue;

        /* Confirm preheader sets ridx = 0 right before hdr (within 6 insns, same BB). */
        bool idx_zero = false;
        for (uint32_t back = 1u; back <= 6u && hdr >= back; ++back) {
            uint32_t p = hdr - back;
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            bool m64 = false;
            uint32_t md = 0u, ms = 0u, mimm = 0u;
            if (is_movz_imm16(wp, &m64, &md, &mimm) && md == ridx && mimm == 0u) { idx_zero = true; break; }
            if (is_mov_reg(wp, &m64, &md, &ms) && md == ridx) {
                if (gconst_ok[ms] && gconst_val[ms] == 0u) { idx_zero = true; break; }
                if (ms >= 19u && ms <= 28u && gconst_last[ms] && gconst_val[ms] == 0u) {
                    if (reg_def_dominates(&dom, gconst_def, ms, p, code, base_pc, nw,
                                          targets, target_count, jumps, jump_count, scratch)) {
                        idx_zero = true;
                        break;
                    }
                }
            }
            InsnDesc dp = describe_insn(wp, dynamic_sp);
            if (dp.barrier || (dp.gpr_write & (UINT64_C(1) << ridx))) break;
            if (is_br_target[p]) break;
        }
        if (!idx_zero) { fprintf(stderr, "SR1 idx_zero ridx=%u ms23=%d/%llu/%u\n", ridx, gconst_last[23], (unsigned long long)gconst_val[23], gconst_def[23]); continue; }

        /* Confirm latch at tail-2 is `add ridx, ridx, #1` (or `add ridx, ridx, xOne`)
         * and tail-1 is `cmp ridx, rBound`. */
        uint32_t inc_idx = tail - 2u, cmp_idx = tail - 1u;
        if (has_reloc[inc_idx] || has_reloc[cmp_idx] || is_br_target[cmp_idx] || is_br_target[tail]) { fprintf(stderr, "SR2 latch_br\n"); continue; }
        uint32_t wi = code[inc_idx];
        bool is_inc1 = (wi == (0x91000400u | (ridx << 5) | ridx));
        if (!is_inc1 && (wi & 0xffe0fc00u) == 0x8b000000u) {
            uint32_t ard = bits(wi, 4, 0), arn = bits(wi, 9, 5), arm = bits(wi, 20, 16);
            uint32_t step_r = 31u;
            if (ard == ridx && arn == ridx) step_r = arm;
            else if (ard == ridx && arm == ridx) step_r = arn;
            if (step_r < 31u) {
                if (gconst_ok[step_r] && gconst_val[step_r] == 1u) {
                    is_inc1 = true;
                } else if (step_r >= 19u && step_r <= 28u && gconst_last[step_r] && gconst_val[step_r] == 1u) {
                    if (reg_def_dominates(&dom, gconst_def, step_r, inc_idx, code, base_pc, nw,
                                          targets, target_count, jumps, jump_count, scratch))
                        is_inc1 = true;
                }
            }
        }
        if (!is_inc1) { fprintf(stderr, "SR3 inc1 wi=%08x g25=%d/%llu/%u\n", wi, gconst_last[25], (unsigned long long)gconst_val[25], gconst_def[25]); continue; }
        uint32_t wc = code[cmp_idx];
        if ((wc & 0xffe0fc1fu) != 0xeb00001fu || bits(wc, 9, 5) != ridx) { fprintf(stderr, "SR4 cmp\n"); continue; }

        /* Find all instructions inside the natural loop body (reachable from hdr+2, stopping at
         * inc_idx, allowing out-of-line blocks like hit handlers that branch back to inc_idx). */
        if (!in_loop) {
            in_loop = new_visits(scratch, nw);
            work = ONE_NEW_N(scratch, uint32_t, nw);
        } else {
            reset_visits(in_loop, nw);
        }
        uint32_t sp = 0u;
        test_and_set_visited(in_loop, hdr + 2u);
        work[sp++] = hdr + 2u;
        bool safe = true;
        uint64_t ptr_m = UINT64_C(1) << rptr;
        uint64_t base_m = UINT64_C(1) << rbase;
        uint64_t idx_m = UINT64_C(1) << ridx;
        uint64_t k_m = UINT64_C(1) << rk;
        while (sp > 0u && safe) {
            uint32_t p = work[--sp];
            if (p == inc_idx) continue;
            if (p == tail + 1u || p == hdr || p == hdr + 1u || p >= nw) { safe = false; break; }
            uint32_t wp = code[p];
            if (!is_nop(wp)) {
                if (is_ret(wp) || is_br(wp) || is_brk(wp)) { safe = false; break; }
                if (is_b(wp)) {
                    int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
                    if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) { safe = false; break; }
                    uint32_t ti = (targets[jumps[ji].label].pc - base_pc) / 4u;
                    if (ti >= nw || ti == hdr || ti == hdr + 1u) { safe = false; break; }
                    if (!test_and_set_visited(in_loop, ti)) work[sp++] = ti;
                    continue;
                }
                if (is_cond_branch(wp)) {
                    InsnDesc dp = describe_insn(wp, dynamic_sp);
                    if (dp.gpr_read & k_m) { safe = false; break; }
                    int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
                    if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) { safe = false; break; }
                    uint32_t ti = (targets[jumps[ji].label].pc - base_pc) / 4u;
                    if (ti >= nw || ti == hdr || ti == hdr + 1u) { safe = false; break; }
                    if (!test_and_set_visited(in_loop, ti)) work[sp++] = ti;
                } else {
                    InsnDesc dp = describe_insn(wp, dynamic_sp);
                    if (dp.barrier) { safe = false; break; }
                    if (dp.gpr_write & (ptr_m | base_m | idx_m)) { safe = false; break; }
                    if (dp.gpr_read & k_m) { safe = false; break; }
                }
            }
            if (p + 1u >= nw) { safe = false; break; }
            if (!test_and_set_visited(in_loop, p + 1u)) work[sp++] = p + 1u;
        }
        if (!safe) continue;
        /* Also ensure rk is dead after tail (exit) and rptr is not clobbered at cmp_idx/tail. */
        if (!reg_dead_from(code, base_pc, nw, tail + 1u, rk, is_br_target,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        /* Also ensure rptr is dead on exit or unused (it holds base + n*stride on exit, safe if dead). */
        if (!reg_dead_from(code, base_pc, nw, tail + 1u, rptr, is_br_target,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;

        /* Rewrite:
         *   hdr:   mov rptr, rbase (preheader! retarget backedge to hdr+2)
         *   hdr+1: NOP
         *   before cmp_idx: insert `add rptr, rptr, #stride`
         * Net instruction count change: 0 (hdr+1 NOP compacted later, +1 at latch)! */
        code[hdr] = 0xaa0003e0u | (rbase << 16) | rptr;
        code[hdr + 1u] = NOP_WORD;
        /* Retarget backedge to hdr+2 by moving target PC of hdr's label? Careful: only if
         * no other jump enters hdr! We verified pred_cnt[hdr] == 2 (fallthrough + j_back). */
        uint32_t hdr_lbl = jumps[j_back].label;
        if (hdr_lbl < target_count && targets[hdr_lbl].placed &&
            targets[hdr_lbl].pc == base_pc + hdr * 4u) {
            targets[hdr_lbl].pc = base_pc + (hdr + 2u) * 4u;
        } else {
            continue;
        }
        uint32_t add_ptr = 0x91000000u | (stride << 10) | (rptr << 5) | rptr;
        uint32_t new_nw = nw + 1u;
        uint32_t *old_to_new = ONE_NEW_N(scratch, uint32_t, nw + 1u);
        uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
        uint32_t cur = 0u;
        for (uint32_t p = 0; p < nw; ++p) {
            old_to_new[p] = cur;
            if (p == cmp_idx) new_code[cur++] = add_ptr;
            new_code[cur++] = code[p];
        }
        old_to_new[nw] = cur;
        me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
        sec = me_section(e->em->me, e->em->cg->secs.text);
        if (!sec || !me_ok(e->em->me)) return false;
        *sec_p = sec;
        memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
        *end_pc_p = base_pc + new_nw * 4u;
        for (uint32_t i = 0; i < target_count; ++i) {
            if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
            targets[i].pc = base_pc + old_to_new[(targets[i].pc - base_pc) / 4u] * 4u;
        }
        for (uint32_t i = 0; i < jump_count; ++i) {
            if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
            uint32_t idx = (jumps[i].at - base_pc) / 4u;
            jumps[i].at = base_pc + (old_to_new[idx] + (idx == cmp_idx ? 1u : 0u)) * 4u;
        }
        for (size_t r = 0; r < sec->nrels; ++r) {
            uint32_t addr = (uint32_t)sec->rels[r].r_address;
            if (addr < base_pc || addr >= end_pc) continue;
            uint32_t idx = (addr - base_pc) / 4u;
            sec->rels[r].r_address = (int32_t)(base_pc + (old_to_new[idx] + (idx == cmp_idx ? 1u : 0u)) * 4u);
        }
        *changed_out = true;
        return true;
    }
    return true;
}

/* Fold small FP-only `fcmp; b.cc taken; fmov*; b join; taken: fmov*; join:` diamonds
 * into branchless `fcmp; fcsel; fmov*`. */
static void pass_fold_fcsel(uint32_t *code, uint32_t base_pc, uint32_t nw,
                            const bool *is_br_target, const bool *has_reloc,
                            const EmLabelTarget *targets, uint32_t target_count,
                            EmJumpEntry *jumps, uint32_t *jump_count,
                            bool dynamic_sp) {
    bool removed_any = false;
    for (uint32_t i = 0; i + 4u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wb = code[i];
        /* B.cond: 0x54xxxxxx, cond != AL/NV (14/15) */
        if ((wb & 0xff000010u) != 0x54000000u) continue;
        uint32_t cond = wb & 0xfu;
        if (cond >= 14u) continue;
        int ji = find_jump_at(jumps, *jump_count, base_pc + i * 4u);
        if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed)
            continue;
        uint32_t tpc = targets[jumps[ji].label].pc;
        if (tpc < base_pc || ((tpc - base_pc) & 3u) != 0u) continue;
        uint32_t taken = (tpc - base_pc) / 4u;
        if (taken <= i + 1u || taken >= nw || taken - i > 10u) continue;
        /* Walk fallthrough arm [i+1..taken-1], must end in unconditional `b join` (taken < join). */
        uint8_t f_src[32], t_src[32];
        uint8_t f_ft[32], t_ft[32];
        uint32_t f_mod = 0u, t_mod = 0u;
        for (uint32_t r = 0; r < 32u; ++r) { f_src[r] = (uint8_t)r; t_src[r] = (uint8_t)r; f_ft[r] = 0; t_ft[r] = 0; }
        bool ok = true;
        uint32_t bjoin = UINT32_MAX, join = UINT32_MAX;
        int j2 = -1;
        for (uint32_t p = i + 1u; p < taken; ++p) {
            if (is_br_target[p] || has_reloc[p]) { ok = false; break; }
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            if (is_b(wp)) {
                j2 = find_jump_at(jumps, *jump_count, base_pc + p * 4u);
                if (j2 < 0 || jumps[j2].label >= target_count || !targets[jumps[j2].label].placed) { ok = false; break; }
                uint32_t jpc = targets[jumps[j2].label].pc;
                if (jpc < base_pc || ((jpc - base_pc) & 3u) != 0u) { ok = false; break; }
                join = (jpc - base_pc) / 4u;
                bjoin = p;
                for (uint32_t q = p + 1u; q < taken; ++q) {
                    if (!is_nop(code[q]) || is_br_target[q]) { ok = false; break; }
                }
                break;
            }
            /* Only scalar fmov dD, dN (0x1e604000) or fmov sD, sN (0x1e204000). */
            if ((wp & 0xffbffc00u) != 0x1e204000u) { ok = false; break; }
            uint32_t ft = bits(wp, 23, 22);
            uint32_t rn = bits(wp, 9, 5);
            uint32_t rd = bits(wp, 4, 0);
            f_src[rd] = f_src[rn];
            f_ft[rd] = (uint8_t)(ft + 1u);
            f_mod |= (1u << rd);
        }
        if (!ok || bjoin == UINT32_MAX || j2 < 0 || join <= taken || join >= nw || join - taken > 10u)
            continue;
        for (uint32_t p = taken; p < join; ++p) {
            if ((p != taken && is_br_target[p]) || has_reloc[p]) { ok = false; break; }
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            if ((wp & 0xffbffc00u) != 0x1e204000u) { ok = false; break; }
            uint32_t ft = bits(wp, 23, 22);
            uint32_t rn = bits(wp, 9, 5);
            uint32_t rd = bits(wp, 4, 0);
            t_src[rd] = t_src[rn];
            t_ft[rd] = (uint8_t)(ft + 1u);
            t_mod |= (1u << rd);
        }
        if (!ok) continue;
        /* Collect live modified registers at join. */
        uint32_t mod_all = f_mod | t_mod;
        uint32_t diff_r = 32u, diff_cnt = 0u;
        uint32_t emit[8];
        uint32_t n_emit = 0u;
        uint32_t used_srcs = 0u;
        uint32_t out_regs = 0u;
        for (uint32_t r = 0; r < 32u; ++r) {
            if (!(mod_all & (1u << r))) continue;
            if (fpr_dead_from(code, base_pc, nw, join, r, targets, target_count,
                              jumps, *jump_count, dynamic_sp))
                continue;
            if (t_src[r] == f_src[r]) {
                if (t_src[r] == r) continue;
                uint8_t ft = t_ft[r] ? t_ft[r] : f_ft[r];
                if (ft == 0u || n_emit >= 7u) { ok = false; break; }
                uint32_t base_op = (ft == 2u) ? 0x1e604000u : 0x1e204000u;
                emit[1u + n_emit++] = base_op | ((uint32_t)t_src[r] << 5) | r;
                used_srcs |= (1u << t_src[r]);
                out_regs |= (1u << r);
            } else {
                diff_cnt++;
                diff_r = r;
                used_srcs |= (1u << t_src[r]) | (1u << f_src[r]);
                out_regs |= (1u << r);
            }
        }
        if (!ok || diff_cnt > 1u) continue;
        /* Require disjoint outputs vs inputs (simple safe emit ordering). */
        if (out_regs & used_srcs) {
            /* Allow self-source in fcsel (e.g. fcsel d3, d3, d28, gt) when no other insn reads d3. */
            uint32_t other_srcs = 0u;
            for (uint32_t k = 0; k < n_emit; ++k) other_srcs |= (1u << bits(emit[1u + k], 9, 5));
            uint32_t other_outs = 0u;
            for (uint32_t k = 0; k < n_emit; ++k) other_outs |= (1u << bits(emit[1u + k], 4, 0));
            if (diff_cnt == 1u) {
                if ((other_srcs & (1u << diff_r)) || (other_outs & other_srcs) ||
                    (other_outs & ((1u << t_src[diff_r]) | (1u << f_src[diff_r]))))
                    continue;
            } else if (other_outs & other_srcs) {
                continue;
            }
        }
        uint32_t total = diff_cnt + n_emit;
        if (total > join - i) continue;
        uint32_t pos = i;
        if (diff_cnt == 1u) {
            uint8_t ft = t_ft[diff_r] ? t_ft[diff_r] : f_ft[diff_r];
            if (ft == 0u) continue;
            uint32_t fcsel_base = (ft == 2u) ? 0x1e600c00u : 0x1e200c00u;
            code[pos++] = fcsel_base | ((uint32_t)f_src[diff_r] << 16) |
                          (cond << 12) | ((uint32_t)t_src[diff_r] << 5) | diff_r;
        }
        for (uint32_t k = 0; k < n_emit; ++k) code[pos++] = emit[1u + k];
        while (pos < join) code[pos++] = NOP_WORD;
        jumps[ji].label = UINT32_MAX;
        jumps[j2].label = UINT32_MAX;
        removed_any = true;
    }
    if (removed_any) {
        uint32_t out = 0u;
        for (uint32_t j = 0; j < *jump_count; ++j) {
            if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
        }
        *jump_count = out;
    }
}

/* Fold unsigned-offset-0 GPR/FP loads and stores with non-adjacent add/sub rn, rn, #imm
 * (imm in [-256, 255], imm != 0, rn != sp/x29) into post-index or pre-index writeback forms
 * within straight-line basic blocks (never crossing labels, relocs, branches, or rn uses). */
static void pass_fold_writeback_window(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                       const bool *is_label, const bool *has_reloc,
                                       const EmLabelTarget *targets, uint32_t target_count,
                                       const EmJumpEntry *jumps, uint32_t jump_count,
                                       bool dynamic_sp) {
    uint32_t i = 0u;
    while (i < nw) {
        while (i < nw && (has_reloc[i] || is_any_branch_or_term(code[i]) || is_adr(code[i])))
            i++;
        uint32_t start = i;
        while (i < nw && (i == start || !is_label[i]) && !has_reloc[i] &&
               !is_any_branch_or_term(code[i]) && !is_adr(code[i]))
            i++;
        uint32_t end = i;
        if (end - start < 2u) continue;
        for (uint32_t a = start; a < end; ++a) {
            uint32_t wa = code[a];
            if (is_nop(wa)) continue;
            /* Post-index: ldst rt, [rn, #0] ... add/sub rn, rn, #imm
             * Allow crossing trap-only `b.cc brk #1` exits. */
            if ((wa & 0x3b000000u) == 0x39000000u) {
                uint32_t rn = bits(wa, 9, 5);
                if (rn == 29u || rn == 31u || bits(wa, 21, 10) != 0u) continue;
                uint64_t rn_mask = UINT64_C(1) << rn;
                uint32_t seen = 0u;
                for (uint32_t b = a + 1u; b < nw && seen < 16u; ++b) {
                    if (is_label[b] || has_reloc[b]) break;
                    uint32_t wb = code[b];
                    if (is_nop(wb)) continue;
                    if (is_cond_branch(wb)) {
                        int j_tr = -1;
                        uint32_t tidx = nw;
                        if (targets && jumps) {
                            j_tr = find_jump_at(jumps, jump_count, base_pc + b * 4u);
                            if (j_tr >= 0 && jumps[j_tr].label < target_count &&
                                targets[jumps[j_tr].label].placed &&
                                targets[jumps[j_tr].label].pc >= base_pc) {
                                tidx = (targets[jumps[j_tr].label].pc - base_pc) / 4u;
                            }
                        }
                        if (tidx < nw && is_brk(code[tidx])) {
                            if (describe_insn(wb, dynamic_sp).gpr_read & rn_mask) break;
                            continue;
                        }
                        break;
                    }
                    if (is_any_branch_or_term(wb) || is_adr(wb)) break;
                    seen++;
                    uint32_t folded = 0u;
                    if (em_peephole_fold_post_index(wa, wb, &folded)) {
                        code[a] = folded;
                        code[b] = NOP_WORD;
                        break;
                    }
                    InsnDesc db = describe_insn(wb, dynamic_sp);
                    if (db.barrier || ((db.gpr_read | db.gpr_write) & rn_mask))
                        break;
                }
                continue;
            }
            /* Pre-index: add/sub rn, rn, #imm ... ldst rt, [rn, #0] */
            if ((wa & 0x1f800000u) == 0x11000000u &&
                bits(wa, 31, 31) != 0u && bits(wa, 29, 29) == 0u &&
                bits(wa, 23, 23) == 0u) {
                uint32_t rd = bits(wa, 4, 0);
                uint32_t rn = bits(wa, 9, 5);
                if (rd != rn || rn == 29u || rn == 31u) continue;
                uint64_t rn_mask = UINT64_C(1) << rn;
                uint32_t seen = 0u;
                for (uint32_t b = a + 1u; b < end && seen < 16u; ++b) {
                    uint32_t wb = code[b];
                    if (is_nop(wb)) continue;
                    seen++;
                    uint32_t folded = 0u;
                    if (em_peephole_fold_pre_index(wa, wb, &folded)) {
                        code[a] = NOP_WORD;
                        code[b] = folded;
                        break;
                    }
                    InsnDesc db = describe_insn(wb, dynamic_sp);
                    if (db.barrier || ((db.gpr_read | db.gpr_write) & rn_mask))
                        break;
                }
            }
        }
    }
}

/* Hoist single-word movz imm16 constants out of single-BB call-free inner loops
 * into an unused caller-saved scratch register (x10, x12..x15). */
static bool rewrite_safe_gpr_uses(uint32_t *w_io, uint32_t old_r, uint32_t new_r) {
    uint32_t w = *w_io;
    bool changed = false;
    if ((w & 0x7fe00000u) == 0x1b000000u || (w & 0xff600000u) == 0x9b200000u) {
        /* 32/64-bit madd/msub/mul and 64-bit smaddl/smsubl/umaddl/umsubl */
        if (bits(w, 9, 5) == old_r) { w = (w & ~(0x1fu << 5)) | (new_r << 5); changed = true; }
        if (bits(w, 20, 16) == old_r) { w = (w & ~(0x1fu << 16)) | (new_r << 16); changed = true; }
        if (bits(w, 14, 10) == old_r && old_r != 31u) { w = (w & ~(0x1fu << 10)) | (new_r << 10); changed = true; }
        *w_io = w;
        return changed;
    }
    if ((w & 0xff60fc00u) == 0x9b407c00u) {
        /* smulh/umulh */
        if (bits(w, 9, 5) == old_r) { w = (w & ~(0x1fu << 5)) | (new_r << 5); changed = true; }
        if (bits(w, 20, 16) == old_r) { w = (w & ~(0x1fu << 16)) | (new_r << 16); changed = true; }
        *w_io = w;
        return changed;
    }
    if (((w & 0x1f200000u) == 0x0b000000u && !bits(w, 29, 29)) ||
        ((w & 0x1f000000u) == 0x0a000000u && bits(w, 30, 29) != 3u) ||
        ((w & 0x7f200000u) == 0x6b000000u && bits(w, 4, 0) == 31u) ||
        (w & 0x7fe0f000u) == 0x1ac02000u) {
        if (bits(w, 9, 5) == old_r) { w = (w & ~(0x1fu << 5)) | (new_r << 5); changed = true; }
        if (bits(w, 20, 16) == old_r) { w = (w & ~(0x1fu << 16)) | (new_r << 16); changed = true; }
        *w_io = w;
        return changed;
    }
    return false;
}

static bool pass_hoist_loop_consts(EmFn *e, MeSec **sec_p, uint32_t base_pc, uint32_t *end_pc_p,
                                   const bool *is_label, const bool *has_reloc,
                                   EmLabelTarget *targets, uint32_t target_count,
                                   EmJumpEntry *jumps, uint32_t jump_count,
                                   bool dynamic_sp, Arena *scratch, bool *expanded_out) {
    *expanded_out = false;
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 6u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_adr(code[p])) return true;
        if ((is_b(code[p]) || is_cond_branch(code[p])) &&
            find_jump_at(jumps, jump_count, base_pc + p * 4u) < 0)
            return true;
    }
    uint32_t *pred_cnt = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    count_preds(base_pc, nw, targets, target_count, jumps, jump_count, pred_cnt);

    for (uint32_t tail = 2u; tail < nw; ++tail) {
        if (!is_cond_branch(code[tail]) || has_reloc[tail]) continue;
        int j_back = -1;
        uint32_t hdr = jump_target_idx(jumps, jump_count, targets, target_count, base_pc, nw, tail, &j_back);
        if (hdr >= tail || tail - hdr > 64u || pred_cnt[hdr] != 2u) continue;
        /* Single-BB loop body: no internal labels, barriers, or exits before tail. */
        bool ok_loop = true;
        uint64_t used_mask = 0u;
        for (uint32_t p = hdr; p <= tail; ++p) {
            if (p > hdr && is_label[p]) { ok_loop = false; break; }
            if (has_reloc[p]) { ok_loop = false; break; }
            if (p < tail) {
                if (is_nop(code[p])) continue;
                InsnDesc dp = describe_insn(code[p], dynamic_sp);
                if (dp.barrier) { ok_loop = false; break; }
                used_mask |= dp.gpr_read | dp.gpr_write;
            } else {
                InsnDesc dp = describe_insn(code[p], dynamic_sp);
                used_mask |= dp.gpr_read | dp.gpr_write;
            }
        }
        if (!ok_loop) continue;
        /* Require exactly 1 entry edge `ep` (an unconditional `b hdr` outside [hdr..tail]). */
        uint32_t ep = nw;
        int j_ep = -1;
        uint32_t entry_cnt = 0u;
        if (hdr > 0u && !is_b(code[hdr - 1u]) && !is_ret(code[hdr - 1u]) &&
            !is_br(code[hdr - 1u]) && !is_brk(code[hdr - 1u])) {
            continue; /* fallthrough entry handled later if needed */
        }
        for (uint32_t j = 0; j < jump_count; ++j) {
            uint32_t l = jumps[j].label;
            if (l >= target_count || !targets[l].placed) continue;
            if (targets[l].pc != base_pc + hdr * 4u) continue;
            if (jumps[j].at < base_pc || jumps[j].at >= end_pc) continue;
            uint32_t src = (jumps[j].at - base_pc) / 4u;
            if (src == tail) continue;
            if (src >= hdr && src <= tail) { entry_cnt = 99u; break; }
            if (!is_b(code[src])) { entry_cnt = 99u; break; }
            ep = src;
            j_ep = (int)j;
            entry_cnt++;
        }
        if (entry_cnt != 1u || ep >= nw || j_ep < 0) continue;

        /* Pick an unused caller-saved scratch register dead on loop exit. */
        static const uint32_t pool[] = {10u, 12u, 13u, 14u, 15u};
        uint32_t sr = 31u;
        for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]); ++pi) {
            uint32_t cand = pool[pi];
            if (used_mask & (UINT64_C(1) << cand)) continue;
            if (reg_dead_from(code, base_pc, nw, tail + 1u, cand, is_label,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                sr = cand;
                break;
            }
        }
        if (sr >= 31u) continue;

        /* Find a hoistable movz imm16 inside [hdr..tail-1]. */
        uint32_t k_hoist = nw;
        uint32_t md_hoist = 31u;
        uint32_t hoist_word = 0u;
        for (uint32_t k = hdr; k < tail; ++k) {
            bool is64 = false;
            uint32_t md = 0, imm = 0;
            if (!is_movz_imm16(code[k], &is64, &md, &imm) || md >= 29u) continue;
            uint64_t mmask = UINT64_C(1) << md;
            bool read_before = false;
            for (uint32_t p = hdr; p < k; ++p) {
                if (is_nop(code[p])) continue;
                if (describe_insn(code[p], dynamic_sp).gpr_read & mmask) { read_before = true; break; }
            }
            if (read_before) continue;
            /* Check all reads of md before next write to md are safe to rewrite. */
            bool has_use = false, all_safe = true;
            for (uint32_t p = k + 1u; p < tail; ++p) {
                if (is_nop(code[p])) continue;
                InsnDesc dp = describe_insn(code[p], dynamic_sp);
                if (dp.gpr_read & mmask) {
                    uint32_t tmp = code[p];
                    if (!rewrite_safe_gpr_uses(&tmp, md, sr)) { all_safe = false; break; }
                    has_use = true;
                }
                if (dp.gpr_write & mmask) break;
            }
            /* Also ensure md is not live out on fallthrough without overwrite. */
            bool written_after = false;
            for (uint32_t p = k + 1u; p < tail; ++p) {
                if (!is_nop(code[p]) && (describe_insn(code[p], dynamic_sp).gpr_write & mmask)) {
                    written_after = true;
                    break;
                }
            }
            if (!written_after && !reg_dead_from(code, base_pc, nw, tail + 1u, md, is_label,
                                                 targets, target_count, jumps, jump_count, dynamic_sp, 0))
                continue;
            if (!has_use || !all_safe) continue;
            k_hoist = k;
            md_hoist = md;
            hoist_word = (code[k] & ~0x1fu) | sr;
            break;
        }
        if (k_hoist >= nw) continue;

        /* Rewrite uses in [k_hoist+1 .. next write] and NOP code[k_hoist]. */
        uint64_t mmask = UINT64_C(1) << md_hoist;
        for (uint32_t p = k_hoist + 1u; p < tail; ++p) {
            if (is_nop(code[p])) continue;
            InsnDesc dp = describe_insn(code[p], dynamic_sp);
            if (dp.gpr_read & mmask) rewrite_safe_gpr_uses(&code[p], md_hoist, sr);
            if (dp.gpr_write & mmask) break;
        }
        code[k_hoist] = NOP_WORD;

        /* Insert hoist_word immediately before ep (`b hdr`), shifting ep forward by 1 word. */
        uint32_t new_nw = nw + 1u;
        uint32_t *old_to_new = ONE_NEW_N(scratch, uint32_t, nw + 1u);
        uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
        uint32_t cur = 0u;
        for (uint32_t p = 0; p < nw; ++p) {
            old_to_new[p] = cur;
            if (p == ep) new_code[cur++] = hoist_word;
            new_code[cur++] = code[p];
        }
        old_to_new[nw] = cur;
        me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
        sec = me_section(e->em->me, e->em->cg->secs.text);
        if (!sec || !me_ok(e->em->me)) return false;
        *sec_p = sec;
        memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
        *end_pc_p = base_pc + new_nw * 4u;
        for (uint32_t i = 0; i < target_count; ++i) {
            if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
            targets[i].pc = base_pc + old_to_new[(targets[i].pc - base_pc) / 4u] * 4u;
        }
        for (uint32_t i = 0; i < jump_count; ++i) {
            if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
            uint32_t idx = (jumps[i].at - base_pc) / 4u;
            jumps[i].at = base_pc + (old_to_new[idx] + (idx == ep ? 1u : 0u)) * 4u;
        }
        for (size_t r = 0; r < sec->nrels; ++r) {
            uint32_t addr = (uint32_t)sec->rels[r].r_address;
            if (addr < base_pc || addr >= end_pc) continue;
            uint32_t idx = (addr - base_pc) / 4u;
            sec->rels[r].r_address = (int32_t)(base_pc + (old_to_new[idx] + (idx == ep ? 1u : 0u)) * 4u);
        }
        *expanded_out = true;
        return true;
    }
    return true;
}

static bool is_free_callee_saved_in_fn(const EmFn *e, const uint32_t *code, uint32_t nw,
                                       uint32_t hdr, uint32_t tail, uint32_t r, bool dynamic_sp) {
    if (!e || !e->plan || e->plan->base != 29) return false;
    if (!(r == 19u || (r >= 22u && r <= 28u))) return false;
    if (e->plan->saved[r] == 0u || (e->plan->reg_homes_mask & (1u << r))) return false;
    uint64_t rmask = UINT64_C(1) << r;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (is_nop(w)) continue;
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.gpr_read & rmask) return false;
        if (d.gpr_write & rmask) {
            /* Only permit epilogue/tail-call restores via `ldp xA, xB, [x29, #off]` outside the loop. */
            if (p >= hdr && p <= tail) return false;
            if ((w & 0xffc003e0u) != 0xa94003a0u) return false;
        }
    }
    return true;
}

static bool hoist_one_loop_movzk(EmFn *e, MeSec **sec_p, uint32_t base_pc, uint32_t *end_pc_p,
                                 const bool *is_label, const bool *has_reloc,
                                 EmLabelTarget *targets, uint32_t target_count,
                                 EmJumpEntry *jumps, uint32_t jump_count,
                                 bool dynamic_sp, Arena *scratch, bool *expanded_out) {
    *expanded_out = false;
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 6u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_adr(code[p])) return true;
        if ((is_b(code[p]) || is_cond_branch(code[p])) &&
            find_jump_at(jumps, jump_count, base_pc + p * 4u) < 0)
            return true;
    }

    /* Candidate loop selection: prefer widest enclosing valid loop with a hoistable movz+movk*. */
    uint32_t best_span = 0u;
    uint32_t best_insert_at = nw;
    bool best_insert_fallthrough = false;
    uint32_t best_sr = 31u;
    uint32_t best_rd = 31u;
    uint32_t best_nw = 0u;
    uint32_t best_idxs[4] = {0};
    uint32_t best_mat_len = 0u;
    uint32_t best_mat[4] = {0};

    for (uint32_t tail = 2u; tail < nw; ++tail) {
        if (!is_cond_branch(code[tail]) || has_reloc[tail]) continue;
        int j_back = -1;
        uint32_t hdr = jump_target_idx(jumps, jump_count, targets, target_count, base_pc, nw, tail, &j_back);
        if (hdr >= tail || tail - hdr > 128u) continue;
        uint32_t span = tail - hdr;
        if (span <= best_span) continue;

        /* Verify no side entry jumps into (hdr, tail], and classify entries to hdr. */
        bool ok_loop = true;
        uint32_t ext_cnt = 0u;
        uint32_t ep = nw;
        for (uint32_t j = 0; j < jump_count; ++j) {
            uint32_t l = jumps[j].label;
            if (l >= target_count || !targets[l].placed) continue;
            uint32_t tpc = targets[l].pc;
            if (tpc < base_pc || tpc >= end_pc) continue;
            uint32_t dst = (tpc - base_pc) / 4u;
            if (jumps[j].at < base_pc || jumps[j].at >= end_pc) {
                if (dst >= hdr && dst <= tail) { ok_loop = false; break; }
                continue;
            }
            uint32_t src = (jumps[j].at - base_pc) / 4u;
            if (dst > hdr && dst <= tail) {
                if (src < hdr || src > tail) { ok_loop = false; break; }
            } else if (dst == hdr) {
                if (src < hdr || src > tail) {
                    if (!is_b(code[src]) || has_reloc[src]) { ok_loop = false; break; }
                    ep = src;
                    ext_cnt++;
                }
            }
        }
        if (!ok_loop) continue;

        bool has_fallthrough = (hdr == 0u) ||
            (!is_b(code[hdr - 1u]) && !is_ret(code[hdr - 1u]) &&
             !is_br(code[hdr - 1u]) && !is_brk(code[hdr - 1u]));
        uint32_t insert_at = nw;
        bool insert_fallthrough = false;
        if (!has_fallthrough && ext_cnt == 1u && ep < nw) {
            insert_at = ep;
            insert_fallthrough = false;
        } else if (has_fallthrough && ext_cnt == 0u) {
            insert_at = hdr;
            insert_fallthrough = true;
        } else {
            continue;
            continue;
        }

        /* Collect used regs, call presence, and all loop exit targets. */
        uint64_t loop_used = 0u;
        bool loop_has_call = false;
        uint32_t exits[32];
        uint32_t n_exits = 0u;
        if (tail + 1u < nw) exits[n_exits++] = tail + 1u;
        for (uint32_t p = hdr; p <= tail; ++p) {
            uint32_t w = code[p];
            if (is_nop(w)) continue;
            if (is_br(w)) { ok_loop = false; break; }
            if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) {
                loop_has_call = true;
                continue;
            }
            if (is_b(w) || is_cond_branch(w)) {
                int jp = -1;
                uint32_t ti = jump_target_idx(jumps, jump_count, targets, target_count, base_pc, nw, p, &jp);
                if (ti >= nw) { ok_loop = false; break; }
                if (ti < hdr || ti > tail) {
                    bool dup = false;
                    for (uint32_t k = 0; k < n_exits; ++k) if (exits[k] == ti) { dup = true; break; }
                    if (!dup) {
                        if (n_exits >= 32u) { ok_loop = false; break; }
                        exits[n_exits++] = ti;
                    }
                }
                InsnDesc dp = describe_insn(w, dynamic_sp);
                loop_used |= dp.gpr_read | dp.gpr_write;
                continue;
            }
            if (is_ret(w) || is_brk(w)) {
                bool dup = false;
                for (uint32_t k = 0; k < n_exits; ++k) if (exits[k] == p) { dup = true; break; }
                if (!dup) {
                    if (n_exits >= 32u) { ok_loop = false; break; }
                    exits[n_exits++] = p;
                }
                continue;
            }
            InsnDesc dp = describe_insn(w, dynamic_sp);
            if (dp.barrier) { ok_loop = false; break; }
            loop_used |= dp.gpr_read | dp.gpr_write;
        }
        if (!ok_loop) continue;

        /* Pick a free loop-unclobbered register: prefer dead caller-saved (if call-free),
         * else an already-saved callee-saved register unused in the function body. */
        uint32_t sr = 31u;
        if (!loop_has_call) {
            static const uint32_t cpool[] = {12u, 15u, 10u, 13u, 14u};
            for (size_t pi = 0; pi < sizeof(cpool) / sizeof(cpool[0]); ++pi) {
                uint32_t cand = cpool[pi];
                if (loop_used & (UINT64_C(1) << cand)) continue;
                bool dead_all = true;
                for (uint32_t ei = 0; ei < n_exits; ++ei) {
                    if (!reg_dead_from(code, base_pc, nw, exits[ei], cand, is_label,
                                       targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                        dead_all = false;
                        break;
                    }
                }
                if (dead_all) { sr = cand; break; }
            }
        }
        if (sr >= 31u) {
            static const uint32_t kpool[] = {19u, 22u, 23u, 24u, 25u, 26u, 27u, 28u};
            for (size_t pi = 0; pi < sizeof(kpool) / sizeof(kpool[0]); ++pi) {
                uint32_t cand = kpool[pi];
                if (loop_used & (UINT64_C(1) << cand)) continue;
                if (is_free_callee_saved_in_fn(e, code, nw, hdr, tail, cand, dynamic_sp)) {
                    sr = cand;
                    break;
                }
            }
        }
        if (sr >= 31u) continue;

        /* Scan [hdr..tail) for an invariant movz + movk* (2..4 words, including 64-bit magic constants). */
        for (uint32_t p = hdr; p < tail; ++p) {
            if (has_reloc[p]) continue;
            bool sf = false;
            uint32_t rd = 0, hw = 0, imm = 0;
            if (!is_movz_any(code[p], &sf, &rd, &hw, &imm) || rd >= 29u) continue;
            uint64_t val = (uint64_t)imm << (hw * 16u);
            uint32_t idxs[4] = {p, 0u, 0u, 0u};
            uint32_t n_w = 1u;
            uint64_t rmask = UINT64_C(1) << rd;
            for (uint32_t q = p + 1u, step = 0u; step < 6u && q < tail && n_w < 4u; ++step, ++q) {
                if (is_label[q] || has_reloc[q]) break;
                uint32_t wq = code[q];
                if (is_nop(wq)) continue;
                if (is_any_branch_or_term(wq)) break;
                bool sf2 = false;
                uint32_t rd2 = 0, hw2 = 0, imm2 = 0;
                if (is_movk_any(wq, &sf2, &rd2, &hw2, &imm2) && rd2 == rd && sf2 == sf) {
                    uint64_t sh = (uint64_t)(hw2 * 16u);
                    val = (val & ~(UINT64_C(0xffff) << sh)) | ((uint64_t)imm2 << sh);
                    if (!sf) val &= UINT32_MAX;
                    idxs[n_w++] = q;
                    continue;
                }
                InsnDesc dq = describe_insn(wq, dynamic_sp);
                if (dq.barrier || ((dq.gpr_read | dq.gpr_write) & rmask)) break;
            }
            if (n_w < 2u) continue;
            uint32_t last_k = idxs[n_w - 1u];
            bool ok_uses = true, has_use = false, written_after = false;
            uint32_t end_bb = nw;
            for (uint32_t u = last_k + 1u; u < nw; ++u) {
                if (is_label[u]) { end_bb = u; break; }
                uint32_t wu = code[u];
                if (is_nop(wu)) continue;
                if (is_any_branch_or_term(wu)) { end_bb = u; break; }
                if (has_reloc[u]) { ok_uses = false; break; }
                InsnDesc du = describe_insn(wu, dynamic_sp);
                if (du.barrier) { ok_uses = false; break; }
                if (du.gpr_read & rmask) {
                    uint32_t tmp = wu;
                    if (!rewrite_safe_gpr_uses(&tmp, rd, sr)) { ok_uses = false; break; }
                    has_use = true;
                }
                if (du.gpr_write & rmask) { written_after = true; break; }
            }
            if (!ok_uses || !has_use) continue;
            if (!written_after) {
                if (end_bb >= nw) continue;
                uint32_t check_pc = end_bb;
                if (is_b(code[end_bb])) {
                    int jb = find_jump_at(jumps, jump_count, base_pc + end_bb * 4u);
                    if (jb < 0 || jumps[jb].label >= target_count || !targets[jumps[jb].label].placed ||
                        targets[jumps[jb].label].pc < base_pc || targets[jumps[jb].label].pc >= end_pc)
                        continue;
                    check_pc = (targets[jumps[jb].label].pc - base_pc) / 4u;
                } else if (is_ret(code[end_bb]) || is_brk(code[end_bb])) {
                    if (!reg_dead_from(code, base_pc, nw, end_bb, rd, is_label,
                                       targets, target_count, jumps, jump_count, dynamic_sp, 0))
                        continue;
                    check_pc = nw;
                } else if (is_cond_branch(code[end_bb])) {
                    /* Safe when rd is unread everywhere else in the loop body and dead on all loop exits. */
                    bool unread_elsewhere = true;
                    for (uint32_t m = hdr; m <= tail; ++m) {
                        if (m >= p && m < end_bb) continue;
                        if (is_nop(code[m])) continue;
                        if (describe_insn(code[m], dynamic_sp).gpr_read & rmask) {
                            unread_elsewhere = false;
                            break;
                        }
                    }
                    if (!unread_elsewhere) continue;
                    bool dead_all_exits = true;
                    for (uint32_t ei = 0; ei < n_exits; ++ei) {
                        if (!reg_dead_from(code, base_pc, nw, exits[ei], rd, is_label,
                                           targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                            dead_all_exits = false;
                            break;
                        }
                    }
                    if (!dead_all_exits) continue;
                    check_pc = nw;
                }
                if (check_pc < nw && !reg_dead_from(code, base_pc, nw, check_pc, rd, is_label,
                                                    targets, target_count, jumps, jump_count,
                                                    dynamic_sp, 0))
                    continue;
            }
            uint32_t mat[4];
            uint32_t nmat = 0u;
            for (uint32_t hwi = 0u; hwi < (sf ? 4u : 2u); ++hwi) {
                uint32_t chunk = (uint32_t)((val >> (hwi * 16u)) & 0xffffu);
                if (!chunk) continue;
                mat[nmat] = nmat == 0u ? encode_movz(sf, sr, hwi, chunk)
                                       : encode_movk(sf, sr, hwi, chunk);
                nmat++;
            }
            if (nmat < 2u || nmat > 4u) continue;
            best_span = span;
            best_insert_at = insert_at;
            best_insert_fallthrough = insert_fallthrough;
            best_sr = sr;
            best_rd = rd;
            best_nw = n_w;
            for (uint32_t k = 0; k < n_w; ++k) best_idxs[k] = idxs[k];
            best_mat_len = nmat;
            for (uint32_t k = 0; k < nmat; ++k) best_mat[k] = mat[k];
            break;
        }
    }
    if (best_span == 0u || best_insert_at >= nw || best_sr >= 31u) return true;

    /* Rewrite uses in (last_k .. overwrite] and NOP the original movz+movk* chain. */
    uint64_t rmask = UINT64_C(1) << best_rd;
    for (uint32_t u = best_idxs[best_nw - 1u] + 1u; u < nw; ++u) {
        if (is_label[u]) break;
        uint32_t wu = code[u];
        if (is_nop(wu)) continue;
        if (is_any_branch_or_term(wu)) break;
        InsnDesc du = describe_insn(wu, dynamic_sp);
        if (du.gpr_read & rmask) rewrite_safe_gpr_uses(&code[u], best_rd, best_sr);
        if (du.gpr_write & rmask) break;
    }
    for (uint32_t k = 0; k < best_nw; ++k) code[best_idxs[k]] = NOP_WORD;

    /* Insert best_mat[0..best_mat_len-1] into the dedicated preheader slot. */
    uint32_t new_nw = nw + best_mat_len;
    uint32_t *old_to_new_tgt = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t *old_to_new_ins = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
    uint32_t cur = 0u;
    for (uint32_t p = 0; p < nw; ++p) {
        if (p == best_insert_at) {
            if (!best_insert_fallthrough) old_to_new_tgt[p] = cur;
            for (uint32_t k = 0; k < best_mat_len; ++k) new_code[cur++] = best_mat[k];
            if (best_insert_fallthrough) old_to_new_tgt[p] = cur;
            old_to_new_ins[p] = cur;
        } else {
            old_to_new_tgt[p] = cur;
            old_to_new_ins[p] = cur;
        }
        new_code[cur++] = code[p];
    }
    old_to_new_tgt[nw] = cur;
    old_to_new_ins[nw] = cur;

    for (uint32_t k = 0; k < best_mat_len; ++k) me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
    sec = me_section(e->em->me, e->em->cg->secs.text);
    if (!sec || !me_ok(e->em->me)) return false;
    *sec_p = sec;
    memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
    *end_pc_p = base_pc + new_nw * 4u;
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        targets[i].pc = base_pc + old_to_new_tgt[(targets[i].pc - base_pc) / 4u] * 4u;
    }
    for (uint32_t i = 0; i < jump_count; ++i) {
        if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
        jumps[i].at = base_pc + old_to_new_ins[(jumps[i].at - base_pc) / 4u] * 4u;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        sec->rels[r].r_address = (int32_t)(base_pc + old_to_new_ins[(addr - base_pc) / 4u] * 4u);
    }
    *expanded_out = true;
    return true;
}

/* Hoist invariant 2..4-word movz+movk* sequences (including 64-bit magic-division
 * multipliers) out of loops into a preheader, and hoist repeated movz+movk*
 * constants across multi-BB functions into an unused caller-saved scratch register. */
static bool pass_hoist_loop_movzk(EmFn *e, MeSec **sec_p, uint32_t base_pc, uint32_t *end_pc_p,
                                  const bool *is_label, const bool *has_reloc,
                                  EmLabelTarget *targets, uint32_t target_count,
                                  EmJumpEntry *jumps, uint32_t jump_count,
                                  bool dynamic_sp, Arena *scratch) {
    /* 1. Hoist invariant movz+movk* chains (up to 4 words) directly into loop preheaders. */
    const bool *cur_lbl = is_label;
    const bool *cur_rel = has_reloc;
    for (int iter = 0; iter < 4; ++iter) {
        bool expanded = false;
        if (!hoist_one_loop_movzk(e, sec_p, base_pc, end_pc_p, cur_lbl, cur_rel,
                                  targets, target_count, jumps, jump_count,
                                  dynamic_sp, scratch, &expanded))
            return false;
        if (!expanded) break;
        MeSec *sec = *sec_p;
        uint32_t end_pc = *end_pc_p;
        uint32_t nw = (end_pc - base_pc) / 4u;
        bool *nlbl = ONE_NEW_N(scratch, bool, nw + 1u);
        bool *nrel = ONE_NEW_N(scratch, bool, nw + 1u);
        for (uint32_t i = 0; i < jump_count; ++i) {
            uint32_t l = jumps[i].label;
            if (l >= target_count || !targets[l].placed) continue;
            if (targets[l].pc < base_pc || targets[l].pc > end_pc) continue;
            nlbl[(targets[l].pc - base_pc) / 4u] = true;
        }
        for (size_t r = 0; r < sec->nrels; ++r) {
            uint32_t addr = (uint32_t)sec->rels[r].r_address;
            if (addr >= base_pc && addr < end_pc) nrel[(addr - base_pc) / 4u] = true;
        }
        cur_lbl = nlbl;
        cur_rel = nrel;
    }
    is_label = cur_lbl;
    has_reloc = cur_rel;

    /* 2. Whole-function hoisting of repeated 2..4-word movz+movk* constants. */
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 12u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    /* Bail if any branch targets inside our range from before base_pc, or uses adrp/inline branch. */
    for (uint32_t j = 0; j < jump_count; ++j) {
        if (jumps[j].at < base_pc && jumps[j].label < target_count &&
            targets[jumps[j].label].placed && targets[jumps[j].label].pc >= base_pc &&
            targets[jumps[j].label].pc < end_pc)
            return true;
    }
    uint64_t used_mask = 0u;
    uint32_t bl_sites[8];
    uint32_t n_bls = 0u;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if ((w & 0x9f000000u) == 0x10000000u) {
            /* Allow local switch jump-table `adr xT, table; add xT, xT, idx, lsl #2; br xT`
             * only if no bl/blr lies between adr and the end of its immediate `b` table. */
            if (p + 2u >= nw) return true;
            uint32_t rd = bits(w, 4, 0);
            int64_t imm = (int64_t)((int32_t)(((bits(w, 23, 5) << 2) | bits(w, 30, 29)) << 11) >> 11);
            if (imm != 12 || !is_br(code[p + 2u]) || bits(code[p + 2u], 9, 5) != rd)
                return true;
            if ((code[p + 1u] & 0xffe0fc00u) != 0x8b000800u ||
                bits(code[p + 1u], 4, 0) != rd || bits(code[p + 1u], 9, 5) != rd)
                return true;
        } else if (is_br(w)) {
            if (p < 2u || (code[p - 2u] & 0x9f000000u) != 0x10000000u) return true;
        }
        if ((is_b(w) || is_cond_branch(w)) &&
            find_jump_at(jumps, jump_count, base_pc + p * 4u) < 0)
            return true;
        if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) {
            if (n_bls >= 4u || p + 1u >= nw || is_label[p + 1u] || has_reloc[p + 1u])
                return true;
            bl_sites[n_bls++] = p;
        }
        if (is_nop(w)) continue;
        InsnDesc d = describe_insn(w, dynamic_sp);
        used_mask |= d.gpr_read | d.gpr_write;
    }
    static const uint32_t pool[] = {12u, 14u, 15u, 10u, 13u};
    uint32_t sr = 31u;
    for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]); ++pi) {
        if (!(used_mask & (UINT64_C(1) << pool[pi]))) { sr = pool[pi]; break; }
    }
    if (sr >= 31u) return true;

    typedef struct MovzkSite {
        bool is64;
        uint64_t val;
        uint32_t rd;
        uint32_t n_words;
        uint32_t idx[4];
    } MovzkSite;
    enum { MAX_SITES = 64 };
    MovzkSite sites[MAX_SITES];
    uint32_t n_sites = 0u;

    for (uint32_t p = 0; p < nw && n_sites < MAX_SITES; ++p) {
        if (has_reloc[p]) continue;
        bool sf = false;
        uint32_t rd = 0, hw = 0, imm = 0;
        if (!is_movz_any(code[p], &sf, &rd, &hw, &imm) || rd >= 29u) continue;
        uint64_t val = (uint64_t)imm << (hw * 16u);
        uint32_t idxs[4] = {p, 0u, 0u, 0u};
        uint32_t n_w = 1u;
        uint64_t rmask = UINT64_C(1) << rd;
        uint32_t q = p + 1u;
        for (int step = 0; step < 6 && q < nw && n_w < 4u; ++step, ++q) {
            if (is_label[q] || has_reloc[q]) break;
            uint32_t wq = code[q];
            if (is_nop(wq)) continue;
            if (is_b(wq) || is_cond_branch(wq) || is_bl(wq) || is_ret(wq) ||
                is_brk(wq) || (wq & 0xfffffc1fu) == 0xd63f0000u)
                break;
            bool sf2 = false;
            uint32_t rd2 = 0, hw2 = 0, imm2 = 0;
            if (is_movk_any(wq, &sf2, &rd2, &hw2, &imm2) && rd2 == rd && sf2 == sf) {
                uint64_t sh = (uint64_t)(hw2 * 16u);
                val = (val & ~(UINT64_C(0xffff) << sh)) | ((uint64_t)imm2 << sh);
                if (!sf) val &= UINT32_MAX;
                idxs[n_w++] = q;
                continue;
            }
            InsnDesc dq = describe_insn(wq, dynamic_sp);
            if (dq.barrier || ((dq.gpr_read | dq.gpr_write) & rmask)) break;
        }
        if (n_w < 2u) continue;
        /* Verify all uses of rd after the last movk (before overwrite or exit) are rewritable. */
        uint32_t last_k = idxs[n_w - 1u];
        bool ok_uses = true, has_use = false, written_after = false;
        uint32_t end_bb = nw;
        for (uint32_t u = last_k + 1u; u < nw; ++u) {
            if (is_label[u]) { end_bb = u; break; }
            uint32_t wu = code[u];
            if (is_nop(wu)) continue;
            if (is_b(wu) || is_cond_branch(wu) || is_bl(wu) || is_ret(wu) ||
                is_brk(wu) || (wu & 0xfffffc1fu) == 0xd63f0000u) {
                end_bb = u;
                break;
            }
            if (has_reloc[u]) { ok_uses = false; break; }
            InsnDesc du = describe_insn(wu, dynamic_sp);
            if (du.barrier) { ok_uses = false; break; }
            if (du.gpr_read & rmask) {
                uint32_t tmp = wu;
                if (!rewrite_safe_gpr_uses(&tmp, rd, sr)) { ok_uses = false; break; }
                has_use = true;
            }
            if (du.gpr_write & rmask) { written_after = true; break; }
        }
        if (!ok_uses || !has_use) continue;
        if (!written_after && end_bb < nw) {
            uint32_t check_pc = end_bb;
            if (is_b(code[end_bb])) {
                int jb = find_jump_at(jumps, jump_count, base_pc + end_bb * 4u);
                if (jb < 0 || jumps[jb].label >= target_count || !targets[jumps[jb].label].placed ||
                    targets[jumps[jb].label].pc < base_pc || targets[jumps[jb].label].pc >= end_pc)
                    continue;
                check_pc = (targets[jumps[jb].label].pc - base_pc) / 4u;
            } else if (is_cond_branch(code[end_bb])) {
                continue;
            } else if (is_ret(code[end_bb]) || is_brk(code[end_bb])) {
                check_pc = nw; /* dead */
            } else {
                continue;
            }
            if (check_pc < nw && !reg_dead_from(code, base_pc, nw, check_pc, rd, is_label,
                                                targets, target_count, jumps, jump_count,
                                                dynamic_sp, 0))
                continue;
        }
        MovzkSite st = {.is64 = sf, .val = val, .rd = rd, .n_words = n_w};
        for (uint32_t k = 0; k < n_w; ++k) st.idx[k] = idxs[k];
        sites[n_sites++] = st;
    }
    if (n_sites < 3u) return true;

    /* Pick the most frequent (is64, val) constant that encodes in <= 4 words. */
    uint32_t best_cnt = 0u;
    bool best_is64 = true;
    uint64_t best_val = 0u;
    uint32_t best_mat_len = 0u;
    uint32_t best_mat[4];
    for (uint32_t i = 0; i < n_sites; ++i) {
        uint32_t cnt = 0u;
        for (uint32_t j = 0; j < n_sites; ++j)
            if (sites[j].is64 == sites[i].is64 && sites[j].val == sites[i].val) cnt++;
        if (cnt <= best_cnt) continue;
        uint32_t mat[4];
        uint32_t nmat = 0u;
        for (uint32_t hw = 0u; hw < (sites[i].is64 ? 4u : 2u); ++hw) {
            uint32_t chunk = (uint32_t)((sites[i].val >> (hw * 16u)) & 0xffffu);
            if (!chunk) continue;
            mat[nmat] = nmat == 0u ? encode_movz(sites[i].is64, sr, hw, chunk)
                                   : encode_movk(sites[i].is64, sr, hw, chunk);
            nmat++;
        }
        if (nmat < 2u || nmat > 4u) continue;
        best_cnt = cnt;
        best_is64 = sites[i].is64;
        best_val = sites[i].val;
        best_mat_len = nmat;
        memcpy(best_mat, mat, sizeof(mat));
    }
    if (best_cnt < 3u || best_cnt < n_bls + 2u) return true;

    /* Rewrite all matching sites and NOP their movz/movk chains. */
    for (uint32_t i = 0; i < n_sites; ++i) {
        if (sites[i].is64 != best_is64 || sites[i].val != best_val) continue;
        uint32_t rd = sites[i].rd;
        uint64_t rmask = UINT64_C(1) << rd;
        for (uint32_t u = sites[i].idx[sites[i].n_words - 1u] + 1u; u < nw; ++u) {
            if (is_label[u]) break;
            uint32_t wu = code[u];
            if (is_nop(wu)) continue;
            if (is_b(wu) || is_cond_branch(wu) || is_bl(wu) || is_ret(wu) ||
                is_brk(wu) || (wu & 0xfffffc1fu) == 0xd63f0000u)
                break;
            InsnDesc du = describe_insn(wu, dynamic_sp);
            if (du.gpr_read & rmask) rewrite_safe_gpr_uses(&code[u], rd, sr);
            if (du.gpr_write & rmask) break;
        }
        for (uint32_t k = 0; k < sites[i].n_words; ++k) code[sites[i].idx[k]] = NOP_WORD;
    }

    /* Insert best_mat at index 0 (before entry label) and immediately after every bl/blr. */
    uint32_t extra = best_mat_len * (1u + n_bls);
    uint32_t new_nw = nw + extra;
    uint32_t *old_to_new = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
    uint32_t cur = 0u;
    for (uint32_t k = 0; k < best_mat_len; ++k) new_code[cur++] = best_mat[k];
    for (uint32_t p = 0; p < nw; ++p) {
        old_to_new[p] = cur;
        new_code[cur++] = code[p];
        for (uint32_t bi = 0; bi < n_bls; ++bi) {
            if (bl_sites[bi] == p) {
                for (uint32_t k = 0; k < best_mat_len; ++k) new_code[cur++] = best_mat[k];
                break;
            }
        }
    }
    old_to_new[nw] = cur;
    for (uint32_t k = 0; k < extra; ++k) me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
    sec = me_section(e->em->me, e->em->cg->secs.text);
    if (!sec || !me_ok(e->em->me)) return false;
    *sec_p = sec;
    memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
    *end_pc_p = base_pc + new_nw * 4u;
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        targets[i].pc = base_pc + old_to_new[(targets[i].pc - base_pc) / 4u] * 4u;
    }
    for (uint32_t i = 0; i < jump_count; ++i) {
        if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
        jumps[i].at = base_pc + old_to_new[(jumps[i].at - base_pc) / 4u] * 4u;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        sec->rels[r].r_address = (int32_t)(base_pc + old_to_new[(addr - base_pc) / 4u] * 4u);
    }
    return true;
}

/* Compact out dead NOP_WORDs in [base_pc, end_pc) after post-layout peepholes,
 * keeping relocs, jump-table blocks, and inline-branch spans intact. */
static bool pass_compact_nops(EmFn *e, MeSec *sec, uint32_t base_pc, uint32_t end_pc,
                              uint32_t *body_pc, EmLabelTarget *targets, uint32_t target_count,
                              EmJumpEntry *jumps, uint32_t jump_count) {
    if (!e || !sec || !sec->data || base_pc >= end_pc || ((base_pc | end_pc) & 3u)) return true;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 2u || nw > 16384u) return true;
    const uint32_t *code = (const uint32_t *)(sec->data + base_pc);
    bool any_nop = false;
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_nop(code[p])) { any_nop = true; break; }
    }
    if (!any_nop) return true;
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        if (sec->rels[r].r_length != 2 || (addr & 3u) != 0u) return true;
        uint32_t rt = sec->rels[r].r_type;
        if (rt != ARM64_RELOC_BRANCH26 && rt != ARM64_RELOC_PAGE21 &&
            rt != ARM64_RELOC_PAGEOFF12 && rt != ARM64_RELOC_GOT_LOAD_PAGE21 &&
            rt != ARM64_RELOC_GOT_LOAD_PAGEOFF12)
            return true;
    }
    for (uint32_t p = 0; p < nw; ++p) {
        if (is_adr(code[p])) return true;
    }
    Arena *scratch = e->cx->scratch;
    bool *drop = ONE_NEW_N(scratch, bool, nw);
    /* The jump index becomes the old-to-new word map after marking. */
    uint32_t *old_to_new_w = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    index_jumps(old_to_new_w, base_pc, nw, jumps, jump_count);
    uint16_t *keep_end = ONE_NEW_N(scratch, uint16_t, nw);
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (old_to_new_w[p] || (!is_cond_branch(w) && !is_b(w))) continue;
        uint32_t dw = inline_branch_target(w, p);
        if (dw > nw) return true;
        uint32_t lo = p < dw ? p : dw, hi = p < dw ? dw : p;
        if (keep_end[lo] < hi) keep_end[lo] = (uint16_t)hi;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        uint32_t p = (addr - base_pc) / 4u;
        if (keep_end[p] <= p) keep_end[p] = (uint16_t)(p + 1u);
    }
    uint32_t drop_count = 0u, end = 0;
    for (uint32_t p = 0; p < nw; ++p) {
        if (keep_end[p] > end) end = keep_end[p];
        if (p >= end && is_nop(code[p])) {
            drop[p] = true;
            drop_count++;
        }
    }
    if (!drop_count) return true;
    /* Keep the final word if every word would be dropped. */
    if (drop_count == nw) {
        drop[nw - 1u] = false;
        drop_count--;
        if (!drop_count) return true;
    }
    uint32_t cursor = 0u;
    for (uint32_t p = 0; p < nw; ++p) {
        old_to_new_w[p] = cursor;
        if (!drop[p]) cursor++;
    }
    old_to_new_w[nw] = cursor;
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed) continue;
        if (targets[i].pc < base_pc || targets[i].pc >= end_pc) continue;
        uint32_t old_w = (targets[i].pc - base_pc) / 4u;
        if (cursor > 0u && old_to_new_w[old_w] >= cursor) return true;
    }
    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, cursor);
    uint32_t dst = 0u;
    for (uint32_t p = 0; p < nw; ++p) {
        if (!drop[p]) new_code[dst++] = code[p];
    }
    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed) continue;
        if (targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        uint32_t old_w = (targets[i].pc - base_pc) / 4u;
        targets[i].pc = base_pc + old_to_new_w[old_w] * 4u;
    }
    for (uint32_t i = 0; i < jump_count; ++i) {
        if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
        uint32_t old_w = (jumps[i].at - base_pc) / 4u;
        jumps[i].at = base_pc + old_to_new_w[old_w] * 4u;
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        uint32_t old_w = (addr - base_pc) / 4u;
        sec->rels[r].r_address = (int32_t)(base_pc + old_to_new_w[old_w] * 4u);
    }
    *body_pc = base_pc + old_to_new_w[(*body_pc - base_pc) / 4u] * 4u;
    memcpy(sec->data + base_pc, new_code, cursor * 4u);
    sec->len = base_pc + cursor * 4u;
    return true;
}

/* ---- Pass 5: Shrink-wrap pure caller-saved fast-return entry path ---- */

/* Move a standard prologue (`stp x29, x30; mov x29, sp; sub sp, #F; stp callee-saved`)
 * past a pure caller-saved early-return guard so the fast path executes zero frame
 * setup/teardown and zero memory ops. `em_unwind.c` skips call-free pre-prologue code
 * and records the exact prologue right at the slow-path entry. */
static void pass_shrink_wrap_fast_exit(EmFn *e, MeSec *sec, uint32_t base_pc, uint32_t end_pc,
                                       const EmLabelTarget *targets, uint32_t target_count,
                                       EmJumpEntry *jumps, uint32_t *jump_count) {
    if (!e || !e->em || !e->f || !e->plan || !e->abi || !sec || !sec->data) return;
    if (e->frame != EM_SYNC || e->em->debug || e->em->dbg) return;
    if (e->plan->frameless || e->plan->dynamic_sp || !e->f->symbol) return;
    if (e->abi->is_c && e->f->sig && e->f->sig->result_count &&
        e->f->sig->results[0].conv == IR_OUT_AUTORELEASED)
        return;

    char sym_buf[512];
    int sn = snprintf(sym_buf, sizeof(sym_buf), "_%s", e->f->symbol);
    if (sn <= 1 || (size_t)sn >= sizeof(sym_buf)) return;
    int si = me_find_sym(e->em->me, sym_buf);
    if (si < 0) return;
    uint32_t fn_start = (uint32_t)e->em->me->syms[si].sec_off;
    if (fn_start >= base_pc || ((base_pc - fn_start) & 3u) != 0u) return;
    uint32_t prol_n = (base_pc - fn_start) / 4u;
    if (prol_n < 3u || prol_n > 16u) return;

    uint32_t *all_code = (uint32_t *)(sec->data + fn_start);
    /* Validate exact standard prologue: stp x29,x30,[sp,#-16]!; mov x29,sp; [sub sp,sp,#imm]; stp saved.
     * Scan forward from `fn_start` stopping at the first non-prologue instruction so functions
     * whose entry block has no placed label still shrink-wrap cleanly. */
    if (all_code[0] != 0xa9bf7bfdu || all_code[1] != 0x910003fdu) return;
    uint32_t max_prol = (end_pc - fn_start) / 4u;
    if (max_prol > 16u) max_prol = 16u;
    uint32_t p_idx = 2u;
    bool has_sub_sp = false;
    if (p_idx < max_prol && (all_code[p_idx] & 0xff8003ffu) == 0xd10003ffu) {
        has_sub_sp = true;
        p_idx++;
    }
    uint32_t save_words[16];
    uint32_t n_saves = 0;
    for (; p_idx < max_prol; ++p_idx) {
        uint32_t w = all_code[p_idx];
        bool is_gpr_stp = (w & 0xffc003e0u) == 0xa90003a0u; /* stp xA, xB, [x29, #off] */
        bool is_fpr_stp = (w & 0xffc003e0u) == 0x6d0003a0u; /* stp dA, dB, [x29, #off] */
        if (!is_gpr_stp && !is_fpr_stp) break;
        uint32_t rt1 = bits(w, 4, 0), rt2 = bits(w, 14, 10);
        if (is_gpr_stp && (rt1 < 19u || rt1 > 28u || rt2 < 19u || rt2 > 28u)) return;
        if (is_fpr_stp && (rt1 < 8u || rt1 > 15u || rt2 < 8u || rt2 > 15u)) return;
        save_words[n_saves++] = w;
    }
    prol_n = p_idx;
    base_pc = fn_start + prol_n * 4u;
    if (base_pc >= end_pc) return;

    /* Require no relocations in [fn_start, base_pc). */
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr >= fn_start && addr < base_pc) return;
    }

    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 4u) return;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    uint64_t callee_gpr_mask = 0u;
    for (uint32_t r = 19u; r <= 30u; ++r) {
        if (e->abi->may_throw && r == 21u) continue;
        callee_gpr_mask |= UINT64_C(1) << r;
    }
    uint32_t callee_fpr_mask = 0xff00u; /* d8..d15 */

    /* Scan header [0..br_idx] ending in a conditional branch jumping forward to `slow_idx`. */
    uint32_t br_idx = UINT32_MAX;
    for (uint32_t i = 0; i < nw && i < 12u; ++i) {
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if (is_cond_branch(w)) { br_idx = i; break; }
        if (is_b(w) || is_ret(w) || is_br(w) || is_brk(w)) return;
        InsnDesc d = describe_insn(w, false);
        if (d.barrier || d.mem_load || d.mem_store || d.reads_sp || d.writes_sp) return;
        if ((d.gpr_read | d.gpr_write) & callee_gpr_mask) return;
        if ((d.fpr_read | d.fpr_write) & callee_fpr_mask) return;
    }
    if (br_idx == UINT32_MAX) return;
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr >= base_pc && addr <= base_pc + br_idx * 4u) return;
    }
    int ji = find_jump_at(jumps, *jump_count, base_pc + br_idx * 4u);
    if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) return;
    uint32_t slow_pc = targets[jumps[ji].label].pc;
    if (slow_pc <= base_pc + br_idx * 4u || slow_pc >= end_pc || ((slow_pc - base_pc) & 3u) != 0u) return;
    uint32_t slow_idx = (slow_pc - base_pc) / 4u;
    if (slow_idx <= br_idx + 1u) return;

    /* Find the fast-exit `ret` immediately after the header branch, plus any trailing NOPs.
     * Supports both contiguous `[hdr][fast][ret][NOPs][prologue]slow_pc` and throwing/cold-split
     * `[hdr][fast][ret][NOPs][prologue][b slow_pc]...[cold]...[slow_pc]`. */
    uint32_t ret_idx = br_idx + 1u;
    while (ret_idx < slow_idx && ret_idx <= br_idx + 48u && !is_ret(code[ret_idx])) {
        if (is_b(code[ret_idx]) || is_cond_branch(code[ret_idx]) || is_br(code[ret_idx]) || is_brk(code[ret_idx]))
            return;
        ret_idx++;
    }
    if (ret_idx >= slow_idx || ret_idx <= br_idx || !is_ret(code[ret_idx])) return;

    uint32_t region_end_idx = ret_idx + 1u;
    while (region_end_idx < slow_idx && is_nop(code[region_end_idx])) region_end_idx++;
    bool need_slow_b = (region_end_idx < slow_idx);
    uint32_t region_end_pc = base_pc + region_end_idx * 4u;

    /* Ensure no label/jump target or relocation falls inside (base_pc, region_end_pc). */
    for (uint32_t j = 0; j < *jump_count; ++j) {
        if (jumps[j].label >= target_count || !targets[jumps[j].label].placed) continue;
        uint32_t tpc = targets[jumps[j].label].pc;
        if (tpc > base_pc && tpc < region_end_pc) return;
        if (tpc == base_pc) return; /* loop back to entry block: cannot skip prologue */
    }
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr > base_pc + br_idx * 4u && addr < region_end_pc) return;
    }
    /* Ensure no inline branch outside [fn_start, region_end_pc) hits inside [fn_start, region_end_pc). */
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (!is_b(w) && !is_cond_branch(w)) continue;
        if (find_jump_at(jumps, *jump_count, base_pc + p * 4u) >= 0) continue;
        int64_t delta = is_b(w) ? (int64_t)((int32_t)(w << 6) >> 6) * 4
                      : is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                 : (int64_t)((int32_t)(w << 8) >> 13) * 4;
        int64_t dest = (int64_t)(base_pc + p * 4u) + delta;
        if (dest >= (int64_t)fn_start && dest < (int64_t)region_end_pc) return;
    }

    uint32_t out_fast[48];
    uint32_t n_fast = 0;
    bool seen_save_ldp[16];
    memset(seen_save_ldp, 0, sizeof(seen_save_ldp));
    bool seen_mov_sp = false, seen_ldp_fp_lr = false;
    for (uint32_t i = br_idx + 1u; i < ret_idx; ++i) {
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if (has_sub_sp && w == 0x910003bfu && !seen_mov_sp) { seen_mov_sp = true; continue; }
        if (w == 0xa8c17bfdu && !seen_ldp_fp_lr) { seen_ldp_fp_lr = true; continue; }
        bool matched_save = false;
        for (uint32_t s = 0; s < n_saves; ++s) {
            if (seen_save_ldp[s]) continue;
            uint32_t ldp_w = save_words[s] | 0x00400000u; /* stp -> ldp */
            if (w == ldp_w) {
                seen_save_ldp[s] = true;
                matched_save = true;
                break;
            }
        }
        if (matched_save) continue;
        if (is_b(w) || is_cond_branch(w) || is_br(w) || is_ret(w) || is_brk(w)) return;
        InsnDesc d = describe_insn(w, false);
        if (d.barrier || d.mem_load || d.mem_store || d.reads_sp || d.writes_sp) return;
        if ((d.gpr_read | d.gpr_write) & callee_gpr_mask) return;
        if ((d.fpr_read | d.fpr_write) & callee_fpr_mask) return;
        if (n_fast >= 44u) return;
        out_fast[n_fast++] = w;
    }
    if (!seen_ldp_fp_lr || (has_sub_sp && !seen_mov_sp)) return;
    for (uint32_t s = 0; s < n_saves; ++s) {
        if (!seen_save_ldp[s]) return;
    }

    /* New layout inside [fn_start, region_end_pc):
     *   [hdr (non-NOP 0..br_idx)] [fast_alu] [ret] [NOP padding...] [prologue (prol_n)] [optional b slow_pc] */
    uint32_t total_avail = (region_end_pc - fn_start) / 4u;
    uint32_t saved_hdr[16];
    uint32_t hdr_n = 0u;
    for (uint32_t i = 0; i <= br_idx; ++i) {
        if (!is_nop(code[i])) saved_hdr[hdr_n++] = code[i];
    }
    if (hdr_n == 0u) return;
    uint32_t tail_b = need_slow_b ? 1u : 0u;
    uint32_t need = hdr_n + n_fast + 1u + prol_n + tail_b;
    if (need > total_avail) return;
    uint32_t prol_off_w = total_avail - prol_n - tail_b;
    uint32_t br_off_w = hdr_n - 1u;
    int32_t delta_w = (int32_t)prol_off_w - (int32_t)br_off_w;
    uint32_t br_word = code[br_idx];
    uint32_t patched_br = 0u;
    if (is_bcond(br_word)) {
        if (delta_w < -(1 << 18) || delta_w >= (1 << 18)) return;
        patched_br = (br_word & 0xff00001fu) | (((uint32_t)delta_w & 0x7ffffu) << 5);
    } else if (is_cb(br_word)) {
        if (delta_w < -(1 << 18) || delta_w >= (1 << 18)) return;
        patched_br = (br_word & 0xff00001fu) | (((uint32_t)delta_w & 0x7ffffu) << 5);
    } else if (is_tb(br_word)) {
        if (delta_w < -(1 << 13) || delta_w >= (1 << 13)) return;
        patched_br = (br_word & 0xfff8001fu) | (((uint32_t)delta_w & 0x3fffu) << 5);
    } else {
        return;
    }

    uint32_t patched_b_slow = 0u;
    if (need_slow_b) {
        uint32_t b_pc = fn_start + (prol_off_w + prol_n) * 4u;
        int64_t b_delta_w = ((int64_t)slow_pc - (int64_t)b_pc) / 4;
        if (b_delta_w < -(1 << 25) || b_delta_w >= (1 << 25)) return;
        patched_b_slow = 0x14000000u | ((uint32_t)b_delta_w & 0x03ffffffu);
    }

    uint32_t saved_prol[16];
    memcpy(saved_prol, all_code, prol_n * 4u);
    saved_hdr[hdr_n - 1u] = patched_br;

    for (uint32_t i = 0; i < total_avail; ++i) all_code[i] = NOP_WORD;
    memcpy(all_code, saved_hdr, hdr_n * 4u);
    if (n_fast) memcpy(all_code + hdr_n, out_fast, n_fast * 4u);
    all_code[hdr_n + n_fast] = 0xd65f03c0u; /* ret */
    memcpy(all_code + prol_off_w, saved_prol, prol_n * 4u);
    if (need_slow_b) all_code[prol_off_w + prol_n] = patched_b_slow;

    /* Remove the already-patched header branch from jumps[]. */
    jumps[ji].label = UINT32_MAX;
    uint32_t out = 0u;
    for (uint32_t j = 0; j < *jump_count; ++j) {
        if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
    }
    *jump_count = out;
}

/* ---- Intra-block frame-slot promotion & post-layout scalar folds ---- */

static bool slot_dead_dfs(const uint32_t *code, uint32_t base_pc, uint32_t end_idx,
                          uint32_t idx, int64_t off, uint32_t sz,
                          const EmLabelTarget *targets, uint32_t target_count,
                          const EmJumpEntry *jumps, uint32_t jump_count,
                          bool dynamic_sp, const FrameSlots *frame,
                          VisitBlock *visited, uint32_t *steps_left) {
    uint32_t p = idx;
    while (p < end_idx) {
        if (test_and_set_visited(visited, p)) return true;
        if (*steps_left == 0u) return false;
        (*steps_left)--;
        uint32_t w = code[p];
        if (is_nop(w)) { p++; continue; }
        if (w == 0x910003bfu || w == 0xa8c17bfdu) { p++; continue; } /* epilogue mov sp, x29 / ldp x29, x30, [sp], #16 */
        if (is_ret(w) || is_brk(w)) return true;
        if (is_bl(w) || (w & 0xfffffc1fu) == 0xd63f0000u) {
            /* Strictly-home non-address-taken frame slots cannot be read by callees. */
            p++;
            continue;
        }
        if (is_b(w)) {
            uint32_t tidx = end_idx;
            int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed &&
                targets[jumps[ji].label].pc >= base_pc) {
                tidx = (targets[jumps[ji].label].pc - base_pc) / 4u;
            } else {
                int64_t delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
                if (delta == 0) return false;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= end_idx) return false;
            p = tidx;
            continue;
        }
        if (is_cond_branch(w)) {
            uint32_t tidx = end_idx;
            int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            if (ji >= 0 && jumps[ji].label < target_count && targets[jumps[ji].label].placed &&
                targets[jumps[ji].label].pc >= base_pc) {
                tidx = (targets[jumps[ji].label].pc - base_pc) / 4u;
            } else {
                int64_t delta = is_tb(w) ? (int64_t)((int32_t)(w << 13) >> 18) * 4
                                         : (int64_t)((int32_t)(w << 8) >> 13) * 4;
                int64_t dest = (int64_t)p * 4 + delta;
                if (dest >= 0 && (dest & 3) == 0) tidx = (uint32_t)dest / 4u;
            }
            if (tidx >= end_idx) return false;
            if (!slot_dead_dfs(code, base_pc, end_idx, tidx, off, sz,
                               targets, target_count, jumps, jump_count,
                               dynamic_sp, frame, visited, steps_left))
                return false;
            p++;
            continue;
        }
        if (is_br(w)) return false;
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.writes_sp) return false;
        if (d.reads_sp && !d.mem_load && !d.mem_store) {
            if (frame && (w & 0xff800000u) == 0x91000000u && bits(w, 9, 5) == 31u) {
                int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
                if (imm >= 0 && imm < (int64_t)frame->size) {
                    FrameSpan sp = frame->forward[imm];
                    if (sp.hi && ((int64_t)sp.hi <= off || off + (int64_t)sz <= (int64_t)sp.lo)) {
                        p++;
                        continue;
                    }
                }
            }
            return false;
        }
        if (d.mem_load) {
            /* Strictly-home non-address-taken frame slots cannot be read by non-SP loads. */
            if (d.reads_sp && !d.mem_known) return false;
            if (d.mem_known && d.mem_base_sp &&
                d.mem_off < off + (int64_t)sz && off < d.mem_off + (int64_t)d.mem_size)
                return false;
        } else if (d.mem_store && d.mem_known && d.mem_base_sp &&
                   d.mem_off <= off && d.mem_off + (int64_t)d.mem_size >= off + (int64_t)sz) {
            return true;
        }
        if (d.barrier) return false;
        p++;
    }
    return false;
}

static bool slot_dead_from(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                           uint32_t idx, int64_t off, uint32_t sz,
                           const EmLabelTarget *targets, uint32_t target_count,
                           const EmJumpEntry *jumps, uint32_t jump_count,
                           bool dynamic_sp, const FrameSlots *frame) {
    if (idx >= nw || nw > 8192u) return false;
    VisitBlock visited[2];
    reset_visits(visited, nw);
    uint32_t steps = 512u;
    return slot_dead_dfs(code, base_pc, nw, idx, off, sz,
                         targets, target_count, jumps, jump_count,
                         dynamic_sp, frame, visited, &steps);
}

static bool rewrite_ldst_base_reg(uint32_t *w_io, uint32_t old_r, uint32_t new_r) {
    uint32_t w = *w_io;
    /* GP/FP unsigned offset, unscaled, or register-offset load/store (excluding writeback). */
    bool is_uimm = (w & 0x3b000000u) == 0x39000000u;
    bool is_unsc = (w & 0x3b200c00u) == 0x38000000u;
    bool is_reg  = (w & 0x3b20ec00u) == 0x38206800u;
    if (!is_uimm && !is_unsc && !is_reg) return false;
    if (bits(w, 9, 5) != old_r) return false;
    if (is_reg && bits(w, 20, 16) == old_r) return false;
    *w_io = (w & ~(0x1fu << 5)) | (new_r << 5);
    return true;
}

static bool is_add_imm64_nonsp(uint32_t w, uint32_t *rd_out, uint32_t *rn_out, uint32_t *imm_out) {
    if ((w & 0xffc00000u) != 0x91000000u) return false;
    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5);
    if (rd >= 31u || rn >= 31u) return false;
    if (rd_out) *rd_out = rd;
    if (rn_out) *rn_out = rn;
    if (imm_out) *imm_out = bits(w, 21, 10);
    return true;
}

/* Promote pure intra-loop temporary frame slots (written before read on all
 * paths from the loop header and dead at every loop exit) into unused
 * caller-saved GPRs. Eliminates Optional<T>/tuple round-trip stack traffic
 * across inner-loop diamonds with zero preheader loads or exit stores. */
static bool loop_slot_def_before_use(const uint32_t *code, uint32_t base_pc,
                                     uint32_t s, uint32_t e_idx, uint32_t p,
                                     int64_t off, uint32_t sz,
                                     const EmLabelTarget *targets, uint32_t target_count,
                                     const EmJumpEntry *jumps, uint32_t jump_count,
                                     bool *vis, uint32_t *steps_left) {
    while (p >= s && p <= e_idx) {
        if (*steps_left == 0u) return false;
        (*steps_left)--;
        if (vis[p - s]) return true;
        vis[p - s] = true;
        uint32_t w = code[p];
        if ((w & 0x3f800000u) == 0x39000000u && bits(w, 9, 5) == 31u) {
            uint32_t opc = bits(w, 23, 22);
            uint32_t wsz = 1u << bits(w, 31, 30);
            int64_t woff = (int64_t)bits(w, 21, 10) * (int64_t)wsz;
            if (woff == off && wsz == sz) {
                if (opc == 0u) return true;  /* defined before read on this path */
                if (opc == 1u) return false; /* read before defined */
            }
        }
        if (is_b(w)) {
            int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            if (ji < 0) return false;
            uint32_t l = jumps[ji].label;
            if (l >= target_count || !targets[l].placed) return false;
            if (targets[l].pc < base_pc) return true;
            p = (targets[l].pc - base_pc) / 4u;
            continue;
        }
        if (is_cond_branch(w)) {
            int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
            if (ji < 0) return false;
            uint32_t l = jumps[ji].label;
            if (l >= target_count || !targets[l].placed) return false;
            if (targets[l].pc >= base_pc) {
                uint32_t tidx = (targets[l].pc - base_pc) / 4u;
                if (!loop_slot_def_before_use(code, base_pc, s, e_idx, tidx, off, sz,
                                              targets, target_count, jumps, jump_count,
                                              vis, steps_left))
                    return false;
            }
            p++;
            continue;
        }
        p++;
    }
    return true;
}

static void pass_promote_loop_temps(const EmFn *e, uint32_t *code, uint32_t base_pc, uint32_t nw,
                                    const bool *is_br_target, const bool *has_reloc,
                                    const EmLabelTarget *targets, uint32_t target_count,
                                    const EmJumpEntry *jumps, uint32_t jump_count,
                                    bool dynamic_sp, const FrameSlots *frame, uint32_t pro_len) {
    if (dynamic_sp || !frame->size || e->plan->base != 29) return;
    /* Build exact emitted-code escape mask (including EM_HOME_FRAME_ADDR slots
     * whose address is never actually taken in the function or its prologue). */
    const uint8_t *home_mask = NULL, *old_unsafe = NULL;
    uint32_t fb = 0u;
    if (!build_stlf_home_masks(e, code, nw, frame, &home_mask, &old_unsafe, &fb))
        return;
    (void)home_mask; (void)old_unsafe;
    uint16_t *escapes = NULL;
    for (int32_t p = -(int32_t)pro_len; p < (int32_t)nw; ++p) {
        uint32_t w = code[p];
        if (w == 0x910003bfu) continue;
        if (p < 0) {
            InsnDesc dp = describe_insn(w, false);
            if (dp.reads_sp && !dp.mem_load && !dp.mem_store) return;
            continue;
        }
        if ((w & 0xff800000u) != 0x91000000u && (w & 0xff800000u) != 0xd1000000u) continue;
        if (bits(w, 9, 5) != 31u) continue;
        int64_t imm = (int64_t)bits(w, 21, 10) << (bits(w, 22, 22) ? 12 : 0);
        if ((w & 0xff800000u) == 0xd1000000u) imm = -imm;
        if (imm < 0 || imm >= (int64_t)fb) return;
        FrameSpan span = frame->forward[imm];
        if (span.hi) expose_bytes(frame, &escapes, span.lo, span.hi);
        else expose_bytes(frame, &escapes, (uint32_t)imm, fb);
    }
    const uint8_t *code_unsafe = escape_mask(frame, escapes, frame->reserved);
    static const uint32_t pool[] = {
        9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u, 17u,
        1u, 2u, 3u, 4u, 5u, 6u, 7u, 0u, 8u
    };
    enum { MAX_LOOP_LEN = 200u, MAX_EXITS = 16u, MAX_SLOTS = 24u };
    for (uint32_t e_idx = 0; e_idx < nw; ++e_idx) {
        uint32_t we = code[e_idx];
        if (!is_b(we) && !is_cond_branch(we)) continue;
        int bji = find_jump_at(jumps, jump_count, base_pc + e_idx * 4u);
        if (bji < 0) continue;
        uint32_t blbl = jumps[bji].label;
        if (blbl >= target_count || !targets[blbl].placed) continue;
        if (targets[blbl].pc < base_pc) continue;
        uint32_t s = (targets[blbl].pc - base_pc) / 4u;
        if (s >= e_idx || !is_br_target[s]) continue;
        if (e_idx - s + 1u > MAX_LOOP_LEN) continue;

        /* Expand loop_end to the fixed-point extent of branches targeting inside (s .. loop_end]
         * so loops whose if/else arms were laid out after the back-edge (e.g.
         * `b header; ...; b merge_in_loop`) are captured as one single-entry region. */
        uint32_t loop_end = e_idx;
        uint32_t s_pc = base_pc + s * 4u, e_pc = base_pc + loop_end * 4u;
        bool ok = true;
        bool expanded = true;
        while (expanded && ok) {
            expanded = false;
            for (uint32_t j = 0; j < jump_count; ++j) {
                uint32_t jl = jumps[j].label;
                if (jl >= target_count || !targets[jl].placed) continue;
                uint32_t dst = targets[jl].pc;
                if (dst <= s_pc || dst > e_pc) continue;
                uint32_t src = jumps[j].at;
                if (src >= s_pc && src <= e_pc) continue;
                if (src < s_pc || src >= base_pc + nw * 4u) { ok = false; break; }
                uint32_t src_idx = (src - base_pc) / 4u;
                if (src_idx - s + 1u > MAX_LOOP_LEN) { ok = false; break; }
                if (src_idx > loop_end) {
                    loop_end = src_idx;
                    e_pc = base_pc + loop_end * 4u;
                    expanded = true;
                }
            }
        }
        uint32_t len = loop_end - s + 1u;
        if (!ok || len < 4u || len > MAX_LOOP_LEN) continue;

        /* Validate zero calls/barriers/sp-writes and collect exits + used GPRs. */
        uint64_t used_gpr = (UINT64_C(1) << 18) | (UINT64_C(1) << 29) |
                            (UINT64_C(1) << 30) | (UINT64_C(1) << 31);
        uint32_t exits[MAX_EXITS];
        uint32_t n_exits = 0u;
        typedef struct LoopSlot {
            int64_t off;
            uint32_t sz;
            uint32_t n_st, n_ld;
            bool ok;
            uint32_t reg;
        } LoopSlot;
        LoopSlot ls[MAX_SLOTS];
        uint32_t n_ls = 0u;
        for (uint32_t p = s; p <= loop_end && ok; ++p) {
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            if (has_reloc[p]) {
                bool is_adrp_r = (wp & 0x9f000000u) == 0x90000000u;
                bool is_add_r = (wp & 0xff800000u) == 0x91000000u && bits(wp, 9, 5) != 31u;
                bool is_ldr_r = (wp & 0xffc00000u) == 0xf9400000u && bits(wp, 9, 5) != 31u;
                if (!is_adrp_r && !is_add_r && !is_ldr_r) { ok = false; break; }
                used_gpr |= UINT64_C(1) << bits(wp, 4, 0);
                if (!is_adrp_r) used_gpr |= UINT64_C(1) << bits(wp, 9, 5);
                continue;
            }
            if (is_bl(wp) || is_br(wp) || is_ret(wp) || is_brk(wp) ||
                (wp & 0xfffffc1fu) == 0xd63f0000u) { ok = false; break; }
            if (is_b(wp) || is_cond_branch(wp)) {
                int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
                if (ji < 0) { ok = false; break; }
                uint32_t l = jumps[ji].label;
                if (l >= target_count || !targets[l].placed) { ok = false; break; }
                if (targets[l].pc < s_pc || targets[l].pc > e_pc) {
                    if (targets[l].pc < base_pc || n_exits >= MAX_EXITS) { ok = false; break; }
                    uint32_t tidx = (targets[l].pc - base_pc) / 4u;
                    bool dup = false;
                    for (uint32_t k = 0; k < n_exits; ++k) if (exits[k] == tidx) { dup = true; break; }
                    if (!dup) exits[n_exits++] = tidx;
                }
                if (is_cond_branch(wp) && p == loop_end) {
                    if (loop_end + 1u >= nw || n_exits >= MAX_EXITS) { ok = false; break; }
                    exits[n_exits++] = loop_end + 1u;
                }
                InsnDesc db = describe_insn(wp, false);
                used_gpr |= db.gpr_read | db.gpr_write;
                continue;
            }
            InsnDesc d = describe_insn(wp, false);
            if (d.barrier || d.writes_sp) { ok = false; break; }
            if ((d.mem_load || d.mem_store) && !d.mem_known && d.reads_sp) { ok = false; break; }
            used_gpr |= d.gpr_read | d.gpr_write;
            if ((wp & 0x3f800000u) == 0x39000000u && bits(wp, 9, 5) == 31u &&
                bits(wp, 23, 22) <= 1u) {
                uint32_t opc = bits(wp, 23, 22);
                uint32_t sz = 1u << bits(wp, 31, 30);
                int64_t off = (int64_t)bits(wp, 21, 10) * (int64_t)sz;
                uint32_t rt = bits(wp, 4, 0);
                uint32_t idx = n_ls;
                for (uint32_t k = 0; k < n_ls; ++k) {
                    if (ls[k].off == off && ls[k].sz == sz) { idx = k; break; }
                }
                if (idx == n_ls && n_ls < MAX_SLOTS) {
                    bool safe = off >= 0 && off + (int64_t)sz <= (int64_t)fb &&
                                off < (int64_t)(fb - e->plan->save_bytes);
                    for (uint32_t b = 0; safe && b < sz; ++b) {
                        if (code_unsafe[(uint32_t)off + b]) safe = false;
                    }
                    ls[n_ls++] = (LoopSlot){off, sz, 0u, 0u, safe, 32u};
                }
                if (idx < n_ls) {
                    if (opc == 0u) ls[idx].n_st++;
                    else { ls[idx].n_ld++; if (rt >= 31u) ls[idx].ok = false; }
                }
            }
        }
        if (!ok || !n_ls || !n_exits) continue;

        /* Reject any candidate slot that overlaps a different frame access in the loop. */
        for (uint32_t p = s; p <= loop_end; ++p) {
            uint32_t wp = code[p];
            if (is_nop(wp) || has_reloc[p]) continue;
            InsnDesc d = describe_insn(wp, false);
            if (!(d.mem_load || d.mem_store) || !d.mem_known || !d.mem_base_sp) continue;
            bool is_exact_uimm = (wp & 0x3f800000u) == 0x39000000u && bits(wp, 9, 5) == 31u &&
                                 bits(wp, 23, 22) <= 1u;
            for (uint32_t k = 0; k < n_ls; ++k) {
                if (!ls[k].ok) continue;
                if (d.mem_off < ls[k].off + (int64_t)ls[k].sz &&
                    ls[k].off < d.mem_off + (int64_t)d.mem_size) {
                    if (!is_exact_uimm || d.mem_off != ls[k].off || d.mem_size != ls[k].sz)
                        ls[k].ok = false;
                }
            }
        }

        /* Find free caller-saved regs dead at every exit. */
        uint32_t free_regs[MAX_SLOTS];
        uint32_t n_free = 0u;
        for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]) && n_free < n_ls; ++pi) {
            uint32_t r = pool[pi];
            if (used_gpr & (UINT64_C(1) << r)) continue;
            bool dead_all = true;
            for (uint32_t ex = 0; ex < n_exits; ++ex) {
                if (exits[ex] >= nw || !reg_dead_from(code, base_pc, nw, exits[ex], r, is_br_target,
                                                      targets, target_count, jumps, jump_count, false, 0)) {
                    dead_all = false;
                    break;
                }
            }
            if (dead_all) free_regs[n_free++] = r;
        }
        if (!n_free) continue;

        /* Assign regs to pure intra-loop temps (def-before-use from s & dead at every exit). */
        uint32_t next_free = 0u;
        bool any = false;
        for (uint32_t k = 0; k < n_ls && next_free < n_free; ++k) {
            if (!ls[k].ok || !ls[k].n_st || !ls[k].n_ld) continue;
            bool vis[MAX_LOOP_LEN];
            memset(vis, 0, len * sizeof(bool));
            uint32_t steps = 512u;
            if (!loop_slot_def_before_use(code, base_pc, s, loop_end, s, ls[k].off, ls[k].sz,
                                          targets, target_count, jumps, jump_count, vis, &steps))
                continue;
            bool dead_out = true;
            for (uint32_t ex = 0; ex < n_exits; ++ex) {
                if (exits[ex] >= nw || !slot_dead_from(code, base_pc, nw, exits[ex], ls[k].off, ls[k].sz,
                                                       targets, target_count, jumps, jump_count, false, frame)) {
                    dead_out = false;
                    break;
                }
            }
            if (!dead_out) continue;
            ls[k].reg = free_regs[next_free++];
            any = true;
        }
        if (!any) continue;

        for (uint32_t p = s; p <= loop_end; ++p) {
            uint32_t wp = code[p];
            if ((wp & 0x3f800000u) != 0x39000000u || bits(wp, 9, 5) != 31u) continue;
            uint32_t opc = bits(wp, 23, 22);
            if (opc > 1u) continue;
            uint32_t sz = 1u << bits(wp, 31, 30);
            int64_t off = (int64_t)bits(wp, 21, 10) * (int64_t)sz;
            uint32_t rt = bits(wp, 4, 0);
            for (uint32_t k = 0; k < n_ls; ++k) {
                if (ls[k].reg >= 31u || ls[k].off != off || ls[k].sz != sz) continue;
                uint32_t r = ls[k].reg;
                if (opc == 0u) {
                    if (rt == 31u) {
                        code[p] = (sz == 8u ? 0xd2800000u : 0x52800000u) | r;
                    } else if (sz == 8u) {
                        code[p] = 0xaa0003e0u | (rt << 16) | r;
                    } else if (sz == 4u) {
                        code[p] = 0x2a0003e0u | (rt << 16) | r;
                    } else if (sz == 2u) {
                        code[p] = 0x53003c00u | (rt << 5) | r;
                    } else {
                        code[p] = 0x53001c00u | (rt << 5) | r;
                    }
                } else {
                    code[p] = (sz == 8u ? 0xaa0003e0u : 0x2a0003e0u) | (r << 16) | rt;
                }
                break;
            }
        }
    }
}

/* Promote live-in/live-out loop-carried private frame slots into free caller-saved
 * GPRs by inserting preheader loads right before the single fallthrough entry and
 * exit stores at the unique non-trap exit target. Eliminates Optional<T> / Bool /
 * Int stack traffic carried across zero-call, zero-unknown-store natural loops. */
static bool pass_promote_loop_carried_slots(EmFn *e, MeSec **sec_p, uint32_t base_pc,
                                            uint32_t *end_pc_p,
                                            const bool *is_br_target, const bool *has_reloc,
                                            EmLabelTarget *targets, uint32_t target_count,
                                            EmJumpEntry *jumps, uint32_t jump_count,
                                            bool dynamic_sp, const FrameSlots *frame,
                                            uint32_t pro_len, Arena *scratch, bool *changed_out) {
    *changed_out = false;
    if (dynamic_sp || !frame->size || e->plan->base != 29) return true;
    MeSec *sec = *sec_p;
    uint32_t end_pc = *end_pc_p;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 8u || nw > 8192u) return true;
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    const uint8_t *home_mask = NULL, *old_unsafe = NULL;
    uint32_t fb = 0u;
    if (!build_stlf_home_masks(e, code, nw, frame, &home_mask, &old_unsafe, &fb))
        return true;
    (void)home_mask; (void)old_unsafe;
    for (int32_t p = -(int32_t)pro_len; p < 0; ++p) {
        InsnDesc dp = describe_insn(code[p], false);
        if (dp.reads_sp && !dp.mem_load && !dp.mem_store) return true;
    }

    static const uint32_t pool[] = {
        9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u, 17u,
        0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u
    };
    enum { MAX_LOOP_LEN = 200u, MAX_SLOTS = 24u, MAX_PROMOTE = 8u };

    for (uint32_t back_idx = 0; back_idx < nw; ++back_idx) {
        uint32_t wb = code[back_idx];
        if (!is_b(wb) && !is_cond_branch(wb)) continue;
        int bji = find_jump_at(jumps, jump_count, base_pc + back_idx * 4u);
        if (bji < 0) continue;
        uint32_t blbl = jumps[bji].label;
        if (blbl >= target_count || !targets[blbl].placed || targets[blbl].pc < base_pc) continue;
        uint32_t hdr = (targets[blbl].pc - base_pc) / 4u;
        if (hdr == 0u || hdr >= back_idx || !is_br_target[hdr]) continue;
        if (back_idx - hdr + 1u > MAX_LOOP_LEN) continue;
        /* Header must be entered strictly by fallthrough from hdr - 1 (and not an inline skip). */
        uint32_t prev_w = code[hdr - 1u];
        if (is_b(prev_w) || is_br(prev_w) || is_ret(prev_w) || is_brk(prev_w)) continue;
        if (is_cond_branch(prev_w) &&
            find_jump_at(jumps, jump_count, base_pc + (hdr - 1u) * 4u) < 0)
            continue;

        /* Fixed-point expand loop_end to include arms laid out after back_idx. */
        uint32_t loop_end = back_idx;
        uint32_t hdr_pc = base_pc + hdr * 4u, end_lpc = base_pc + loop_end * 4u;
        bool ok = true, expanded = true;
        while (expanded && ok) {
            expanded = false;
            for (uint32_t j = 0; j < jump_count; ++j) {
                uint32_t jl = jumps[j].label;
                if (jl >= target_count || !targets[jl].placed) continue;
                uint32_t dst = targets[jl].pc;
                if (dst <= hdr_pc || dst > end_lpc) continue;
                uint32_t src = jumps[j].at;
                if (src >= hdr_pc && src <= end_lpc) continue;
                if (src < hdr_pc || src >= base_pc + nw * 4u) { ok = false; break; }
                uint32_t src_idx = (src - base_pc) / 4u;
                if (src_idx - hdr + 1u > MAX_LOOP_LEN) { ok = false; break; }
                if (src_idx > loop_end) {
                    loop_end = src_idx;
                    end_lpc = base_pc + loop_end * 4u;
                    expanded = true;
                }
            }
        }
        if (!ok || loop_end - hdr + 1u < 4u || loop_end - hdr + 1u > MAX_LOOP_LEN) continue;
        /* No external branch may target the loop header itself. */
        for (uint32_t j = 0; j < jump_count; ++j) {
            if (jumps[j].at >= hdr_pc && jumps[j].at <= end_lpc) continue;
            uint32_t jl = jumps[j].label;
            if (jl < target_count && targets[jl].placed && targets[jl].pc == hdr_pc) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;

        /* Require zero calls/barriers/sp-writes/unknown-stores and exactly one non-trap exit. */
        uint64_t used_gpr = (UINT64_C(1) << 18) | (UINT64_C(1) << 29) |
                            (UINT64_C(1) << 30) | (UINT64_C(1) << 31);
        uint32_t exit_tgt = UINT32_MAX;
        bool exit_is_fallthrough = false;
        bool has_unknown_ld = false;
        uint8_t alias_bytes[4096];
        bool track_alias = fb <= sizeof(alias_bytes);
        if (track_alias) memset(alias_bytes, 0, fb);
        int64_t sp_ptr_off[32];
        bool sp_ptr_valid[32];
        bool sp_ptr_dirty[32];
        bool sp_ptr_dom[32];
        memset(sp_ptr_valid, 0, sizeof(sp_ptr_valid));
        memset(sp_ptr_dirty, 0, sizeof(sp_ptr_dirty));
        memset(sp_ptr_dom, 0, sizeof(sp_ptr_dom));
        bool in_hdr_prefix = true;
        /* Pre-scan which regs can ever be written with a non-(sp+imm) value inside the loop;
         * a reg whose ONLY writes inside the loop copy a single sp+imm keeps sp_ptr_valid
         * across internal merge blocks. */
        uint8_t sp_ptr_writes[32];
        memset(sp_ptr_writes, 0, sizeof(sp_ptr_writes));
        for (uint32_t p = hdr; p <= loop_end; ++p) {
            uint32_t wp = code[p];
            if (is_nop(wp) || is_b(wp) || is_cond_branch(wp) || is_bl(wp) || is_br(wp) || is_ret(wp) || is_brk(wp))
                continue;
            if (has_reloc[p]) {
                uint32_t rd = bits(wp, 4, 0);
                if (rd < 32u) {
                    if (sp_ptr_writes[rd] < 255u) sp_ptr_writes[rd]++;
                    sp_ptr_dirty[rd] = true;
                }
                continue;
            }
            InsnDesc dp = describe_insn(wp, false);
            bool m64 = false;
            bool is_m64 = is_mov_reg(wp, &m64, NULL, NULL) && m64;
            for (uint64_t wr = dp.gpr_write; wr; wr &= wr - 1) {
                uint32_t r = (uint32_t)__builtin_ctzll(wr);
                if (r < 32u) {
                    if (sp_ptr_writes[r] < 255u) sp_ptr_writes[r]++;
                    if (!((wp & 0xff800000u) == 0x91000000u && bits(wp, 9, 5) == 31u) && !is_m64)
                        sp_ptr_dirty[r] = true;
                }
            }
        }
        /* Also record proven sp+imm indirect GPR loads so we can canonicalize them to [sp, #eff]. */
        typedef struct SpLoadFix { uint32_t idx; uint32_t word; } SpLoadFix;
        SpLoadFix sp_fixes[32];
        uint32_t n_sp_fixes = 0u;
        typedef struct CarriedSlot {
            int64_t off;
            uint32_t sz;
            uint32_t n_st, n_ld;
            bool ok;
            bool live_out;
            uint32_t reg;
        } CarriedSlot;
        CarriedSlot cs[MAX_SLOTS];
        uint32_t n_cs = 0u;

        for (uint32_t p = hdr; p <= loop_end && ok; ++p) {
            uint32_t wp = code[p];
            if (is_nop(wp)) continue;
            if (has_reloc[p]) {
                bool is_adrp_r = (wp & 0x9f000000u) == 0x90000000u;
                bool is_add_r = (wp & 0xff800000u) == 0x91000000u && bits(wp, 9, 5) != 31u;
                bool is_ldr_r = (wp & 0xffc00000u) == 0xf9400000u && bits(wp, 9, 5) != 31u;
                if (!is_adrp_r && !is_add_r && !is_ldr_r) { ok = false; break; }
                uint32_t rd = bits(wp, 4, 0);
                used_gpr |= UINT64_C(1) << rd;
                if (!is_adrp_r) used_gpr |= UINT64_C(1) << bits(wp, 9, 5);
                if (rd < 32u) sp_ptr_valid[rd] = false;
                continue;
            }
            if (is_bl(wp) || is_br(wp) || is_ret(wp) || is_brk(wp) ||
                (wp & 0xfffffc1fu) == 0xd63f0000u) { ok = false; break; }
            if (is_b(wp) || is_cond_branch(wp)) {
                int ji = find_jump_at(jumps, jump_count, base_pc + p * 4u);
                if (ji < 0) { ok = false; break; }
                uint32_t l = jumps[ji].label;
                if (l >= target_count || !targets[l].placed) { ok = false; break; }
                if (targets[l].pc < hdr_pc || targets[l].pc > end_lpc) {
                    if (targets[l].pc < base_pc) { ok = false; break; }
                    uint32_t tidx = (targets[l].pc - base_pc) / 4u;
                    if (tidx >= nw) { ok = false; break; }
                    if (!is_brk(code[tidx])) {
                        if (exit_tgt != UINT32_MAX && exit_tgt != tidx) { ok = false; break; }
                        exit_tgt = tidx;
                        exit_is_fallthrough = false;
                    }
                }
                if (is_cond_branch(wp) && p == loop_end) {
                    if (loop_end + 1u >= nw) { ok = false; break; }
                    uint32_t ft = loop_end + 1u;
                    if (!is_brk(code[ft])) {
                        if (exit_tgt != UINT32_MAX && exit_tgt != ft) { ok = false; break; }
                        exit_tgt = ft;
                        exit_is_fallthrough = true;
                    }
                }
                /* Conservative: clear tracked sp_ptr_valid across branches with unknown joins. */
                InsnDesc db = describe_insn(wp, false);
                used_gpr |= db.gpr_read | db.gpr_write;
                if (is_b(wp) || (p + 1u <= loop_end && is_br_target[p + 1u])) {
                    for (uint32_t r = 0; r < 32u; ++r) {
                        if (!sp_ptr_dom[r] || sp_ptr_dirty[r] || sp_ptr_writes[r] != 1u)
                            sp_ptr_valid[r] = false;
                    }
                }
                if (is_b(wp) || (targets[l].pc > base_pc + p * 4u && targets[l].pc <= end_lpc))
                    in_hdr_prefix = false;
                continue;
            }
            if (is_br_target[p] && p != hdr) {
                in_hdr_prefix = false;
                for (uint32_t r = 0; r < 32u; ++r) {
                    if (!sp_ptr_dom[r] || sp_ptr_dirty[r] || sp_ptr_writes[r] != 1u)
                        sp_ptr_valid[r] = false;
                }
            }
            InsnDesc d = describe_insn(wp, false);
            if (d.barrier || d.writes_sp) { ok = false; break; }
            used_gpr |= d.gpr_read | d.gpr_write;

            /* Track simple `add xD, sp, #imm` and `mov xD, xS` for disjoint load aliasing. */
            if ((wp & 0xff800000u) == 0x91000000u && bits(wp, 9, 5) == 31u) {
                uint32_t rd = bits(wp, 4, 0);
                int64_t imm = (int64_t)bits(wp, 21, 10) << (bits(wp, 22, 22) ? 12 : 0);
                if (rd < 31u && imm >= 0 && imm < (int64_t)fb) {
                    sp_ptr_valid[rd] = true;
                    sp_ptr_off[rd] = imm;
                    sp_ptr_dom[rd] = in_hdr_prefix;
                }
                if (track_alias && imm >= 0 && imm < (int64_t)fb) {
                    FrameSpan sp = frame->forward[imm];
                    uint32_t hi = sp.hi ? sp.hi : fb;
                    for (uint32_t b = sp.hi ? sp.lo : (uint32_t)imm; b < hi; ++b)
                        alias_bytes[b] = 1u;
                }
                continue;
            }
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            if (is_mov_reg(wp, &m64, &mrd, &mrn) && m64 && mrd < 31u) {
                sp_ptr_valid[mrd] = (mrn < 31u) && sp_ptr_valid[mrn];
                sp_ptr_off[mrd] = (mrn < 31u) ? sp_ptr_off[mrn] : 0;
                sp_ptr_dom[mrd] = in_hdr_prefix && (mrn < 31u) && sp_ptr_valid[mrn];
                continue;
            }

            if (d.mem_store && !d.mem_known) { ok = false; break; }
            if (d.mem_load && !d.mem_known) {
                uint32_t rn = bits(wp, 9, 5);
                if ((wp & 0x3fc00000u) == 0x39400000u && rn < 31u && sp_ptr_valid[rn] && track_alias) {
                    uint32_t sz = 1u << bits(wp, 31, 30);
                    int64_t eff = sp_ptr_off[rn] + (int64_t)bits(wp, 21, 10) * (int64_t)sz;
                    if (eff >= 0 && eff + (int64_t)sz <= (int64_t)fb) {
                        for (uint32_t b = 0; b < sz; ++b) alias_bytes[(uint32_t)eff + b] = 1u;
                        if (eff % (int64_t)sz == 0 && (uint64_t)(eff / (int64_t)sz) <= 4095u && n_sp_fixes < 32u) {
                            uint32_t sz_bits = bits(wp, 31, 30);
                            uint32_t imm12 = (uint32_t)(eff / (int64_t)sz);
                            uint32_t rt = bits(wp, 4, 0);
                            sp_fixes[n_sp_fixes++] = (SpLoadFix){p, (sz_bits << 30) | 0x394003e0u | (imm12 << 10) | rt};
                        }
                    } else {
                        has_unknown_ld = true;
                    }
                } else if (d.reads_sp) {
                    ok = false;
                    break;
                } else {
                    has_unknown_ld = true;
                }
            }

            for (uint64_t wr = d.gpr_write; wr; wr &= wr - 1) {
                uint32_t r = (uint32_t)__builtin_ctzll(wr);
                if (r < 32u) sp_ptr_valid[r] = false;
            }

            if ((wp & 0x3f800000u) == 0x39000000u && bits(wp, 9, 5) == 31u &&
                bits(wp, 23, 22) <= 1u) {
                uint32_t opc = bits(wp, 23, 22);
                uint32_t sz = 1u << bits(wp, 31, 30);
                int64_t off = (int64_t)bits(wp, 21, 10) * (int64_t)sz;
                uint32_t rt = bits(wp, 4, 0);
                uint32_t idx = n_cs;
                for (uint32_t k = 0; k < n_cs; ++k) {
                    if (cs[k].off == off && cs[k].sz == sz) { idx = k; break; }
                }
                if (idx == n_cs && n_cs < MAX_SLOTS) {
                    bool safe = off >= 0 && off + (int64_t)sz <= (int64_t)fb &&
                                off < (int64_t)(fb - e->plan->save_bytes) &&
                                !has_unknown_ld && track_alias;
                    for (uint32_t b = 0; safe && b < sz; ++b) {
                        uint32_t bo = (uint32_t)off + b;
                        if (frame->reserved[bo] || alias_bytes[bo]) safe = false;
                    }
                    cs[n_cs++] = (CarriedSlot){off, sz, 0u, 0u, safe, false, 32u};
                }
                if (idx < n_cs) {
                    if (opc == 0u) cs[idx].n_st++;
                    else { cs[idx].n_ld++; if (rt >= 31u) cs[idx].ok = false; }
                }
            }
        }
        if (!ok || !n_cs || exit_tgt == UINT32_MAX || exit_tgt == hdr) continue;
        if (has_unknown_ld) continue;

        /* Ensure any address taken inside the loop didn't happen after we recorded cs[k]. */
        for (uint32_t k = 0; k < n_cs; ++k) {
            if (!cs[k].ok) continue;
            for (uint32_t b = 0; b < cs[k].sz; ++b) {
                uint32_t bo = (uint32_t)cs[k].off + b;
                if (frame->reserved[bo] || alias_bytes[bo]) { cs[k].ok = false; break; }
            }
        }

        /* Reject any candidate overlapping a non-exact frame access inside the loop. */
        for (uint32_t p = hdr; p <= loop_end; ++p) {
            uint32_t wp = code[p];
            if (is_nop(wp) || has_reloc[p]) continue;
            InsnDesc d = describe_insn(wp, false);
            if (!(d.mem_load || d.mem_store) || !d.mem_known || !d.mem_base_sp) continue;
            bool is_exact = (wp & 0x3f800000u) == 0x39000000u && bits(wp, 9, 5) == 31u &&
                            bits(wp, 23, 22) <= 1u;
            for (uint32_t k = 0; k < n_cs; ++k) {
                if (!cs[k].ok) continue;
                if (d.mem_off < cs[k].off + (int64_t)cs[k].sz &&
                    cs[k].off < d.mem_off + (int64_t)d.mem_size) {
                    if (!is_exact || d.mem_off != cs[k].off || d.mem_size != cs[k].sz)
                        cs[k].ok = false;
                }
            }
        }

        /* Verify exit_tgt is entered ONLY by loop exit(s) (so exit stores run cleanly). */
        bool exit_ok = true;
        if (exit_is_fallthrough) {
            for (uint32_t j = 0; j < jump_count; ++j) {
                uint32_t jl = jumps[j].label;
                if (jl < target_count && targets[jl].placed &&
                    targets[jl].pc == base_pc + exit_tgt * 4u) {
                    if (jumps[j].at < hdr_pc || jumps[j].at > end_lpc) {
                        exit_ok = false;
                        break;
                    }
                }
            }
        } else {
            if (exit_tgt == 0u) {
                exit_ok = false;
            } else {
                uint32_t epw = code[exit_tgt - 1u];
                if (!is_b(epw) && !is_br(epw) && !is_ret(epw) && !is_brk(epw))
                    exit_ok = false;
            }
            uint32_t hits = 0u;
            for (uint32_t j = 0; j < jump_count && exit_ok; ++j) {
                uint32_t jl = jumps[j].label;
                if (jl < target_count && targets[jl].placed &&
                    targets[jl].pc == base_pc + exit_tgt * 4u) {
                    if (jumps[j].at < hdr_pc || jumps[j].at > end_lpc) {
                        exit_ok = false;
                        break;
                    }
                    hits++;
                }
            }
            if (!hits) exit_ok = false;
        }
        if (!exit_ok) continue;

        /* Also disallow hdr falling directly inside [exit_tgt..exit_tgt] (sanity). */
        if (exit_tgt > hdr && exit_tgt <= loop_end) continue;

        /* Collect free caller-saved regs dead at exit_tgt. */
        uint32_t free_regs[MAX_PROMOTE];
        uint32_t n_free = 0u;
        for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]) && n_free < MAX_PROMOTE; ++pi) {
            uint32_t r = pool[pi];
            if (used_gpr & (UINT64_C(1) << r)) continue;
            if (!reg_dead_from(code, base_pc, nw, exit_tgt, r, is_br_target,
                               targets, target_count, jumps, jump_count, false, 0))
                continue;
            free_regs[n_free++] = r;
        }
        /* Supplement with unused callee-saved regs saved in the prologue. */
        for (uint32_t r = 19u; r <= 28u && n_free < MAX_PROMOTE; ++r) {
            if (r == 20u || r == 21u) continue;
            if (used_gpr & (UINT64_C(1) << r)) continue;
            if (!is_free_callee_saved_in_fn(e, code, nw, hdr, loop_end, r, false)) continue;
            free_regs[n_free++] = r;
        }
        if (!n_free) continue;

        /* Pick up to n_free eligible loop-carried slots (sorted by total accesses descending). */
        uint32_t n_prom = 0u;
        uint32_t n_exit_st = 0u;
        uint32_t prom_idx[MAX_PROMOTE];
        while (n_prom < n_free) {
            uint32_t best = MAX_SLOTS, best_cnt = 0u;
            for (uint32_t k = 0; k < n_cs; ++k) {
                if (!cs[k].ok || cs[k].reg < 31u || !cs[k].n_ld || !cs[k].n_st) continue;
                uint32_t cnt = cs[k].n_ld + cs[k].n_st;
                if (cnt > best_cnt) { best = k; best_cnt = cnt; }
            }
            if (best == MAX_SLOTS) break;
            cs[best].reg = free_regs[n_prom];
            cs[best].live_out = !slot_dead_from(code, base_pc, nw, exit_tgt, cs[best].off, cs[best].sz,
                                                targets, target_count, jumps, jump_count, false, frame);
            if (cs[best].live_out) n_exit_st++;
            prom_idx[n_prom++] = best;
        }
        if (!n_prom) continue;

        /* Canonicalize proven sp+imm indirect GPR loads to direct [sp, #eff] accesses. */
        for (uint32_t fi = 0; fi < n_sp_fixes; ++fi)
            code[sp_fixes[fi].idx] = sp_fixes[fi].word;

        /* Rewrite accesses inside [hdr .. loop_end]. */
        for (uint32_t p = hdr; p <= loop_end; ++p) {
            uint32_t wp = code[p];
            if ((wp & 0x3f800000u) != 0x39000000u || bits(wp, 9, 5) != 31u) continue;
            uint32_t opc = bits(wp, 23, 22);
            if (opc > 1u) continue;
            uint32_t sz = 1u << bits(wp, 31, 30);
            int64_t off = (int64_t)bits(wp, 21, 10) * (int64_t)sz;
            uint32_t rt = bits(wp, 4, 0);
            for (uint32_t m = 0; m < n_prom; ++m) {
                CarriedSlot *c = &cs[prom_idx[m]];
                if (c->off != off || c->sz != sz) continue;
                uint32_t r = c->reg;
                if (opc == 0u) {
                    if (rt == 31u) code[p] = (sz == 8u ? 0xd2800000u : 0x52800000u) | r;
                    else if (sz == 8u) code[p] = 0xaa0003e0u | (rt << 16) | r;
                    else if (sz == 4u) code[p] = 0x2a0003e0u | (rt << 16) | r;
                    else if (sz == 2u) code[p] = 0x53003c00u | (rt << 5) | r;
                    else code[p] = 0x53001c00u | (rt << 5) | r;
                } else {
                    code[p] = (sz == 8u ? 0xaa0003e0u : 0x2a0003e0u) | (r << 16) | rt;
                }
                break;
            }
        }

        /* Insert n_prom preheader loads before hdr and n_exit_st exit stores at exit_tgt. */
        uint32_t new_nw = nw + n_prom + n_exit_st;
        uint32_t *old_to_new = ONE_NEW_N(scratch, uint32_t, nw + 1u);
        uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
        uint32_t cur = 0u;
        uint32_t hdr_new = 0u, exit_new = 0u;
        for (uint32_t p = 0; p < nw; ++p) {
            if (p == exit_tgt && n_exit_st) {
                exit_new = cur;
                for (uint32_t m = 0; m < n_prom; ++m) {
                    CarriedSlot *c = &cs[prom_idx[m]];
                    if (!c->live_out) continue;
                    uint32_t sz_bits = c->sz == 8u ? 3u : (c->sz == 4u ? 2u : (c->sz == 2u ? 1u : 0u));
                    uint32_t imm12 = (uint32_t)(c->off / (int64_t)c->sz);
                    new_code[cur++] = (sz_bits << 30) | 0x390003e0u | (imm12 << 10) | c->reg;
                }
            }
            if (p == hdr) {
                old_to_new[p] = cur;
                for (uint32_t m = 0; m < n_prom; ++m) {
                    CarriedSlot *c = &cs[prom_idx[m]];
                    uint32_t sz_bits = c->sz == 8u ? 3u : (c->sz == 4u ? 2u : (c->sz == 2u ? 1u : 0u));
                    uint32_t imm12 = (uint32_t)(c->off / (int64_t)c->sz);
                    new_code[cur++] = (sz_bits << 30) | 0x394003e0u | (imm12 << 10) | c->reg;
                }
                hdr_new = cur;
                new_code[cur++] = code[p];
                continue;
            }
            old_to_new[p] = cur;
            new_code[cur++] = code[p];
        }
        old_to_new[nw] = cur;
        for (uint32_t k = 0; k < n_prom + n_exit_st; ++k)
            me_emit_u32(e->em->me, e->em->cg->secs.text, NOP_WORD);
        sec = me_section(e->em->me, e->em->cg->secs.text);
        if (!sec || !me_ok(e->em->me)) return false;
        *sec_p = sec;
        memcpy(sec->data + base_pc, new_code, (size_t)new_nw * 4u);
        *end_pc_p = base_pc + new_nw * 4u;
        for (uint32_t i = 0; i < target_count; ++i) {
            if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
            uint32_t old_i = (targets[i].pc - base_pc) / 4u;
            if (old_i == hdr) targets[i].pc = base_pc + hdr_new * 4u;
            else if (old_i == exit_tgt && n_exit_st) targets[i].pc = base_pc + exit_new * 4u;
            else targets[i].pc = base_pc + old_to_new[old_i] * 4u;
        }
        for (uint32_t i = 0; i < jump_count; ++i) {
            if (jumps[i].at < base_pc || jumps[i].at >= end_pc) continue;
            uint32_t idx = (jumps[i].at - base_pc) / 4u;
            if (idx == hdr) jumps[i].at = base_pc + hdr_new * 4u;
            else jumps[i].at = base_pc + old_to_new[idx] * 4u;
        }
        for (size_t r = 0; r < sec->nrels; ++r) {
            uint32_t addr = (uint32_t)sec->rels[r].r_address;
            if (addr < base_pc || addr >= end_pc) continue;
            uint32_t idx = (addr - base_pc) / 4u;
            if (idx == hdr) sec->rels[r].r_address = (int32_t)(base_pc + hdr_new * 4u);
            else sec->rels[r].r_address = (int32_t)(base_pc + old_to_new[idx] * 4u);
        }
        *changed_out = true;
        return true;
    }
    return true;
}

/* Straight-line GPR copy propagation, byte-truncation folding, and dead-copy cleanup.
 * Propagates register copies, u8 zero-extension facts, and small constants inside each
 * basic block, retargets stores and cbz/cbnz/tbz/tbnz operands directly to their source
 * register, and removes pure copy/const defs that are overwritten or dead on exit. */
static void pass_copy_prop_dead_moves(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                      const bool *is_label, const bool *has_reloc,
                                      const EmLabelTarget *targets, uint32_t target_count,
                                      const EmJumpEntry *jumps, uint32_t jump_count,
                                      bool dynamic_sp) {
    for (int iter = 0; iter < 3; ++iter) {
        bool changed = false;
        uint32_t i = 0u;
        while (i < nw) {
            while (i < nw && (is_nop(code[i]) || has_reloc[i] || is_any_branch_or_term(code[i]) || is_adr(code[i])))
                i++;
            uint32_t start = i;
            if (start >= nw) break;
            bool copy_valid[32], copy_64[32], const_valid[32], u8_valid[32];
            uint32_t copy_src[32];
            uint64_t cval[32];
            memset(copy_valid, 0, sizeof(copy_valid));
            memset(copy_64, 0, sizeof(copy_64));
            memset(const_valid, 0, sizeof(const_valid));
            memset(u8_valid, 0, sizeof(u8_valid));
            memset(copy_src, 0, sizeof(copy_src));
            memset(cval, 0, sizeof(cval));
            const_valid[31] = true;
            u8_valid[31] = true;
            cval[31] = 0u;

            uint32_t end = start;
            while (end < nw) {
                if (end != start && is_label[end]) break;
                uint32_t w = code[end];
                if (is_nop(w)) { end++; continue; }
                if (has_reloc[end] || is_adr(w)) break;
                if (is_bl(w) || is_br(w) || is_ret(w) || is_brk(w) || is_b(w) ||
                    (w & 0xfffffc1fu) == 0xd63f0000u)
                    break;

                bool is_cbz = (w & 0x7e000000u) == 0x34000000u;
                bool is_tbz = (w & 0x7e000000u) == 0x36000000u;
                if (is_cbz) {
                    uint32_t sf = bits(w, 31, 31);
                    uint32_t rt = bits(w, 4, 0);
                    if (rt < 31u && copy_valid[rt]) {
                        uint32_t src = copy_src[rt];
                        if (sf && !copy_64[rt]) {
                            code[end] = (w & ~0x8000001fu) | src;
                            changed = true;
                        } else {
                            code[end] = (w & ~0x1fu) | src;
                            changed = true;
                        }
                    }
                    break;
                }
                if (is_tbz) {
                    uint32_t bidx = (bits(w, 31, 31) << 5) | bits(w, 23, 19);
                    uint32_t rt = bits(w, 4, 0);
                    if (rt < 31u && copy_valid[rt] && (copy_64[rt] || bidx < 32u)) {
                        code[end] = (w & ~0x1fu) | copy_src[rt];
                        changed = true;
                    }
                    break;
                }
                if (is_cond_branch(w)) break;

                /* Unsigned-offset GPR store: retarget value operand rt. */
                if ((w & 0x3fc00000u) == 0x39000000u) {
                    uint32_t sz = 1u << bits(w, 31, 30);
                    uint32_t rt = bits(w, 4, 0);
                    if (rt < 31u) {
                        if (const_valid[rt] && cval[rt] == 0u) {
                            code[end] = (w & ~0x1fu) | 31u;
                            changed = true;
                        } else if (copy_valid[rt] && (sz == 8u ? copy_64[rt] : true)) {
                            code[end] = (w & ~0x1fu) | copy_src[rt];
                            changed = true;
                        }
                    }
                    end++;
                    continue;
                }

                /* mov xD/wD, xS/wS */
                bool m64 = false;
                uint32_t mrd = 0u, mrn = 0u;
                if (is_mov_reg(w, &m64, &mrd, &mrn) && mrd < 31u) {
                    bool src_cv = mrn < 31u && copy_valid[mrn] && (m64 ? copy_64[mrn] : true);
                    uint32_t src_reg = src_cv ? copy_src[mrn] : mrn;
                    bool src_kv = const_valid[mrn];
                    uint64_t src_k = m64 ? cval[mrn] : (uint32_t)cval[mrn];
                    bool src_u8 = u8_valid[mrn];
                    if (src_kv && src_k <= 0xffffu) {
                        code[end] = (m64 ? 0xd2800000u : 0x52800000u) | ((uint32_t)src_k << 5) | mrd;
                        changed = true;
                    } else if (src_reg == mrd && (m64 || copy_valid[mrd] || u8_valid[mrd])) {
                        if (m64) { code[end] = NOP_WORD; changed = true; }
                    } else if (src_cv && src_reg != mrn && src_reg < 31u) {
                        code[end] = (m64 ? 0xaa0003e0u : 0x2a0003e0u) | (src_reg << 16) | mrd;
                        changed = true;
                    }
                    /* Invalidate rd and any aliases pointing to rd before writing new state. */
                    copy_valid[mrd] = false; const_valid[mrd] = false; u8_valid[mrd] = false;
                    for (uint32_t k = 0; k < 31u; ++k) {
                        if (copy_valid[k] && copy_src[k] == mrd) copy_valid[k] = false;
                    }
                    if (src_kv) {
                        const_valid[mrd] = true;
                        cval[mrd] = src_k;
                        u8_valid[mrd] = src_k <= 0xffu;
                    } else if (src_reg < 31u && src_reg != mrd) {
                        copy_valid[mrd] = true;
                        copy_64[mrd] = m64;
                        copy_src[mrd] = src_reg;
                        u8_valid[mrd] = src_u8;
                    }
                    end++;
                    continue;
                }

                /* uxtb wD, wS  or  and wD, wS, #0xff */
                if ((w & 0xfffffc00u) == 0x53001c00u || (w & 0xfffffc00u) == 0x12001c00u) {
                    uint32_t rd = bits(w, 4, 0);
                    uint32_t rn = bits(w, 9, 5);
                    if (rd < 31u) {
                        bool src_kv = const_valid[rn];
                        uint64_t src_k = cval[rn] & 0xffu;
                        bool src_u8 = u8_valid[rn];
                        bool src_cv = rn < 31u && copy_valid[rn];
                        uint32_t src_reg = src_cv ? copy_src[rn] : rn;
                        if (src_kv) {
                            code[end] = 0x52800000u | ((uint32_t)src_k << 5) | rd;
                            changed = true;
                        } else if (src_u8 && src_reg < 31u) {
                            if (src_reg == rd) code[end] = NOP_WORD;
                            else code[end] = 0x2a0003e0u | (src_reg << 16) | rd;
                            changed = true;
                        } else if (src_cv && src_reg != rn && src_reg < 31u) {
                            code[end] = (w & ~0x3e0u) | (src_reg << 5);
                            changed = true;
                        }
                        copy_valid[rd] = false; const_valid[rd] = false; u8_valid[rd] = false;
                        for (uint32_t k = 0; k < 31u; ++k) {
                            if (copy_valid[k] && copy_src[k] == rd) copy_valid[k] = false;
                        }
                        if (src_kv) {
                            const_valid[rd] = true;
                            cval[rd] = src_k;
                            u8_valid[rd] = true;
                        } else {
                            u8_valid[rd] = true;
                            if (src_u8 && src_reg < 31u && src_reg != rd) {
                                copy_valid[rd] = true;
                                copy_64[rd] = false;
                                copy_src[rd] = src_reg;
                            }
                        }
                        end++;
                        continue;
                    }
                }

                /* movz wD/xD, #imm16 (hw == 0) */
                if ((w & 0x7fe00000u) == 0x52800000u) {
                    uint32_t rd = bits(w, 4, 0);
                    uint64_t imm = bits(w, 20, 5);
                    if (rd < 31u) {
                        copy_valid[rd] = false; const_valid[rd] = true; cval[rd] = imm; u8_valid[rd] = imm <= 0xffu;
                        for (uint32_t k = 0; k < 31u; ++k) {
                            if (copy_valid[k] && copy_src[k] == rd) copy_valid[k] = false;
                        }
                        end++;
                        continue;
                    }
                }

                InsnDesc d = describe_insn(w, false);
                if (d.barrier) break;
                for (uint64_t wr = d.gpr_write; wr; wr &= wr - 1) {
                    uint32_t r = (uint32_t)__builtin_ctzll(wr);
                    if (r >= 31u) continue;
                    copy_valid[r] = false;
                    const_valid[r] = false;
                    u8_valid[r] = false;
                    for (uint32_t k = 0; k < 31u; ++k) {
                        if (copy_valid[k] && copy_src[k] == r) copy_valid[k] = false;
                    }
                }
                /* ldrb wD, ... produces a zero-extended u8 value. */
                if ((w & 0xffc00000u) == 0x39400000u) {
                    uint32_t rd = bits(w, 4, 0);
                    if (rd < 31u) u8_valid[rd] = true;
                }
                end++;
            }

            /* Backward dead-copy elimination within [start .. end). */
            uint64_t read_after = 0u, killed_after = 0u;
            uint64_t dead_out_checked = 0u, dead_out_mask = 0u;
            for (int32_t p = (int32_t)end - 1; p >= (int32_t)start; --p) {
                uint32_t w = code[p];
                if (is_nop(w)) continue;
                bool m64 = false;
                uint32_t rd = 32u, rn = 32u;
                bool is_pure = false;
                if (is_mov_reg(w, &m64, &rd, &rn) && rd < 31u) {
                    is_pure = true;
                } else if (((w & 0xfffffc00u) == 0x53001c00u || (w & 0xfffffc00u) == 0x12001c00u) &&
                           bits(w, 4, 0) < 31u) {
                    rd = bits(w, 4, 0);
                    is_pure = true;
                } else if ((w & 0x7fe00000u) == 0x52800000u && bits(w, 4, 0) < 31u) {
                    rd = bits(w, 4, 0);
                    is_pure = true;
                }
                if (is_pure) {
                    uint64_t bit = UINT64_C(1) << rd;
                    bool dead = ((killed_after & bit) && !(read_after & bit));
                    if (!dead && !(read_after & bit) && end < nw) {
                        if (!(dead_out_checked & bit)) {
                            dead_out_checked |= bit;
                            if (reg_dead_from(code, base_pc, nw, end, rd, is_label,
                                              targets, target_count, jumps, jump_count,
                                              dynamic_sp, 0))
                                dead_out_mask |= bit;
                        }
                        if (dead_out_mask & bit) dead = true;
                    }
                    if (dead) {
                        code[p] = NOP_WORD;
                        changed = true;
                        continue;
                    }
                }
                InsnDesc d = describe_insn(w, false);
                killed_after |= d.gpr_write;
                read_after = (read_after & ~d.gpr_write) | d.gpr_read;
            }
            i = (end == start) ? (start + 1u) : end;
        }
        if (!changed) break;
    }
}

static void pass_promote_local_slots(const EmFn *e, uint32_t *code, uint32_t base_pc, uint32_t nw,
                                     const bool *is_label, const bool *has_reloc,
                                     const EmLabelTarget *targets, uint32_t target_count,
                                     const EmJumpEntry *jumps, uint32_t jump_count,
                                     bool dynamic_sp, const FrameSlots *frame) {
    const uint8_t *home_mask = NULL, *unsafe_mask = NULL;
    uint32_t fb = 0u;
    if (!build_stlf_home_masks(e, code, nw, frame, &home_mask, &unsafe_mask, &fb))
        return;

    uint32_t i = 0u;
    while (i < nw) {
        while (i < nw && (has_reloc[i] || is_any_branch_or_term(code[i]) || is_adr(code[i])))
            i++;
        uint32_t start = i;
        while (i < nw && (i == start || !is_label[i]) && !has_reloc[i] &&
               !is_any_branch_or_term(code[i]) && !is_adr(code[i]))
            i++;
        uint32_t end = i;
        if (end - start < 4u) continue;

        /* Scan block for strictly-home 64/32/8-bit SP accesses and used GPR mask. */
        typedef struct LocSlot {
            int64_t off;
            uint32_t size;
            uint32_t first_st;
            uint32_t last_ld;
            uint32_t n_st;
            uint32_t n_ld;
            bool ok;
            uint32_t reg;
        } LocSlot;
        enum { MAX_LOC = 16 };
        LocSlot ls[MAX_LOC];
        uint32_t n_ls = 0u;
        uint64_t used_mask = 0u;
        bool block_ok = true;
        for (uint32_t p = start; p < end; ++p) {
            uint32_t w = code[p];
            if (is_nop(w)) continue;
            InsnDesc d = describe_insn(w, dynamic_sp);
            if (d.barrier || d.writes_sp) { block_ok = false; break; }
            used_mask |= d.gpr_read | d.gpr_write;
            if ((d.mem_load || d.mem_store) && d.mem_known && d.mem_base_sp) {
                bool is_st64 = (w & 0xffc00000u) == 0xf9000000u && bits(w, 9, 5) == 31u;
                bool is_ld64 = (w & 0xffc00000u) == 0xf9400000u && bits(w, 9, 5) == 31u;
                bool is_st32 = (w & 0xffc00000u) == 0xb9000000u && bits(w, 9, 5) == 31u;
                bool is_ld32 = (w & 0xffc00000u) == 0xb9400000u && bits(w, 9, 5) == 31u;
                bool is_st8 = (w & 0xffc00000u) == 0x39000000u && bits(w, 9, 5) == 31u;
                bool is_ld8 = (w & 0xffc00000u) == 0x39400000u && bits(w, 9, 5) == 31u;
                bool is_st = is_st64 || is_st32 || is_st8;
                bool is_ld = is_ld64 || is_ld32 || is_ld8;
                uint32_t sz = (is_st64 || is_ld64) ? 8u : (is_st32 || is_ld32) ? 4u : 1u;
                int64_t off = d.mem_off;
                if (!is_st && !is_ld) {
                    /* Disqualify any overlapping tracked slot. */
                    for (uint32_t k = 0; k < n_ls; ++k) {
                        if (off < ls[k].off + (int64_t)ls[k].size && ls[k].off < off + (int64_t)d.mem_size)
                            ls[k].ok = false;
                    }
                    continue;
                }
                if (!slot_is_strictly_home(e, off, sz, home_mask, unsafe_mask, fb)) continue;
                uint32_t idx = n_ls;
                for (uint32_t k = 0; k < n_ls; ++k) {
                    if (ls[k].off == off) {
                        idx = k;
                        if (ls[k].size != sz) ls[k].ok = false;
                        break;
                    }
                    if (off < ls[k].off + (int64_t)ls[k].size && ls[k].off < off + (int64_t)sz)
                        ls[k].ok = false;
                }
                if (idx == n_ls) {
                    if (n_ls >= MAX_LOC) continue;
                    ls[n_ls] = (LocSlot){ .off = off, .size = sz, .first_st = end, .last_ld = 0u,
                                          .n_st = 0u, .n_ld = 0u, .ok = true, .reg = 31u };
                    n_ls++;
                }
                if (is_st) {
                    if (ls[idx].n_st == 0u) ls[idx].first_st = p;
                    ls[idx].n_st++;
                } else {
                    if (ls[idx].n_st == 0u) ls[idx].ok = false; /* loaded before stored */
                    ls[idx].n_ld++;
                    ls[idx].last_ld = p;
                }
            } else if ((d.mem_load || d.mem_store) && d.reads_sp && !d.mem_known) {
                block_ok = false;
                break;
            }
        }
        if (!block_ok || n_ls == 0u) continue;

        static const uint32_t pool[] = {10u, 12u, 13u, 14u, 15u, 16u, 17u, 9u, 11u,
                                        2u, 3u, 4u, 5u, 6u, 7u};
        uint64_t claimed = 0u, claimed64 = 0u;
        bool promoted_any = false;
        for (uint32_t k = 0; k < n_ls; ++k) {
            if (!ls[k].ok || ls[k].n_st == 0u || ls[k].n_ld == 0u || ls[k].first_st >= ls[k].last_ld)
                continue;
            if (!slot_dead_from(code, base_pc, nw, end, ls[k].off, ls[k].size,
                                targets, target_count, jumps, jump_count, dynamic_sp, frame))
                continue;
            uint32_t pick = 31u;
            for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]); ++pi) {
                uint32_t c = pool[pi];
                if ((used_mask | claimed) & (UINT64_C(1) << c)) continue;
                if (reg_dead_from(code, base_pc, nw, end, c, is_label,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    pick = c;
                    break;
                }
            }
            if (pick >= 31u) continue;
            ls[k].reg = pick;
            claimed |= UINT64_C(1) << pick;
            if (ls[k].size == 8u) claimed64 |= UINT64_C(1) << pick;
            promoted_any = true;
        }
        if (!promoted_any) continue;

        /* Rewrite promoted stores/loads to register moves. */
        for (uint32_t p = start; p < end; ++p) {
            uint32_t w = code[p];
            bool is_st64 = (w & 0xffc00000u) == 0xf9000000u && bits(w, 9, 5) == 31u;
            bool is_ld64 = (w & 0xffc00000u) == 0xf9400000u && bits(w, 9, 5) == 31u;
            bool is_st32 = (w & 0xffc00000u) == 0xb9000000u && bits(w, 9, 5) == 31u;
            bool is_ld32 = (w & 0xffc00000u) == 0xb9400000u && bits(w, 9, 5) == 31u;
            bool is_st8 = (w & 0xffc00000u) == 0x39000000u && bits(w, 9, 5) == 31u;
            bool is_ld8 = (w & 0xffc00000u) == 0x39400000u && bits(w, 9, 5) == 31u;
            if (!is_st64 && !is_ld64 && !is_st32 && !is_ld32 && !is_st8 && !is_ld8) continue;
            uint32_t sz = (is_st64 || is_ld64) ? 8u : (is_st32 || is_ld32) ? 4u : 1u;
            int64_t off = (int64_t)bits(w, 21, 10) * (int64_t)sz;
            for (uint32_t k = 0; k < n_ls; ++k) {
                if (ls[k].reg >= 31u || ls[k].off != off || ls[k].size != sz) continue;
                uint32_t r = ls[k].reg;
                uint32_t rt = bits(w, 4, 0);
                if (is_st64) code[p] = (rt == r) ? NOP_WORD : (0xaa0003e0u | (rt << 16) | r);
                else if (is_ld64) code[p] = (rt == r) ? NOP_WORD : (0xaa0003e0u | (r << 16) | rt);
                else if (is_st32) code[p] = (rt == r) ? NOP_WORD : (0x2a0003e0u | (rt << 16) | r);
                else if (is_ld32 || is_ld8) code[p] = (rt == r) ? NOP_WORD : (0x2a0003e0u | (r << 16) | rt);
                else code[p] = 0x12001c00u | (rt << 5) | r; /* and wR, wT, #0xff */
                break;
            }
        }
        if (!claimed64) continue;
        claimed = claimed64;

        /* Clean up intra-block copies/base-forwarding exposed by promotion:
         * 1. producer rd; ...; mov rP, rd (rd overwritten/dead) -> producer rP
         * 2. mov xT, xB; ...; ldr/str [xT, ...] / add xD, xT, #imm / mov xD, xT
         * 3. add xT, xB, #imm; ...; ldr/str [xT, #0] -> ldr/str [xB, #imm] */
        for (uint32_t p = start; p < end; ++p) {
            uint32_t w = code[p];
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            if (!is_mov_reg(w, &m64, &mrd, &mrn) || !m64 || mrd >= 29u || mrn >= 29u) continue;
            if (mrd == mrn) { code[p] = NOP_WORD; continue; }
            /* Backward: fuse producer writing mrn directly into mrd when mrd is unused in between. */
            if ((claimed & (UINT64_C(1) << mrd)) != 0u) {
                for (uint32_t q = p; q > start;) {
                    q--;
                    uint32_t wq = code[q];
                    if (is_nop(wq)) continue;
                    InsnDesc dq = describe_insn(wq, dynamic_sp);
                    if ((dq.gpr_write & (UINT64_C(1) << mrn)) && is_safe_gpr_rd_rewrite(wq) &&
                        bits(wq, 4, 0) == mrn) {
                        bool safe = true;
                        uint64_t mrd_m = UINT64_C(1) << mrd;
                        uint64_t mrn_m = UINT64_C(1) << mrn;
                        for (uint32_t t = q + 1u; t < p; ++t) {
                            if (is_nop(code[t])) continue;
                            InsnDesc dt = describe_insn(code[t], dynamic_sp);
                            if ((dt.gpr_read | dt.gpr_write) & mrd_m) { safe = false; break; }
                            if (dt.gpr_read & mrn_m) { safe = false; break; }
                        }
                        if (safe && reg_dead_from(code, base_pc, nw, p + 1u, mrn, is_label,
                                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                            code[q] = (wq & ~0x1fu) | mrd;
                            code[p] = NOP_WORD;
                        }
                    }
                    break;
                }
            }
        }
        /* Forward copy-prop for mov xT, xB (including chained promoted registers). */
        uint8_t copy_of[32];
        for (int r = 0; r < 32; ++r) copy_of[r] = 31u;
        for (uint32_t p = start; p < end; ++p) {
            uint32_t w = code[p];
            if (is_nop(w)) continue;
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            if (is_mov_reg(w, &m64, &mrd, &mrn) && m64 && mrd < 29u && mrn < 29u) {
                uint32_t root = (copy_of[mrn] < 29u) ? copy_of[mrn] : mrn;
                if (root != mrn) {
                    code[p] = 0xaa0003e0u | (root << 16) | mrd;
                    mrn = root;
                }
                for (int r = 0; r < 32; ++r)
                    if (copy_of[r] == mrd) copy_of[r] = 31u;
                copy_of[mrd] = (uint8_t)((mrd == mrn) ? 31u : mrn);
                if (mrd == mrn) code[p] = NOP_WORD;
                continue;
            }
            /* Rewrite base register in loads/stores, madd ra, and add #imm when copy_of[rn] is valid. */
            uint32_t arn = 0u, ard = 0u, aimm = 0u;
            if ((w & 0xffe08000u) == 0x9b000000u) {
                uint32_t ra = bits(w, 14, 10);
                if (ra < 29u && copy_of[ra] < 29u) {
                    code[p] = (w & ~(0x1fu << 10)) | (copy_of[ra] << 10);
                    w = code[p];
                }
            } else if (is_add_imm64_nonsp(w, &ard, &arn, &aimm) && copy_of[arn] < 29u) {
                uint32_t nb = copy_of[arn];
                code[p] = (w & ~(0x1fu << 5)) | (nb << 5);
                w = code[p];
            } else if (((w & 0x3b000000u) == 0x39000000u ||
                        (w & 0x3b200c00u) == 0x38000000u ||
                        (w & 0x3b20ec00u) == 0x38206800u)) {
                uint32_t br = bits(w, 9, 5);
                if (br < 29u && copy_of[br] < 29u) {
                    rewrite_ldst_base_reg(&code[p], br, copy_of[br]);
                    w = code[p];
                }
            }
            InsnDesc d = describe_insn(w, dynamic_sp);
            for (int r = 0; r < 32; ++r) {
                if ((d.gpr_write & (UINT64_C(1) << r)) != 0u) {
                    copy_of[r] = 31u;
                    for (int k = 0; k < 32; ++k)
                        if (copy_of[k] == r) copy_of[k] = 31u;
                }
            }
        }
        /* Drop dead `mov xD, xS` before folding `add xT, xB, #imm` so dead copies
         * (e.g. `mov x17, x15`) do not block `[xB, #imm]` folding. */
        for (uint32_t p = start; p < end; ++p) {
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            if (!is_mov_reg(code[p], &m64, &mrd, &mrn) || !m64 || mrd >= 29u) continue;
            if (reg_dead_from(code, base_pc, nw, p + 1u, mrd, is_label,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0))
                code[p] = NOP_WORD;
        }
        /* Fold `add xT, xB, #imm; ...; ldr/str xV, [xT, #0]` -> `ldr/str xV, [xB, #imm]`. */
        for (uint32_t p = start; p < end; ++p) {
            uint32_t ard = 0u, arn = 0u, aimm = 0u;
            if (!is_add_imm64_nonsp(code[p], &ard, &arn, &aimm) || aimm == 0u) continue;
            if (!(claimed & (UINT64_C(1) << ard))) continue;
            uint64_t ard_m = UINT64_C(1) << ard;
            uint64_t arn_m = UINT64_C(1) << arn;
            bool ok_all = true;
            bool any_folded = false;
            for (uint32_t q = p + 1u; q < end; ++q) {
                uint32_t wq = code[q];
                if (is_nop(wq)) continue;
                InsnDesc dq = describe_insn(wq, dynamic_sp);
                if (dq.gpr_write & ard_m) break;
                if (dq.gpr_read & ard_m) {
                    bool is_uimm64 = ((wq & 0xffc00000u) == 0xf9400000u ||
                                      (wq & 0xffc00000u) == 0xf9000000u) &&
                                     bits(wq, 9, 5) == ard && bits(wq, 4, 0) != ard &&
                                     bits(wq, 21, 10) == 0u && (aimm & 7u) == 0u &&
                                     (aimm >> 3) <= 0xfffu;
                    if (!is_uimm64) { ok_all = false; break; }
                    code[q] = (wq & ~((0xfffu << 10) | (0x1fu << 5))) |
                              ((aimm >> 3) << 10) | (arn << 5);
                    any_folded = true;
                }
                if (dq.gpr_write & arn_m) break;
            }
            if (ok_all && any_folded &&
                reg_dead_from(code, base_pc, nw, end, ard, is_label,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[p] = NOP_WORD;
            }
        }
    }
}

static void pass_fold_addsub_ovf(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                 const bool *is_br_target, const bool *has_reloc,
                                 const EmLabelTarget *targets, uint32_t target_count,
                                 const EmJumpEntry *jumps, uint32_t jump_count,
                                 bool dynamic_sp) {
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i] || !is_bcond(code[i])) continue;
        uint32_t bcc = bits(code[i], 3, 0);
        if (bcc != 6u && bcc != 7u) continue;
        int ji = find_jump_at(jumps, jump_count, base_pc + i * 4u);
        if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) continue;
        uint32_t tpc = targets[jumps[ji].label].pc;
        if (tpc < base_pc) continue;
        uint32_t tidx = (tpc - base_pc) / 4u;
        if (tidx > nw) continue;
        uint32_t adds_idx = UINT32_MAX;
        bool is_sub = false, is_imm = false;
        for (uint32_t back = 1u; back <= 5u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_br_target[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xffe0fc00u) == 0xab000000u) { adds_idx = k; is_sub = false; is_imm = false; break; }
            if ((wk & 0xffe0fc00u) == 0xeb000000u) { adds_idx = k; is_sub = true; is_imm = false; break; }
            if ((wk & 0xff800000u) == 0xb1000000u) { adds_idx = k; is_sub = false; is_imm = true; break; }
            if ((wk & 0xff800000u) == 0xf1000000u) { adds_idx = k; is_sub = true; is_imm = true; break; }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.writes_nzcv || dk.barrier) break;
        }
        if (adds_idx == UINT32_MAX) continue;
        uint32_t wa = code[adds_idx];
        if (is_imm) {
            uint32_t rt = bits(wa, 4, 0), rx = bits(wa, 9, 5);
            uint32_t sh_imm = bits(wa, 22, 10);
            if (rt >= 29u || rx >= 29u) continue;
            if (!check_dead_on_branch_and_fall(code, base_pc, nw, is_br_target, targets, target_count,
                                               jumps, jump_count, dynamic_sp, i, tidx, rt))
                continue;
            uint32_t plain_opc = is_sub ? 0xd1000000u : 0x91000000u;
            uint32_t flags_opc = is_sub ? 0xf1000000u : 0xb1000000u;
            bool folded_fwd = false;
            if (rt != rx) {
                for (uint32_t m = adds_idx + 1u; m < i; ++m) {
                    if (is_br_target[m] || has_reloc[m]) break;
                    uint32_t wm = code[m];
                    if (is_nop(wm)) continue;
                    if ((wm & 0xff800000u) == plain_opc && bits(wm, 9, 5) == rx &&
                        bits(wm, 22, 10) == sh_imm) {
                        uint32_t ard = bits(wm, 4, 0);
                        if (ard < 29u && ard != 18u) {
                            bool ok = true;
                            uint64_t ard_m = UINT64_C(1) << ard, rx_m = UINT64_C(1) << rx;
                            for (uint32_t q = adds_idx + 1u; q < m; ++q) {
                                if (is_nop(code[q])) continue;
                                InsnDesc dq = describe_insn(code[q], dynamic_sp);
                                if ((dq.gpr_read | dq.gpr_write) & ard_m) { ok = false; break; }
                                if (dq.gpr_write & rx_m) { ok = false; break; }
                            }
                            if (ok && ard == rx &&
                                !reg_dead_from(code, base_pc, nw, tidx, ard, is_br_target,
                                               targets, target_count, jumps, jump_count, dynamic_sp, 0))
                                ok = false;
                            if (ok && rt != ard) {
                                uint64_t rtm = UINT64_C(1) << rt;
                                for (uint32_t q = adds_idx + 1u; q < i; ++q) {
                                    if (q == m || is_nop(code[q])) continue;
                                    InsnDesc dq = describe_insn(code[q], dynamic_sp);
                                    if (dq.gpr_read & rtm) { ok = false; break; }
                                    if (dq.gpr_write & rtm) break;
                                }
                            }
                            if (ok) {
                                code[adds_idx] = flags_opc | (sh_imm << 10) | (rx << 5) | ard;
                                code[m] = NOP_WORD;
                                folded_fwd = true;
                            }
                            break;
                        }
                    }
                    InsnDesc dm = describe_insn(wm, dynamic_sp);
                    if (dm.barrier || (dm.gpr_write & (UINT64_C(1) << rx))) break;
                }
            }
            if (folded_fwd) continue;
            uint32_t ra = rx, seen = 0u;
            for (uint32_t k = adds_idx; k > 0u && seen < 6u;) {
                k--;
                if (is_br_target[k + 1u] || has_reloc[k]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                seen++;
                bool m64 = false;
                uint32_t mrd = 0u, mrn = 0u;
                if (is_mov_reg(wk, &m64, &mrd, &mrn) && m64 && mrn < 29u && mrd == ra) {
                    ra = mrn;
                    continue;
                }
                InsnDesc dk = describe_insn(wk, dynamic_sp);
                if (dk.barrier || (dk.gpr_write & (UINT64_C(1) << ra))) break;
            }
            uint32_t add_idx = UINT32_MAX, rd_add = 31u;
            seen = 0u;
            for (uint32_t k = adds_idx; k > 0u && seen < 6u;) {
                k--;
                if (is_br_target[k + 1u] || has_reloc[k]) break;
                uint32_t wk = code[k];
                if (is_nop(wk)) continue;
                seen++;
                if ((wk & 0xff800000u) == plain_opc && bits(wk, 9, 5) == ra &&
                    bits(wk, 22, 10) == sh_imm) {
                    uint32_t ard = bits(wk, 4, 0);
                    if (ard < 29u && ard != 18u) { add_idx = k; rd_add = ard; break; }
                }
                if (describe_insn(wk, dynamic_sp).barrier) break;
            }
            if (add_idx == UINT32_MAX || rd_add >= 29u || rd_add == 18u ||
                rd_add == rx || rd_add == ra)
                continue;
            bool ok_rd = true;
            uint64_t rd_m = UINT64_C(1) << rd_add, src_m = UINT64_C(1) << ra;
            for (uint32_t m = add_idx + 1u; m < i; ++m) {
                if (m == adds_idx || is_nop(code[m])) continue;
                InsnDesc dm = describe_insn(code[m], dynamic_sp);
                if ((dm.gpr_read | dm.gpr_write) & rd_m) { ok_rd = false; break; }
                if (m < adds_idx && (dm.gpr_write & src_m)) { ok_rd = false; break; }
            }
            if (ok_rd && rt != rd_add) {
                uint64_t rtm = UINT64_C(1) << rt;
                for (uint32_t m = adds_idx + 1u; m < i; ++m) {
                    if (is_nop(code[m])) continue;
                    InsnDesc dm = describe_insn(code[m], dynamic_sp);
                    if (dm.gpr_read & rtm) { ok_rd = false; break; }
                    if (dm.gpr_write & rtm) break;
                }
            }
            if (!ok_rd) continue;
            code[add_idx] = NOP_WORD;
            code[adds_idx] = flags_opc | (sh_imm << 10) | (ra << 5) | rd_add;
            continue;
        }
        uint32_t rt = bits(wa, 4, 0), rx = bits(wa, 9, 5), ry = bits(wa, 20, 16);
        if (rt >= 29u || rx >= 29u || ry >= 29u) continue;
        if (!check_dead_on_branch_and_fall(code, base_pc, nw, is_br_target, targets, target_count,
                                           jumps, jump_count, dynamic_sp, i, tidx, rt))
            continue;
        uint32_t plain_opc = is_sub ? 0xcb000000u : 0x8b000000u;
        uint32_t flags_opc = is_sub ? 0xeb000000u : 0xab000000u;
        bool folded_fwd = false;
        if (rt != rx && rt != ry) {
            for (uint32_t m = adds_idx + 1u; m < i; ++m) {
                if (is_br_target[m] || has_reloc[m]) break;
                uint32_t wm = code[m];
                if (is_nop(wm)) continue;
                if ((wm & 0xffe0fc00u) == plain_opc) {
                    uint32_t ard = bits(wm, 4, 0), arn = bits(wm, 9, 5), arm = bits(wm, 20, 16);
                    bool match = is_sub ? (arn == rx && arm == ry)
                                        : ((arn == rx && arm == ry) || (arn == ry && arm == rx));
                    if (match && ard < 29u && ard != 18u) {
                        bool ok = true;
                        uint64_t ard_m = UINT64_C(1) << ard;
                        uint64_t src_m = (UINT64_C(1) << rx) | (UINT64_C(1) << ry);
                        for (uint32_t q = adds_idx + 1u; q < m; ++q) {
                            if (is_nop(code[q])) continue;
                            InsnDesc dq = describe_insn(code[q], dynamic_sp);
                            if ((dq.gpr_read | dq.gpr_write) & ard_m) { ok = false; break; }
                            if (dq.gpr_write & src_m) { ok = false; break; }
                        }
                        if (ok && rt != ard) {
                            uint64_t rtm = UINT64_C(1) << rt;
                            for (uint32_t q = adds_idx + 1u; q < i; ++q) {
                                if (q == m || is_nop(code[q])) continue;
                                InsnDesc dq = describe_insn(code[q], dynamic_sp);
                                if (dq.gpr_read & rtm) { ok = false; break; }
                                if (dq.gpr_write & rtm) break;
                            }
                        }
                        if (ok) {
                            code[adds_idx] = flags_opc | (ry << 16) | (rx << 5) | ard;
                            code[m] = NOP_WORD;
                            folded_fwd = true;
                        }
                        break;
                    }
                }
                InsnDesc dm = describe_insn(wm, dynamic_sp);
                if (dm.barrier || (dm.gpr_write & ((UINT64_C(1) << rx) | (UINT64_C(1) << ry)))) break;
            }
        }
        if (folded_fwd) continue;
        uint32_t ra = rx, rb = ry, seen = 0u;
        for (uint32_t k = adds_idx; k > 0u && seen < 6u;) {
            k--;
            if (is_br_target[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen++;
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            if (is_mov_reg(wk, &m64, &mrd, &mrn) && m64 && mrn < 29u) {
                if (mrd == ra) { ra = mrn; continue; }
                if (mrd == rb) { rb = mrn; continue; }
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier) break;
            if (dk.gpr_write & ((UINT64_C(1) << ra) | (UINT64_C(1) << rb))) break;
        }
        uint32_t add_idx = UINT32_MAX, rd_add = 31u;
        seen = 0u;
        for (uint32_t k = adds_idx; k > 0u && seen < 6u;) {
            k--;
            if (is_br_target[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            seen++;
            if ((wk & 0xffe0fc00u) == plain_opc) {
                uint32_t ard = bits(wk, 4, 0), arn = bits(wk, 9, 5), arm = bits(wk, 20, 16);
                bool match = is_sub ? (arn == ra && arm == rb)
                                    : ((arn == ra && arm == rb) || (arn == rb && arm == ra));
                if (ard < 29u && ard != 18u && match) {
                    add_idx = k;
                    rd_add = ard;
                    break;
                }
            }
            if (describe_insn(wk, dynamic_sp).barrier) break;
        }
        if (add_idx == UINT32_MAX || rd_add >= 29u || rd_add == 18u) continue;
        if (rd_add == rx || rd_add == ry || rd_add == ra || rd_add == rb) continue;
        bool ok_rd = true;
        uint64_t rd_m = UINT64_C(1) << rd_add, src_m = (UINT64_C(1) << ra) | (UINT64_C(1) << rb);
        for (uint32_t m = add_idx + 1u; m < i; ++m) {
            if (m == adds_idx || is_nop(code[m])) continue;
            InsnDesc dm = describe_insn(code[m], dynamic_sp);
            if ((dm.gpr_read | dm.gpr_write) & rd_m) { ok_rd = false; break; }
            if (m < adds_idx && (dm.gpr_write & src_m)) { ok_rd = false; break; }
        }
        if (ok_rd && rt != rd_add) {
            uint64_t rtm = UINT64_C(1) << rt;
            for (uint32_t m = adds_idx + 1u; m < i; ++m) {
                if (is_nop(code[m])) continue;
                InsnDesc dm = describe_insn(code[m], dynamic_sp);
                if (dm.gpr_read & rtm) { ok_rd = false; break; }
                if (dm.gpr_write & rtm) break;
            }
        }
        if (!ok_rd) continue;
        code[add_idx] = NOP_WORD;
        code[adds_idx] = flags_opc | (rb << 16) | (ra << 5) | rd_add;
    }
}

static void pass_fold_countdown(uint32_t *code, uint32_t base_pc, uint32_t nw,
                                const bool *is_label, const bool *has_reloc,
                                const EmLabelTarget *targets, uint32_t target_count,
                                EmJumpEntry *jumps, uint32_t jump_count,
                                bool dynamic_sp) {
    for (uint32_t i = 0; i + 4u < nw; ++i) {
        if (has_reloc[i] || is_label[i + 1u]) continue;
        uint32_t ws = code[i];
        if ((ws & 0xfffffc00u) != 0xd1000400u) continue;
        uint32_t rt = bits(ws, 4, 0), rc = bits(ws, 9, 5);
        if (rt >= 29u || rc >= 29u || rt == rc) continue;
        if (code[i + 1u] != (0xf100041fu | (rc << 5))) continue;
        uint32_t beq_idx = UINT32_MAX;
        uint64_t rtm = UINT64_C(1) << rt, rcm = UINT64_C(1) << rc;
        for (uint32_t k = i + 2u; k < nw && k <= i + 6u; ++k) {
            if (is_label[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if (is_bcond(wk) && bits(wk, 3, 0) == 0u) { beq_idx = k; break; }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || ((dk.gpr_read | dk.gpr_write) & (rtm | rcm))) break;
        }
        if (beq_idx == UINT32_MAX || beq_idx + 2u >= nw) continue;
        if (is_label[beq_idx + 1u] || is_label[beq_idx + 2u] ||
            has_reloc[beq_idx + 1u] || has_reloc[beq_idx + 2u]) continue;
        bool m64 = false;
        uint32_t mrd = 0u, mrn = 0u;
        if (!is_mov_reg(code[beq_idx + 1u], &m64, &mrd, &mrn) || !m64 || mrd != rc || mrn != rt)
            continue;
        if (!is_b(code[beq_idx + 2u])) continue;
        int j_exit = find_jump_at(jumps, jump_count, base_pc + beq_idx * 4u);
        int j_hdr = find_jump_at(jumps, jump_count, base_pc + (beq_idx + 2u) * 4u);
        if (j_exit < 0 || j_hdr < 0) continue;
        if (jumps[j_exit].label >= target_count || !targets[jumps[j_exit].label].placed) continue;
        if (jumps[j_hdr].label >= target_count || !targets[jumps[j_hdr].label].placed) continue;
        uint32_t exit_pc = targets[jumps[j_exit].label].pc;
        uint32_t hdr_pc = targets[jumps[j_hdr].label].pc;
        if (exit_pc < base_pc || hdr_pc < base_pc) continue;
        uint32_t exit_idx = (exit_pc - base_pc) / 4u;
        uint32_t hdr_idx = (hdr_pc - base_pc) / 4u;
        if (exit_idx > nw || hdr_idx >= nw) continue;
        if (!reg_dead_from(code, base_pc, nw, exit_idx, rt, is_label,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        if (!reg_dead_from(code, base_pc, nw, exit_idx, rc, is_label,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        if (!reg_dead_from(code, base_pc, nw, hdr_idx, rt, is_label,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        uint32_t exit_lbl = jumps[j_exit].label;
        uint32_t hdr_lbl = jumps[j_hdr].label;
        code[i] = 0xf1000400u | (rc << 5) | rc;
        code[i + 1u] = NOP_WORD;
        code[beq_idx] = encode_bcond(1u); /* b.ne hdr */
        jumps[j_exit].label = hdr_lbl;
        jumps[j_exit].kind = EM_JUMP_BCOND;
        code[beq_idx + 1u] = 0x14000000u; /* b exit */
        jumps[j_hdr].at = base_pc + (beq_idx + 1u) * 4u;
        jumps[j_hdr].label = exit_lbl;
        jumps[j_hdr].kind = EM_JUMP_B;
        code[beq_idx + 2u] = NOP_WORD;
    }
}

static bool is_32bit_zext_def(uint32_t w, uint32_t *rd_out) {
    uint32_t rd = bits(w, 4, 0);
    if (rd >= 29u) return false;
    bool ok = ((w & 0xffe00000u) == 0x52800000u) || /* movz w */
              ((w & 0xff800000u) == 0x51000000u) || /* sub w imm */
              ((w & 0xff800000u) == 0x11000000u) || /* add w imm */
              ((w & 0xffc00000u) == 0x12000000u) || /* and w imm */
              ((w & 0xffc00000u) == 0x32000000u) || /* orr w imm */
              ((w & 0xffc00000u) == 0x52000000u) || /* eor w imm */
              ((w & 0xff800000u) == 0x53000000u) || /* ubfm w */
              ((w & 0xffc00000u) == 0x39400000u) || /* ldrb uimm */
              ((w & 0xffe0ec00u) == 0x38606800u) || /* ldrb reg */
              ((w & 0xffc00000u) == 0x79400000u) || /* ldrh uimm */
              ((w & 0xffc00000u) == 0xb9400000u) || /* ldr w uimm */
              ((w & 0xffe0ec00u) == 0xb8606800u) || /* ldr w reg */
              ((w & 0xff200000u) == 0x0b000000u) || /* add/sub w reg */
              ((w & 0xff000000u) == 0x0a000000u);   /* log w reg */
    if (!ok) return false;
    if (rd_out) *rd_out = rd;
    return true;
}

static bool is_lsl64_imm(uint32_t w, uint32_t *rd_out, uint32_t *rn_out, uint32_t *sh_out) {
    if ((w & 0xffc00000u) != 0xd3400000u) return false;
    uint32_t immr = bits(w, 21, 16), imms = bits(w, 15, 10);
    if (immr == 0u || imms + 1u != immr) return false;
    if (rd_out) *rd_out = bits(w, 4, 0);
    if (rn_out) *rn_out = bits(w, 9, 5);
    if (sh_out) *sh_out = 64u - immr;
    return true;
}

static void pass_post_layout_scalar_folds(const EmFn *e, uint32_t *code, uint32_t base_pc, uint32_t nw,
                                          const bool *is_br_target, const bool *has_reloc,
                                          const EmLabelTarget *targets, uint32_t target_count,
                                          const EmJumpEntry *jumps, uint32_t jump_count,
                                          bool dynamic_sp, const FrameSlots *frame) {
    /* R1: Drop redundant `ubfx xR, xR, #0, #32` immediately before `and wD, wR, #imm`. */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i] || has_reloc[i + 1u] || is_br_target[i + 1u]) continue;
        uint32_t w0 = code[i], w1 = code[i + 1u];
        if ((w0 & 0xfffffc00u) != 0xd3407c00u) continue;
        uint32_t r = bits(w0, 4, 0), rn = bits(w0, 9, 5);
        if (r != rn || r >= 31u) continue;
        if ((w1 & 0xffc00000u) == 0x12000000u && bits(w1, 9, 5) == r) {
            uint32_t rd = bits(w1, 4, 0);
            if (rd == r || reg_dead_from(code, base_pc, nw, i + 2u, r, is_br_target,
                                         targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[i] = NOP_WORD;
            }
        }
    }

    /* R2: Fold `lsl xT, xI, #s; add xP, xB, xT; ldr xD, [xB, xI, lsl #s]`
     *     -> `add xP, xB, xI, lsl #s; ldr xD, [xP]` (and count-loop `ldr; ...; str [xB, xT]`). */
    for (uint32_t i = 0; i + 2u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t rt = 0u, ri = 0u, sh = 0u;
        if (!is_lsl64_imm(code[i], &rt, &ri, &sh) || rt >= 29u || ri >= 29u || (sh != 2u && sh != 3u))
            continue;
        uint32_t add_idx = UINT32_MAX, rb = 31u, rp = 31u;
        uint64_t rt_m = UINT64_C(1) << rt;
        uint64_t ri_m = UINT64_C(1) << ri;
        for (uint32_t k = i + 1u; k < nw && k <= i + 3u; ++k) {
            if (is_br_target[k] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xffe0fc00u) == 0x8b000000u) {
                uint32_t ard = bits(wk, 4, 0), arn = bits(wk, 9, 5), arm = bits(wk, 20, 16);
                if (arm == rt && arn < 29u && ard < 29u && arn != rt && ard != arn && ard != ri) {
                    add_idx = k; rp = ard; rb = arn; break;
                }
                if (arn == rt && arm < 29u && ard < 29u && arm != rt && ard != arm && ard != ri) {
                    add_idx = k; rp = ard; rb = arm; break;
                }
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || ((dk.gpr_read | dk.gpr_write) & rt_m) || (dk.gpr_write & ri_m))
                break;
        }
        if (add_idx != UINT32_MAX) {
            uint64_t rb_m = UINT64_C(1) << rb, rp_m = UINT64_C(1) << rp;
            if (reg_dead_from(code, base_pc, nw, add_idx + 1u, rt, is_br_target,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[i] = NOP_WORD;
                code[add_idx] = 0x8b000000u | (ri << 16) | (sh << 10) | (rb << 5) | rp;
                uint32_t want_ld = (sh == 3u) ? 0xf8607800u : 0xb8607800u;
                uint32_t new_ld_opc = (sh == 3u) ? 0xf9400000u : 0xb9400000u;
                for (uint32_t q = add_idx + 1u; q < nw && q <= add_idx + 4u; ++q) {
                    if (is_br_target[q] || has_reloc[q]) break;
                    uint32_t wq = code[q];
                    if (is_nop(wq)) continue;
                    if ((wq & 0xffe0fc00u) == want_ld && bits(wq, 9, 5) == rb && bits(wq, 20, 16) == ri) {
                        uint32_t ld_rd = bits(wq, 4, 0);
                        code[q] = new_ld_opc | (rp << 5) | ld_rd;
                        break;
                    }
                    InsnDesc dq = describe_insn(wq, dynamic_sp);
                    if (dq.barrier || (dq.gpr_write & (rp_m | rb_m | ri_m))) break;
                }
                continue;
            }
        }
        /* R2b: `lsl xT, xI, #s; ldr xD, [xB, xI, lsl #s]; ...; str xV, [xB, xT]`
         *      -> `add xT, xB, xI, lsl #s; ldr xD, [xT]; ...; str xV, [xT]`. */
        uint32_t want_ld = (sh == 3u) ? 0xf8607800u : 0xb8607800u;
        uint32_t new_ld_opc = (sh == 3u) ? 0xf9400000u : 0xb9400000u;
        uint32_t want_st = (sh == 3u) ? 0xf8206800u : 0xb8206800u;
        uint32_t new_st_opc = (sh == 3u) ? 0xf9000000u : 0xb9000000u;
        if (!is_br_target[i + 1u] && !has_reloc[i + 1u] &&
            (code[i + 1u] & 0xffe0fc00u) == want_ld && bits(code[i + 1u], 20, 16) == ri) {
            uint32_t base_r = bits(code[i + 1u], 9, 5);
            uint32_t ld_rd = bits(code[i + 1u], 4, 0);
            if (base_r < 29u && base_r != rt && base_r != ri && ld_rd != rt) {
                uint64_t bm = UINT64_C(1) << base_r;
                uint32_t st_idx = UINT32_MAX;
                for (uint32_t q = i + 2u; q < nw && q <= i + 6u; ++q) {
                    if (is_br_target[q] || has_reloc[q]) break;
                    uint32_t wq = code[q];
                    if (is_nop(wq)) continue;
                    if ((wq & 0xffe0fc00u) == want_st &&
                        bits(wq, 9, 5) == base_r && bits(wq, 20, 16) == rt &&
                        bits(wq, 4, 0) != rt) {
                        st_idx = q;
                        break;
                    }
                    InsnDesc dq = describe_insn(wq, dynamic_sp);
                    if (dq.barrier || ((dq.gpr_read | dq.gpr_write) & rt_m) || (dq.gpr_write & bm))
                        break;
                }
                if (st_idx != UINT32_MAX &&
                    reg_dead_from(code, base_pc, nw, st_idx + 1u, rt, is_br_target,
                                  targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                    code[i] = 0x8b000000u | (ri << 16) | (sh << 10) | (base_r << 5) | rt;
                    code[i + 1u] = new_ld_opc | (rt << 5) | ld_rd;
                    code[st_idx] = new_st_opc | (rt << 5) | bits(code[st_idx], 4, 0);
                }
            }
        }
    }

    /* R3: Fold `lsl xD, xA, #s; ...; mov wM, wB; ...; add xD, xD, xM`
     *     -> `add xD, xB, xA, lsl #s` when xB is known zero-extended in bits 63..32
     *     and xM is dead after add. */
    uint32_t zext32 = 0u;
    for (uint32_t i = 0; i < nw; ++i) {
        if (is_br_target[i] || has_reloc[i]) {
            zext32 = 0u;
            if (has_reloc[i]) continue;
        }
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if (is_b(w) || is_br(w) || is_bl(w) || is_ret(w) || is_brk(w) ||
            (w & 0xfffffc1fu) == 0xd63f0000u) {
            zext32 = 0u;
            continue;
        }
        uint32_t lsl_d = 0u, lsl_a = 0u, lsl_sh = 0u;
        if (is_lsl64_imm(w, &lsl_d, &lsl_a, &lsl_sh) && lsl_d < 29u && lsl_a < 29u && lsl_d != lsl_a) {
            uint64_t dm = UINT64_C(1) << lsl_d, am = UINT64_C(1) << lsl_a;
            uint32_t mov_idx = UINT32_MAX, m_dst = 31u, m_src = 31u;
            uint32_t add_idx = UINT32_MAX;
            uint32_t z_snap = zext32;
            for (uint32_t q = i + 1u; q < nw && q <= i + 6u; ++q) {
                if (is_br_target[q] || has_reloc[q]) break;
                uint32_t wq = code[q];
                if (is_nop(wq)) continue;
                if (is_cond_branch(wq) || is_b(wq) || is_bl(wq) || is_br(wq) || is_ret(wq) || is_brk(wq))
                    break;
                if (mov_idx == UINT32_MAX && (wq & 0xffe0ffe0u) == 0x2a0003e0u) {
                    uint32_t md = bits(wq, 4, 0), ms = bits(wq, 20, 16);
                    if (md < 29u && ms < 29u && md != lsl_d && md != lsl_a &&
                        ms != lsl_d && (z_snap & (1u << ms))) {
                        mov_idx = q; m_dst = md; m_src = ms;
                        continue;
                    }
                }
                if (mov_idx != UINT32_MAX && (wq & 0xffe0fc00u) == 0x8b000000u) {
                    uint32_t ard = bits(wq, 4, 0), arn = bits(wq, 9, 5), arm = bits(wq, 20, 16);
                    if (ard == lsl_d &&
                        ((arn == lsl_d && arm == m_dst) || (arn == m_dst && arm == lsl_d))) {
                        add_idx = q;
                        break;
                    }
                }
                InsnDesc dq = describe_insn(wq, dynamic_sp);
                if (dq.barrier || ((dq.gpr_read | dq.gpr_write) & dm) || (dq.gpr_write & am))
                    break;
                if (mov_idx != UINT32_MAX &&
                    (((dq.gpr_read | dq.gpr_write) & (UINT64_C(1) << m_dst)) ||
                     (dq.gpr_write & (UINT64_C(1) << m_src))))
                    break;
                uint32_t zrd = 0u;
                if (is_32bit_zext_def(wq, &zrd)) z_snap |= (1u << zrd);
                else z_snap &= ~(uint32_t)(dq.gpr_write & 0xffffffffu);
            }
            if (mov_idx != UINT32_MAX && add_idx != UINT32_MAX &&
                reg_dead_from(code, base_pc, nw, add_idx + 1u, m_dst, is_br_target,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                code[i] = NOP_WORD;
                code[mov_idx] = NOP_WORD;
                code[add_idx] = 0x8b000000u | (lsl_a << 16) | (lsl_sh << 10) | (m_src << 5) | lsl_d;
            }
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (!is_cond_branch(w)) {
            uint32_t zrd = 0u;
            if (is_32bit_zext_def(w, &zrd)) zext32 |= (1u << zrd);
            else zext32 &= ~(uint32_t)(d.gpr_write & 0xffffffffu);
        }
    }

    /* R4: Fold `mov xT, xB; ldr dD, [xT, #0]; ...; add xB, xB, #8; ...; str dS, [xT, #0]`
     *     -> `ldr dD, [xB, #0]; ...; str dS, [xB], #8` when xT is dead after str. */
    for (uint32_t i = 0; i + 3u < nw; ++i) {
        if (has_reloc[i]) continue;
        bool m64 = false;
        uint32_t rt = 0u, rb = 0u;
        if (!is_mov_reg(code[i], &m64, &rt, &rb) || !m64 || rt >= 29u || rb >= 29u || rt == rb)
            continue;
        uint32_t ld_idx = UINT32_MAX, add_idx = UINT32_MAX, st_idx = UINT32_MAX;
        uint64_t rt_m = UINT64_C(1) << rt, rb_m = UINT64_C(1) << rb;
        bool ok = true;
        for (uint32_t q = i + 1u; q < nw && q <= i + 10u; ++q) {
            if (is_br_target[q] || has_reloc[q]) { ok = false; break; }
            uint32_t wq = code[q];
            if (is_nop(wq)) continue;
            if (is_cond_branch(wq)) {
                int j_tr = find_jump_at(jumps, jump_count, base_pc + q * 4u);
                uint32_t tidx = nw;
                if (j_tr >= 0 && jumps[j_tr].label < target_count &&
                    targets[jumps[j_tr].label].placed && targets[jumps[j_tr].label].pc >= base_pc)
                    tidx = (targets[jumps[j_tr].label].pc - base_pc) / 4u;
                if (tidx < nw && is_brk(code[tidx])) continue;
                ok = false; break;
            }
            if (is_any_branch_or_term(wq)) { ok = false; break; }
            if (ld_idx == UINT32_MAX && (wq & 0xffc00000u) == 0xfd400000u &&
                bits(wq, 9, 5) == rt && bits(wq, 21, 10) == 0u) {
                ld_idx = q;
                continue;
            }
            if (ld_idx != UINT32_MAX && add_idx == UINT32_MAX &&
                wq == (0x91002000u | (rb << 5) | rb)) {
                add_idx = q;
                continue;
            }
            if (add_idx != UINT32_MAX && (wq & 0xffc00000u) == 0xfd000000u &&
                bits(wq, 9, 5) == rt && bits(wq, 21, 10) == 0u) {
                st_idx = q;
                break;
            }
            InsnDesc dq = describe_insn(wq, dynamic_sp);
            if (dq.barrier || ((dq.gpr_read | dq.gpr_write) & rt_m) ||
                ((dq.gpr_read | dq.gpr_write) & rb_m)) {
                ok = false; break;
            }
        }
        if (!ok || ld_idx == UINT32_MAX || add_idx == UINT32_MAX || st_idx == UINT32_MAX) continue;
        if (!reg_dead_from(code, base_pc, nw, st_idx + 1u, rt, is_br_target,
                           targets, target_count, jumps, jump_count, dynamic_sp, 0))
            continue;
        uint32_t d_ld = bits(code[ld_idx], 4, 0), d_st = bits(code[st_idx], 4, 0);
        code[i] = NOP_WORD;
        code[ld_idx] = 0xfd400000u | (rb << 5) | d_ld;
        code[add_idx] = NOP_WORD;
        code[st_idx] = 0xfc008400u | (rb << 5) | d_st; /* str dS, [xB], #8 */
    }

    /* R5: Bypass 32-bit stack-slot spill/reload (`str wS, [sp, #off]; ...; ldr wD, [sp, #off]`)
     *     in hot straight-line windows (crossing trap-only `b.cc brk #1` or cold `b.cc`). */
    const uint8_t *home_mask = NULL, *unsafe_mask = NULL;
    uint32_t fb = 0u;
    bool have_home = build_stlf_home_masks(e, code, nw, frame,
                                           &home_mask, &unsafe_mask, &fb);
    for (uint32_t i = 0; have_home && i + 2u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wi = code[i];
        if ((wi & 0xffc00000u) != 0xb9000000u || bits(wi, 9, 5) != 31u) continue;
        uint32_t ws = bits(wi, 4, 0);
        if (ws >= 29u) continue;
        int64_t off = (int64_t)bits(wi, 21, 10) * 4;
        if (!slot_is_strictly_home(e, off, 4u, home_mask, unsafe_mask, fb)) continue;
        uint64_t used = UINT64_C(1) << ws;
        uint32_t ld_idx = UINT32_MAX;
        bool ws_clobbered = false, crossed_cold = false;
        for (uint32_t q = i + 1u; q < nw && q <= i + 10u; ++q) {
            if (is_br_target[q]) break;
            uint32_t wq = code[q];
            if (has_reloc[q] && !is_adrp(wq) && (wq & 0xffc00000u) != 0x91000000u) break;
            if (is_nop(wq)) continue;
            if (is_cond_branch(wq)) {
                int j_tr = find_jump_at(jumps, jump_count, base_pc + q * 4u);
                uint32_t tidx = nw;
                if (j_tr >= 0 && jumps[j_tr].label < target_count &&
                    targets[jumps[j_tr].label].placed && targets[jumps[j_tr].label].pc >= base_pc)
                    tidx = (targets[jumps[j_tr].label].pc - base_pc) / 4u;
                if (tidx >= nw || !is_brk(code[tidx])) crossed_cold = true;
                continue;
            }
            if (is_any_branch_or_term(wq)) break;
            if ((wq & 0xffc00000u) == 0xb9400000u && bits(wq, 9, 5) == 31u &&
                (int64_t)bits(wq, 21, 10) * 4 == off) {
                if (ws_clobbered) ld_idx = q;
                break;
            }
            if (is_adrp(wq)) {
                uint32_t ard = bits(wq, 4, 0);
                if (ard == ws) ws_clobbered = true;
                if (ard < 31u) used |= UINT64_C(1) << ard;
                continue;
            }
            InsnDesc dq = describe_insn(wq, dynamic_sp);
            if (dq.barrier || dq.writes_sp) break;
            if (dq.mem_store && dq.reads_sp && !dq.mem_known) break;
            if (dq.mem_store && dq.mem_known && dq.mem_base_sp &&
                dq.mem_off < off + 4 && off < dq.mem_off + (int64_t)dq.mem_size)
                break;
            if (dq.gpr_write & (UINT64_C(1) << ws)) ws_clobbered = true;
            used |= dq.gpr_read | dq.gpr_write;
        }
        if (ld_idx == UINT32_MAX) continue;
        static const uint32_t pool[] = {6u, 7u, 8u, 10u, 12u, 13u, 14u, 15u};
        uint32_t sr = 31u;
        for (size_t pi = 0; pi < sizeof(pool) / sizeof(pool[0]); ++pi) {
            uint32_t c = pool[pi];
            if (used & (UINT64_C(1) << c)) continue;
            if (reg_dead_from(code, base_pc, nw, ld_idx + 1u, c, is_br_target,
                              targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                sr = c;
                break;
            }
        }
        if (sr >= 31u) continue;
        if (i > 0u && !is_br_target[i] && !has_reloc[i - 1u] &&
            bits(code[i - 1u], 4, 0) == ws && is_safe_gpr_rd_rewrite(code[i - 1u]) &&
            reg_dead_from(code, base_pc, nw, i + 1u, ws, is_br_target,
                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
            uint32_t ld_rd = bits(code[ld_idx], 4, 0);
            bool drop_st = !crossed_cold &&
                           slot_dead_from(code, base_pc, nw, ld_idx + 1u, off, 4u,
                                          targets, target_count, jumps, jump_count, dynamic_sp, NULL);
            code[i - 1u] = (code[i - 1u] & ~0x1fu) | sr;
            code[i] = drop_st ? NOP_WORD : (0xb9000000u | (bits(wi, 21, 10) << 10) | (31u << 5) | sr);
            code[ld_idx] = 0x2a0003e0u | (sr << 16) | ld_rd;
        }
    }

    /* R6: Fold `mov wD, wS; [<= 3 safe insns]; add wD, wD, wM` -> `add wD, wS, wM` (when wD dead in between). */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wm = code[i];
        if ((wm & 0xffe0ffe0u) != 0x2a0003e0u) continue;
        uint32_t md = bits(wm, 4, 0), ms = bits(wm, 20, 16);
        if (md >= 29u || ms >= 29u || md == ms) continue;
        uint64_t md_m = UINT64_C(1) << md, ms_m = UINT64_C(1) << ms;
        for (uint32_t q = i + 1u; q < nw && q <= i + 4u; ++q) {
            if (is_br_target[q]) break;
            uint32_t wq = code[q];
            if (has_reloc[q]) break;
            if (is_nop(wq)) continue;
            if ((wq & 0xffe0fc00u) == 0x0b000000u && bits(wq, 4, 0) == md) {
                uint32_t rn = bits(wq, 9, 5), rm = bits(wq, 20, 16);
                if (rn == md && rm != md && rm < 29u) {
                    code[q] = 0x0b000000u | (rm << 16) | (ms << 5) | md;
                    code[i] = NOP_WORD;
                    break;
                }
                if (rm == md && rn != md && rn < 29u) {
                    code[q] = 0x0b000000u | (ms << 16) | (rn << 5) | md;
                    code[i] = NOP_WORD;
                    break;
                }
            }
            InsnDesc dq = describe_insn(wq, dynamic_sp);
            if (dq.barrier || ((dq.gpr_read | dq.gpr_write) & md_m) || (dq.gpr_write & ms_m))
                break;
        }
    }

    /* R7: Fold `cset xD, cond; [ubfx xD2, xD, #0, #1;] sub xD2, xZ, xD2` (xZ == 0)
     *     into `csetm xD2, cond` (when NZCV is unmodified and xD is dead if xD != xD2). */
    bool cvalid[32];
    uint64_t cval[32];
    memset(cvalid, 0, sizeof(cvalid));
    memset(cval, 0, sizeof(cval));
    for (uint32_t i = 0u; i < nw; ++i) {
        if (is_br_target[i] || has_reloc[i]) {
            memset(cvalid, 0, sizeof(cvalid));
            if (has_reloc[i]) continue;
        }
        uint32_t w = code[i];
        if (is_nop(w)) continue;
        if ((w & 0xffe0fc00u) == 0xcb000000u) {
            uint32_t sd = bits(w, 4, 0), rz = bits(w, 9, 5), rm = bits(w, 20, 16);
            if (sd < 29u && rz < 29u && rm == sd && cvalid[rz] && cval[rz] == 0u) {
                uint32_t ubfx_idx = UINT32_MAX, need_r = sd;
                for (uint32_t back = 1u; back <= 6u && i >= back; ++back) {
                    uint32_t k = i - back;
                    if (is_br_target[k + 1u] || has_reloc[k]) break;
                    uint32_t wk = code[k];
                    if (is_nop(wk)) continue;
                    if (ubfx_idx == UINT32_MAX && (wk & 0xfffffc00u) == 0xd3400000u &&
                        bits(wk, 4, 0) == sd && bits(wk, 9, 5) < 29u) {
                        ubfx_idx = k;
                        need_r = bits(wk, 9, 5);
                        continue;
                    }
                    uint32_t crd = 0u, ccond = 0u;
                    if (is_cset(wk, &crd, &ccond) && crd == need_r) {
                        code[i] = 0xda9f03e0u | ((ccond ^ 1u) << 12) | sd;
                        if (ubfx_idx != UINT32_MAX) code[ubfx_idx] = NOP_WORD;
                        if (need_r == sd ||
                            reg_dead_from(code, base_pc, nw, i + 1u, need_r, is_br_target,
                                          targets, target_count, jumps, jump_count, dynamic_sp, 0)) {
                            bool nr_read = false;
                            uint64_t nrm = UINT64_C(1) << need_r;
                            uint32_t lim = (ubfx_idx != UINT32_MAX) ? ubfx_idx : i;
                            for (uint32_t m = k + 1u; m < lim; ++m) {
                                if (!is_nop(code[m]) && (describe_insn(code[m], dynamic_sp).gpr_read & nrm)) {
                                    nr_read = true;
                                    break;
                                }
                            }
                            if (!nr_read) code[k] = NOP_WORD;
                        }
                        break;
                    }
                    InsnDesc dk = describe_insn(wk, dynamic_sp);
                    if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & (UINT64_C(1) << need_r))) break;
                    if (ubfx_idx == UINT32_MAX && (dk.gpr_write & (UINT64_C(1) << sd))) break;
                }
            }
        }
        InsnDesc d = describe_insn(w, dynamic_sp);
        if (d.barrier) {
            memset(cvalid, 0, sizeof(cvalid));
        } else if (!track_mov_const(w, cvalid, cval) && d.gpr_write) {
            for (uint32_t r = 0u; r < 31u; ++r) {
                if (d.gpr_write & (UINT64_C(1) << r)) cvalid[r] = false;
            }
        }
    }
}

/* Map placed destinations and inline displacements in one pass each.
 * The destination mask and index of jump sites start zeroed. Before
 * the first rewrite, inline destinations also start basic blocks.
 * Later, relocated instructions no longer supply inline displacements. */
static bool mark_branch_targets(const uint32_t *code, uint32_t base_pc, uint32_t nw,
                                const EmLabelTarget *targets, uint32_t target_count,
                                const EmJumpEntry *jumps, uint32_t jump_count,
                                uint32_t *at, bool *dest, bool *labels, const bool *relocs) {
    index_jumps(at, base_pc, nw, jumps, jump_count);
    for (uint32_t j = 0; j < jump_count; ++j) {
        uint32_t l = jumps[j].label;
        if (l >= target_count || !targets[l].placed) continue;
        uint32_t off = targets[l].pc - base_pc;
        if (off <= nw * 4u) dest[off / 4u] = true;
    }
    bool in_range = true;
    for (uint32_t p = 0; p < nw; ++p) {
        if (at[p] || (relocs && relocs[p]) || (!is_b(code[p]) && !is_cond_branch(code[p]))) continue;
        uint32_t target = inline_branch_target(code[p], p);
        if (target > nw) {
            in_range = false;
            continue;
        }
        dest[target] = true;
        if (labels) labels[target] = true;
    }
    return in_range;
}

/* ---- Top-level entry point ---- */

bool em_sched_optimize(EmFn *e,
                       EmLabelTarget *targets, uint32_t target_count,
                       EmJumpEntry *jumps, uint32_t *jump_count) {
    if (!e || !e->em || !e->cx || !e->f || !targets || !jump_count || (!jumps && *jump_count > 0u)) return true;
    if (!e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE) return true;
    if (e->frame != EM_SYNC || !e->labels || !e->f->blocks.count) return true;
    if (e->em->debug || e->em->dbg) return true;
    if (!em_ok(e)) return false;

    MeSec *sec = me_section(e->em->me, e->em->cg->secs.text);
    if (!sec || !sec->data || sec->len < 8u || (sec->len & 3u)) return true;

    /* Find the earliest placed label PC (strictly after function prologue). */
    uint32_t base_pc = UINT32_MAX;
    for (uint32_t i = 0; i < target_count; ++i) {
        if (targets[i].placed && targets[i].pc < base_pc) base_pc = targets[i].pc;
    }
    uint32_t end_pc = (uint32_t)sec->len;
    if (base_pc == UINT32_MAX || base_pc >= end_pc || ((base_pc | end_pc) & 3u)) return true;
    uint32_t nw = (end_pc - base_pc) / 4u;
    if (nw < 2u || nw > 16384u) return true;

    Arena *scratch = e->cx->scratch;
    bool dynamic_sp = e->plan && e->plan->dynamic_sp;

    FrameSlots frame = index_frame_slots(e, scratch);

    /* Rematerialize single-def immutable constant frame-slot loads before peepholes. */
    if (!pass_remat_const_slots(e, &sec, base_pc, &end_pc, targets, target_count,
                                jumps, *jump_count, dynamic_sp, &frame, scratch))
        return false;
    nw = (end_pc - base_pc) / 4u;
    if (nw < 2u || nw > 16384u) return true;

    bool *is_label = ONE_NEW_N(scratch, bool, nw + 1u);
    bool *is_br_target = ONE_NEW_N(scratch, bool, nw + 1u);
    bool *has_reloc = ONE_NEW_N(scratch, bool, nw + 1u);
    /* If-conversion reuses the jump index for predecessor counts. */
    uint32_t *branch_work = ONE_NEW_N(scratch, uint32_t, nw + 1u);

    for (uint32_t i = 0; i < target_count; ++i) {
        if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
        is_label[(targets[i].pc - base_pc) / 4u] = true;
    }
    uint32_t *code = (uint32_t *)(sec->data + base_pc);
    if (!mark_branch_targets(code, base_pc, nw, targets, target_count, jumps, *jump_count,
                             branch_work, is_br_target, is_label, NULL))
        return true; /* Inline branch outside this function. */
    for (size_t r = 0; r < sec->nrels; ++r) {
        uint32_t addr = (uint32_t)sec->rels[r].r_address;
        if (addr >= base_pc && addr < end_pc)
            has_reloc[(addr - base_pc) / 4u] = true;
    }

    /* Run peephole, if-conversion, stream combiner, latency scheduler, then jump-threading + hot/cold layout. */
    g_dead_fn = e;
    g_dead_sec = sec;
    pass_peephole_and_fusion(code, base_pc, nw, is_label, is_br_target, has_reloc,
                             targets, target_count, jumps, jump_count, dynamic_sp, &frame, scratch);
    pass_dse_frame_slots(e, code, base_pc, nw, is_label, has_reloc,
                         targets, target_count, jumps, *jump_count, dynamic_sp, &frame, scratch);
    pass_dse_overwrite_local(e, code, base_pc, nw, is_label, has_reloc,
                             targets, target_count, jumps, *jump_count, dynamic_sp, &frame);
    pass_if_conversion(code, base_pc, nw, is_label, has_reloc,
                       targets, target_count, jumps, jump_count, branch_work);
    {
        bool clamp_expanded = false;
        if (!pass_range_clamp_ifconv(e, &sec, base_pc, &end_pc, is_label, has_reloc,
                                     targets, target_count, jumps, jump_count,
                                     branch_work, dynamic_sp, scratch, &clamp_expanded)) {
            g_dead_fn = NULL;
            g_dead_sec = NULL;
            return false;
        }
        g_dead_sec = sec;
        if (clamp_expanded) {
            nw = (end_pc - base_pc) / 4u;
            code = (uint32_t *)(sec->data + base_pc);
            is_label = ONE_NEW_N(scratch, bool, nw + 1u);
            is_br_target = ONE_NEW_N(scratch, bool, nw + 1u);
            has_reloc = ONE_NEW_N(scratch, bool, nw + 1u);
            branch_work = ONE_NEW_N(scratch, uint32_t, nw + 1u);
            for (uint32_t i = 0; i < target_count; ++i) {
                if (!targets[i].placed || targets[i].pc < base_pc || targets[i].pc > end_pc) continue;
                is_label[(targets[i].pc - base_pc) / 4u] = true;
            }
            for (size_t r = 0; r < sec->nrels; ++r) {
                uint32_t addr = (uint32_t)sec->rels[r].r_address;
                if (addr >= base_pc && addr < end_pc)
                    has_reloc[(addr - base_pc) / 4u] = true;
            }
        } else {
            memset(branch_work, 0, sizeof(uint32_t) * nw);
            memset(is_br_target, 0, sizeof(bool) * (nw + 1u));
        }
        /* Recompute live targets after flattening diamonds and clamps. */
        mark_branch_targets(code, base_pc, nw, targets, target_count, jumps, *jump_count,
                            branch_work, is_br_target, NULL, has_reloc);
        pass_peephole_and_fusion(code, base_pc, nw, is_br_target, is_br_target, has_reloc,
                                 targets, target_count, jumps, jump_count, dynamic_sp, &frame, scratch);
    }
    pass_peephole_combine(code, base_pc, nw, is_label, has_reloc,
                          targets, target_count, jumps, *jump_count, dynamic_sp);
    pass_schedule_blocks(code, nw, is_label, has_reloc, dynamic_sp);
    pass_thread_jumps(code, base_pc, nw, has_reloc, targets, target_count, jumps, *jump_count);
    /* Rebuild live branch targets after pass_thread_jumps, then fuse exposed
     * `cset r, cond; tbnz/tbz r, #0, L` into `b.cc L` (and drop dead `cset`). */
    memset(branch_work, 0, sizeof(uint32_t) * nw);
    memset(is_br_target, 0, sizeof(bool) * (nw + 1u));
    mark_branch_targets(code, base_pc, nw, targets, target_count, jumps, *jump_count,
                        branch_work, is_br_target, NULL, has_reloc);
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i]) continue;
        uint32_t wb = code[i];
        if (!is_tb(wb) || (((bits(wb, 31, 31) << 5) | bits(wb, 23, 19)) != 0u)) continue;
        if (!branch_work[i]) continue;
        uint32_t ji = branch_work[i] - 1u;
        uint32_t label = jumps[ji].label;
        if (label >= target_count || !targets[label].placed) continue;
        uint32_t target_idx = (targets[label].pc >= base_pc) ? (targets[label].pc - base_pc) / 4u : nw;
        if (target_idx > nw) continue;
        uint32_t br_reg = bits(wb, 4, 0);
        bool br_nz = bits(wb, 24, 24) != 0;
        uint64_t rmask = UINT64_C(1) << br_reg;
        uint32_t eor_idx = UINT32_MAX;
        for (uint32_t back = 1u; back <= 6u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_br_target[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if (eor_idx == UINT32_MAX &&
                (wk == (0xd2400000u | (br_reg << 5) | br_reg) ||
                 wk == (0x52000000u | (br_reg << 5) | br_reg))) {
                eor_idx = k;
                br_nz = !br_nz;
                continue;
            }
            uint32_t crd = 0, ccond = 0;
            if (is_cset(wk, &crd, &ccond) && crd == br_reg) {
                uint32_t final_cond = br_nz ? ccond : (ccond ^ 1u);
                code[i] = encode_bcond(final_cond);
                jumps[ji].kind = EM_JUMP_BCOND;
                if (check_dead_on_branch_and_fall(code, base_pc, nw, is_br_target, targets, target_count,
                                                  jumps, *jump_count, dynamic_sp, i, target_idx, br_reg)) {
                    code[k] = NOP_WORD;
                    if (eor_idx != UINT32_MAX) code[eor_idx] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & rmask) || (dk.gpr_read & rmask)) break;
        }
    }
    /* The preceding fold changes branch kinds but preserves all targets. */
    /* Fold `cset rd, cond; b L` where L is a single-predecessor `tbnz/tbz rd, #0, T; b F`
     * into `b.cc T; b F` (2 words -> 2 words, reusing j_tb and j_f, removing j_b). */
    for (uint32_t i = 0; i + 1u < nw; ++i) {
        if (has_reloc[i] || has_reloc[i + 1u] || is_br_target[i + 1u]) continue;
        uint32_t crd = 0, ccond = 0;
        if (!is_cset(code[i], &crd, &ccond) || !is_b(code[i + 1u])) continue;
        int j_b = find_jump_at(jumps, *jump_count, base_pc + (i + 1u) * 4u);
        if (j_b < 0 || jumps[j_b].kind != EM_JUMP_B) continue;
        uint32_t l_lbl = jumps[j_b].label;
        if (l_lbl >= target_count || !targets[l_lbl].placed || targets[l_lbl].pc < base_pc) continue;
        uint32_t l_idx = (targets[l_lbl].pc - base_pc) / 4u;
        if (l_idx >= nw || l_idx == i || l_idx == i + 1u || has_reloc[l_idx]) continue;
        /* Verify L has no fallthrough from predecessor and exactly 1 incoming jump (j_b). */
        if (l_idx > 0u) {
            uint32_t prev = l_idx - 1u;
            while (prev > 0u && is_nop(code[prev]) && !is_br_target[prev]) prev--;
            uint32_t pw = code[prev];
            if (is_br_target[l_idx] && !is_b(pw) && !is_ret(pw) && !is_brk(pw) && !is_br(pw))
                continue;
            if (!is_b(pw) && !is_ret(pw) && !is_brk(pw) && !is_br(pw))
                continue;
        }
        uint32_t l_preds = 0u;
        for (uint32_t j = 0; j < *jump_count; ++j) {
            if (jumps[j].label == UINT32_MAX || jumps[j].label >= target_count) continue;
            if (!targets[jumps[j].label].placed) continue;
            if (targets[jumps[j].label].pc == targets[l_lbl].pc) l_preds++;
        }
        if (l_preds != 1u) continue;
        bool inline_hit = false;
        for (uint32_t p = 0; p < nw; ++p) {
            uint32_t pw = code[p];
            if (!is_b(pw) && !is_cond_branch(pw)) continue;
            if (find_jump_at(jumps, *jump_count, base_pc + p * 4u) >= 0) continue;
            int64_t delta = is_b(pw) ? (int64_t)((int32_t)(pw << 6) >> 6) * 4
                          : is_tb(pw) ? (int64_t)((int32_t)(pw << 13) >> 18) * 4
                                      : (int64_t)((int32_t)(pw << 8) >> 13) * 4;
            int64_t dest = (int64_t)p * 4 + delta;
            if (dest == (int64_t)l_idx * 4) { inline_hit = true; break; }
        }
        if (inline_hit) continue;
        uint32_t wt = code[l_idx];
        if (!is_tb(wt) || (((bits(wt, 31, 31) << 5) | bits(wt, 23, 19)) != 0u) ||
            bits(wt, 4, 0) != crd)
            continue;
        int j_tb = find_jump_at(jumps, *jump_count, base_pc + l_idx * 4u);
        if (j_tb < 0) continue;
        uint32_t f_idx = l_idx + 1u;
        while (f_idx < nw && is_nop(code[f_idx]) && !is_br_target[f_idx]) f_idx++;
        if (f_idx >= nw || has_reloc[f_idx] || is_br_target[f_idx] || !is_b(code[f_idx])) continue;
        int j_f = find_jump_at(jumps, *jump_count, base_pc + f_idx * 4u);
        if (j_f < 0 || jumps[j_f].kind != EM_JUMP_B) continue;
        uint32_t t_lbl = jumps[j_tb].label, f_lbl = jumps[j_f].label;
        if (t_lbl >= target_count || !targets[t_lbl].placed ||
            f_lbl >= target_count || !targets[f_lbl].placed)
            continue;
        if (targets[t_lbl].pc < base_pc || targets[f_lbl].pc < base_pc) continue;
        uint32_t t_idx = (targets[t_lbl].pc - base_pc) / 4u;
        uint32_t f_idx_tgt = (targets[f_lbl].pc - base_pc) / 4u;
        if (t_idx >= nw || f_idx_tgt >= nw || t_idx == l_idx || f_idx_tgt == l_idx) continue;
        int64_t dist = (int64_t)targets[t_lbl].pc - (int64_t)(base_pc + i * 4u);
        if (dist < -900000 || dist > 900000) continue;
        if (!reg_dead_from(code, base_pc, nw, t_idx, crd, is_br_target,
                           targets, target_count, jumps, *jump_count, dynamic_sp, 0) ||
            !reg_dead_from(code, base_pc, nw, f_idx_tgt, crd, is_br_target,
                           targets, target_count, jumps, *jump_count, dynamic_sp, 0))
            continue;
        uint32_t final_cond = (bits(wt, 24, 24) != 0) ? ccond : (ccond ^ 1u);
        code[i] = encode_bcond(final_cond);
        code[i + 1u] = 0x14000000u;
        code[l_idx] = NOP_WORD;
        code[f_idx] = NOP_WORD;
        jumps[j_tb].at = base_pc + i * 4u;
        jumps[j_tb].kind = EM_JUMP_BCOND;
        jumps[j_f].at = base_pc + (i + 1u) * 4u;
        jumps[j_f].kind = EM_JUMP_B;
        jumps[j_b].label = UINT32_MAX;
        uint32_t out = 0u;
        for (uint32_t j = 0; j < *jump_count; ++j) {
            if (jumps[j].label != UINT32_MAX) jumps[out++] = jumps[j];
        }
        *jump_count = out;
    }
    uint32_t pro_start_w = 0u, pro_len = 0u;
    if (!dynamic_sp && base_pc >= 4u && e->plan && e->plan->base == 29) {
        const uint32_t *all = (const uint32_t *)sec->data;
        uint32_t end_w = base_pc / 4u;
        uint32_t start_w = end_w;
        bool ok_pro = true;
        for (uint32_t back = 0; back < 32u && start_w > 0u; ++back) {
            uint32_t prev = start_w - 1u;
            uint32_t wp = all[prev];
            if ((wp & 0xff8003ffu) == 0xd10003ffu) break; /* sub sp, sp, #imm */
            bool is_pro_st = ((wp & 0x3fc00000u) == 0x39000000u ||
                              (wp & 0x7fc00000u) == 0x29000000u ||
                              ((wp & 0xffc003e0u) == 0x6d0003a0u) ||
                              ((wp & 0x3fc00000u) == 0x3d000000u &&
                               (bits(wp, 31, 30) == 2u || bits(wp, 31, 30) == 3u))) &&
                             (bits(wp, 9, 5) == 31u || bits(wp, 9, 5) == 29u);
            if (!is_pro_st && !is_nop(wp) && !is_mov_reg(wp, NULL, NULL, NULL)) {
                /* Incoming indirect arguments are copied in small pieces
                 * from the parameter pointer or from the caller frame. */
                InsnDesc d = describe_insn(wp, false);
                uint32_t rn = bits(wp, 9, 5);
                if (!d.mem_load || !d.gpr_write || d.barrier || d.fpr_write ||
                    (d.gpr_write & (UINT64_C(1) << 29)) ||
                    (rn != 9 && !(rn == 29 && d.mem_known && d.mem_off >= 0))) {
                    ok_pro = false;
                    break;
                }
            }
            for (size_t r = 0; r < sec->nrels; ++r) {
                if ((uint32_t)sec->rels[r].r_address == prev * 4u) { ok_pro = false; break; }
            }
            if (!ok_pro) break;
            start_w = prev;
        }
        if (ok_pro && start_w < end_w && start_w > 0u &&
            (all[start_w - 1u] & 0xff8003ffu) == 0xd10003ffu) {
            pro_start_w = start_w;
            pro_len = end_w - start_w;
        }
    }
    pass_gpr_stlf(code, nw, is_br_target, has_reloc, dynamic_sp, &frame, false,
                  pro_len ? ((const uint32_t *)sec->data + pro_start_w) : NULL, pro_len);
    pass_fold_const_imm(code, nw, is_br_target, has_reloc, dynamic_sp);
    /* Post-STLF overflow-check fold: `cset rA, vs; uxtb rB, rA; tbnz rB, #0, L` -> `b.vs L`
     * and `mov r9, rA; mov r11, rB; add rD, rA, rB; adds r9, r9, r11; b.vs L` -> `adds rD, rA, rB; b.vs L`. */
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i] || is_br_target[i]) continue;
        uint32_t rd1 = 0, rn1 = 0;
        if (!is_uxtb(code[i], &rd1, &rn1) || rd1 == rn1 || rd1 >= 31u || rn1 >= 31u) continue;
        for (uint32_t back = 1u; back <= 4u && i >= back; ++back) {
            uint32_t k = i - back;
            if (has_reloc[k] || is_br_target[k + 1u]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            uint32_t crd = 0, ccond = 0;
            if (is_cset(wk, &crd, &ccond) && crd == rn1 &&
                reg_dead_from(code, base_pc, nw, i + 1u, rn1, is_br_target,
                              targets, target_count, jumps, *jump_count, dynamic_sp, 0)) {
                bool clash = false;
                uint64_t d1m = UINT64_C(1) << rd1;
                for (uint32_t m = k + 1u; m < i; ++m) {
                    if (is_nop(code[m])) continue;
                    InsnDesc dm = describe_insn(code[m], dynamic_sp);
                    if ((dm.gpr_read | dm.gpr_write) & d1m) { clash = true; break; }
                }
                if (!clash) {
                    code[k] = (wk & 0x7fffffe0u) | rd1;
                    code[i] = NOP_WORD;
                }
                break;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || ((dk.gpr_read | dk.gpr_write) & ((UINT64_C(1) << rn1) | (UINT64_C(1) << rd1)))) break;
        }
    }
    for (uint32_t i = 0; i < nw; ++i) {
        if (has_reloc[i] || !is_tb(code[i])) continue;
        if (((bits(code[i], 31, 31) << 5) | bits(code[i], 23, 19)) != 0u) continue;
        int ji = find_jump_at(jumps, *jump_count, base_pc + i * 4u);
        if (ji < 0 || jumps[ji].label >= target_count || !targets[jumps[ji].label].placed) continue;
        uint32_t tpc = targets[jumps[ji].label].pc;
        if (tpc < base_pc) continue;
        uint32_t tidx = (tpc - base_pc) / 4u;
        if (tidx > nw) continue;
        uint32_t br_reg = bits(code[i], 4, 0);
        bool br_nz = bits(code[i], 24, 24) != 0;
        uint32_t search_reg = br_reg, orig_reg = br_reg, mov_idx = UINT32_MAX;
        uint64_t br_m = UINT64_C(1) << br_reg, search_m = br_m;
        bool br_reg_read = false;
        for (uint32_t back = 1u; back <= 6u && i >= back; ++back) {
            uint32_t k = i - back;
            if (is_br_target[k + 1u] || has_reloc[k]) break;
            uint32_t wk = code[k];
            if (is_nop(wk)) continue;
            if ((wk & 0xff8003ffu) == 0x910003ffu || (wk & 0xff8003ffu) == 0xd10003ffu)
                continue;
            uint32_t crd = 0, ccond = 0;
            if (is_cset(wk, &crd, &ccond) && crd == search_reg) {
                code[i] = encode_bcond(br_nz ? ccond : (ccond ^ 1u));
                jumps[ji].kind = EM_JUMP_BCOND;
                orig_reg = crd;
                if (mov_idx == UINT32_MAX) {
                    if (!br_reg_read &&
                        check_dead_on_branch_and_fall(code, base_pc, nw, is_br_target, targets, target_count,
                                                      jumps, *jump_count, dynamic_sp, i, tidx, br_reg))
                        code[k] = NOP_WORD;
                } else if (!br_reg_read &&
                           check_dead_on_branch_and_fall(code, base_pc, nw, is_br_target, targets, target_count,
                                                         jumps, *jump_count, dynamic_sp, i, tidx, br_reg)) {
                    bool orig_read = false;
                    uint64_t om = UINT64_C(1) << orig_reg;
                    for (uint32_t m = k + 1u; m < mov_idx; ++m) {
                        if (!is_nop(code[m]) && (describe_insn(code[m], dynamic_sp).gpr_read & om)) { orig_read = true; break; }
                    }
                    code[mov_idx] = NOP_WORD;
                    if (!orig_read &&
                        check_dead_on_branch_and_fall(code, base_pc, nw, is_br_target, targets, target_count,
                                                      jumps, *jump_count, dynamic_sp, i, tidx, orig_reg))
                        code[k] = NOP_WORD;
                }
                break;
            }
            bool m64 = false;
            uint32_t mrd = 0u, mrn = 0u;
            if (mov_idx == UINT32_MAX && is_mov_reg(wk, &m64, &mrd, &mrn) &&
                mrd == search_reg && mrn < 29u && mrn != search_reg) {
                mov_idx = k;
                search_reg = mrn;
                search_m = UINT64_C(1) << mrn;
                continue;
            }
            InsnDesc dk = describe_insn(wk, dynamic_sp);
            if (dk.barrier || dk.writes_nzcv || (dk.gpr_write & search_m)) break;
            if (dk.gpr_read & search_m) br_reg_read = true;
            if (mov_idx != UINT32_MAX && (dk.gpr_read & br_m)) br_reg_read = true;
        }
    }
    pass_fold_addsub_ovf(code, base_pc, nw, is_br_target, has_reloc,
                         targets, target_count, jumps, *jump_count, dynamic_sp);
    pass_dedup_cmp_branches(code, base_pc, nw, is_br_target, has_reloc,
                            targets, target_count, jumps, jump_count, dynamic_sp);
    pass_promote_local_slots(e, code, base_pc, nw, is_br_target, has_reloc,
                             targets, target_count, jumps, *jump_count, dynamic_sp, &frame);
    for (int dse_iter = 0; dse_iter < 3; ++dse_iter) {
        pass_dse_frame_slots(e, code, base_pc, nw, is_label, has_reloc,
                             targets, target_count, jumps, *jump_count, dynamic_sp, &frame, scratch);
        pass_dse_overwrite_local(e, code, base_pc, nw, is_label, has_reloc,
                                 targets, target_count, jumps, *jump_count, dynamic_sp, &frame);
        if (!pass_dead_scratch(e, sec, code, base_pc, nw, is_br_target, has_reloc,
                               targets, target_count, jumps, *jump_count, dynamic_sp, scratch))
            break;
    }
    pass_sink_single_slot_fp_load(e, code, base_pc, nw, is_br_target, has_reloc,
                                  targets, target_count, jumps, *jump_count, dynamic_sp, &frame, scratch);
    pass_fold_fneg_fmul(code, base_pc, nw, is_br_target, has_reloc,
                        targets, target_count, jumps, *jump_count, dynamic_sp, scratch);
    pass_fold_global_fp_zero_fcmp(code, base_pc, nw, has_reloc,
                                  targets, target_count, jumps, *jump_count, dynamic_sp, scratch);
    pass_fold_fcsel(code, base_pc, nw, is_br_target, has_reloc,
                    targets, target_count, jumps, jump_count, dynamic_sp);
    pass_fold_fccmp(code, base_pc, nw, is_br_target, has_reloc,
                    targets, target_count, jumps, jump_count, dynamic_sp, scratch);
    pass_canon_base_aliases(code, base_pc, nw, is_label, has_reloc,
                            targets, target_count, jumps, *jump_count, dynamic_sp);
    pass_fold_fmov_store(code, base_pc, nw, is_br_target, has_reloc,
                         targets, target_count, jumps, *jump_count, dynamic_sp);
    pass_pair_ldst_window(code, nw, is_label, has_reloc, dynamic_sp, 0);
    {
        bool sr_changed = false;
        if (!pass_strength_reduce_loop_madd(e, &sec, base_pc, &end_pc, is_br_target, has_reloc,
                                            targets, target_count, jumps, *jump_count,
                                            dynamic_sp, scratch, &sr_changed)) {
            g_dead_fn = NULL;
            g_dead_sec = NULL;
            return false;
        }
        if (sr_changed) {
            nw = (end_pc - base_pc) / 4u;
            code = (uint32_t *)(sec->data + base_pc);
            is_br_target = ONE_NEW_N(scratch, bool, nw + 1u);
            has_reloc = ONE_NEW_N(scratch, bool, nw + 1u);
            for (uint32_t i = 0; i < *jump_count; ++i) {
                uint32_t l = jumps[i].label;
                if (l >= target_count || !targets[l].placed) continue;
                if (targets[l].pc < base_pc || targets[l].pc > end_pc) continue;
                is_br_target[(targets[l].pc - base_pc) / 4u] = true;
            }
            for (size_t r = 0; r < sec->nrels; ++r) {
                uint32_t addr = (uint32_t)sec->rels[r].r_address;
                if (addr >= base_pc && addr < end_pc)
                    has_reloc[(addr - base_pc) / 4u] = true;
            }
        }
    }
    {
        bool hoisted = false;
        if (!pass_hoist_loop_consts(e, &sec, base_pc, &end_pc, is_br_target, has_reloc,
                                    targets, target_count, jumps, *jump_count,
                                    dynamic_sp, scratch, &hoisted)) {
            g_dead_fn = NULL;
            g_dead_sec = NULL;
            return false;
        }
        if (hoisted) {
            nw = (end_pc - base_pc) / 4u;
            is_br_target = ONE_NEW_N(scratch, bool, nw + 1u);
            has_reloc = ONE_NEW_N(scratch, bool, nw + 1u);
            for (uint32_t i = 0; i < *jump_count; ++i) {
                uint32_t l = jumps[i].label;
                if (l >= target_count || !targets[l].placed) continue;
                if (targets[l].pc < base_pc || targets[l].pc > end_pc) continue;
                is_br_target[(targets[l].pc - base_pc) / 4u] = true;
            }
            for (size_t r = 0; r < sec->nrels; ++r) {
                uint32_t addr = (uint32_t)sec->rels[r].r_address;
                if (addr >= base_pc && addr < end_pc)
                    has_reloc[(addr - base_pc) / 4u] = true;
            }
        }
        if (!pass_hoist_loop_movzk(e, &sec, base_pc, &end_pc, is_br_target, has_reloc,
                                   targets, target_count, jumps, *jump_count,
                                   dynamic_sp, scratch)) {
            g_dead_fn = NULL;
            g_dead_sec = NULL;
            return false;
        }
    }

    /* Hot/cold placement & loop-header alignment (updates targets, jumps, and relocations).
     * Re-run once if any `cond_br T; b F` was inverted to compact out the dead `nop` inside loops. */
    bool layout_inv = false;
    if (!pass_layout_hot_cold(e, sec, base_pc, end_pc, targets, target_count, jumps, jump_count, &layout_inv)) {
        g_dead_fn = NULL;
        g_dead_sec = NULL;
        return false;
    }
    sec = me_section(e->em->me, e->em->cg->secs.text);
    if (layout_inv && sec && sec->data) {
        end_pc = (uint32_t)sec->len;
        if (!pass_layout_hot_cold(e, sec, base_pc, end_pc, targets, target_count, jumps, jump_count, NULL)) {
            g_dead_fn = NULL;
            g_dead_sec = NULL;
            return false;
        }
        sec = me_section(e->em->me, e->em->cg->secs.text);
    }
    /* Post-layout STLF + const-imm fold across newly linearized fallthroughs. */
    if (sec && sec->data && sec->len > base_pc) {
        end_pc = (uint32_t)sec->len;
        nw = (end_pc - base_pc) / 4u;
        if (nw >= 2u && nw <= 16384u) {
            uint32_t *pcode = (uint32_t *)(sec->data + base_pc);
            bool *pbr = ONE_NEW_N(scratch, bool, nw + 1u);
            bool *prel = ONE_NEW_N(scratch, bool, nw + 1u);
            uint32_t *at = ONE_NEW_N(scratch, uint32_t, nw);
            bool inline_ok = mark_branch_targets(pcode, base_pc, nw, targets, target_count,
                                                 jumps, *jump_count, at, pbr, NULL, NULL);
            for (size_t r = 0; r < sec->nrels; ++r) {
                uint32_t addr = (uint32_t)sec->rels[r].r_address;
                if (addr >= base_pc && addr < end_pc) prel[(addr - base_pc) / 4u] = true;
            }
            if (inline_ok) {
                g_dead_sec = sec;
                pass_gpr_stlf(pcode, nw, pbr, prel, dynamic_sp, &frame, false,
                              pro_len ? ((const uint32_t *)sec->data + pro_start_w) : NULL, pro_len);
                pass_fold_const_imm(pcode, nw, pbr, prel, dynamic_sp);
                pass_fold_addsub_ovf(pcode, base_pc, nw, pbr, prel,
                                     targets, target_count, jumps, *jump_count, dynamic_sp);
                pass_fold_countdown(pcode, base_pc, nw, pbr, prel,
                                    targets, target_count, jumps, *jump_count, dynamic_sp);
                pass_fold_writeback_window(pcode, base_pc, nw, pbr, prel,
                                           targets, target_count, jumps, *jump_count, dynamic_sp);
                pass_fold_cmp3_bitmask(pcode, base_pc, nw, pbr, prel,
                                       targets, target_count, jumps, jump_count, dynamic_sp);
                if (!pass_hoist_loop_movzk(e, &sec, base_pc, &end_pc, pbr, prel,
                                           targets, target_count, jumps, *jump_count,
                                           dynamic_sp, scratch)) {
                    g_dead_fn = NULL;
                    g_dead_sec = NULL;
                    return false;
                }
                g_dead_sec = sec;
                nw = (end_pc - base_pc) / 4u;
                pcode = (uint32_t *)(sec->data + base_pc);
                /* Include the parameter prefix in the last liveness walk. No
                 * branch or relocation enters it. Frame saves use the frame
                 * pointer and remain outside the private stack homes. */
                pbr = ONE_NEW_N(scratch, bool, pro_len + nw + 1u) + pro_len;
                prel = ONE_NEW_N(scratch, bool, pro_len + nw + 1u) + pro_len;
                for (uint32_t i = 0; i < *jump_count; ++i) {
                    uint32_t l = jumps[i].label;
                    if (l >= target_count || !targets[l].placed) continue;
                    if (targets[l].pc < base_pc || targets[l].pc > end_pc) continue;
                    pbr[(targets[l].pc - base_pc) / 4u] = true;
                }
                for (size_t r = 0; r < sec->nrels; ++r) {
                    uint32_t addr = (uint32_t)sec->rels[r].r_address;
                    if (addr >= base_pc && addr < end_pc) prel[(addr - base_pc) / 4u] = true;
                }
                pass_post_layout_scalar_folds(e, pcode, base_pc, nw, pbr, prel,
                                              targets, target_count, jumps, *jump_count, dynamic_sp, &frame);
                pass_promote_loop_temps(e, pcode, base_pc, nw, pbr, prel,
                                        targets, target_count, jumps, *jump_count, dynamic_sp, &frame, pro_len);
                pass_dse_frame_slots(e, pcode - pro_len, base_pc - pro_len * 4u, nw + pro_len,
                                     pbr - pro_len, prel - pro_len, targets, target_count,
                                     jumps, *jump_count, dynamic_sp, &frame, scratch);
                pass_fold_addsub_ovf(pcode, base_pc, nw, pbr, prel,
                                     targets, target_count, jumps, *jump_count, dynamic_sp);
                pass_fold_fccmp(pcode, base_pc, nw, pbr, prel,
                                targets, target_count, jumps, jump_count, dynamic_sp, scratch);
                bool sr_changed = false;
                if (!pass_strength_reduce_loop_madd(e, &sec, base_pc, &end_pc, pbr, prel,
                                                    targets, target_count, jumps, *jump_count,
                                                    dynamic_sp, scratch, &sr_changed)) {
                    g_dead_fn = NULL;
                    g_dead_sec = NULL;
                    return false;
                }
                if (sr_changed) {
                    g_dead_sec = sec;
                    nw = (end_pc - base_pc) / 4u;
                    pcode = (uint32_t *)(sec->data + base_pc);
                    pbr = ONE_NEW_N(scratch, bool, pro_len + nw + 1u) + pro_len;
                    prel = ONE_NEW_N(scratch, bool, pro_len + nw + 1u) + pro_len;
                    for (uint32_t i = 0; i < *jump_count; ++i) {
                        uint32_t l = jumps[i].label;
                        if (l >= target_count || !targets[l].placed) continue;
                        if (targets[l].pc < base_pc || targets[l].pc > end_pc) continue;
                        pbr[(targets[l].pc - base_pc) / 4u] = true;
                    }
                    for (size_t r = 0; r < sec->nrels; ++r) {
                        uint32_t addr = (uint32_t)sec->rels[r].r_address;
                        if (addr >= base_pc && addr < end_pc) prel[(addr - base_pc) / 4u] = true;
                    }
                }
                pass_dedup_cmp_branches(pcode, base_pc, nw, pbr, prel,
                                        targets, target_count, jumps, jump_count, dynamic_sp);
                pass_canon_base_aliases(pcode, base_pc, nw, pbr, prel,
                                        targets, target_count, jumps, *jump_count, dynamic_sp);
                /* Diversify scratch register across back-to-back 64-bit frame copy pairs
                 * (`ldr xT, [sp/x29, #s]; str xT, [sp/x29, #d]`) so STLF forwards chained
                 * copies and pass_pair_ldst_window pairs adjacent loads/stores into ldp/stp. */
                for (uint32_t ci = 0; ci + 3u < nw;) {
                    if (prel[ci] || is_nop(pcode[ci])) { ci++; continue; }
                    uint32_t w0 = pcode[ci];
                    if ((w0 & 0xffc00000u) != 0xf9400000u) { ci++; continue; }
                    uint32_t rt = bits(w0, 4, 0), rn0 = bits(w0, 9, 5);
                    if (rt < 9u || rt > 17u || (rn0 != 31u && rn0 != 29u)) { ci++; continue; }
                    uint32_t p_ld[8], p_st[8], npairs = 0u;
                    uint32_t scan = ci;
                    while (scan + 1u < nw && npairs < 8u) {
                        if (scan > ci && pbr[scan]) break;
                        if (prel[scan]) break;
                        uint32_t wl = pcode[scan];
                        if (is_nop(wl)) { scan++; continue; }
                        if ((wl & 0xffc00000u) != 0xf9400000u || bits(wl, 4, 0) != rt) break;
                        uint32_t rnl = bits(wl, 9, 5);
                        if (rnl != 31u && rnl != 29u) break;
                        uint32_t s2 = scan + 1u;
                        while (s2 < nw && is_nop(pcode[s2])) s2++;
                        if (s2 >= nw || pbr[s2] || prel[s2]) break;
                        uint32_t ws = pcode[s2];
                        if ((ws & 0xffc00000u) != 0xf9000000u || bits(ws, 4, 0) != rt) break;
                        uint32_t rns = bits(ws, 9, 5);
                        if (rns != 31u && rns != 29u) break;
                        p_ld[npairs] = scan;
                        p_st[npairs] = s2;
                        npairs++;
                        scan = s2 + 1u;
                    }
                    if (npairs >= 2u) {
                        static const uint32_t cpool[] = {10u, 12u, 13u, 14u, 15u, 16u, 17u, 9u, 11u};
                        uint64_t used = UINT64_C(1) << rt;
                        for (uint32_t pk = 0; pk + 1u < npairs; ++pk) {
                            for (size_t q = 0; q < sizeof(cpool) / sizeof(cpool[0]); ++q) {
                                uint32_t cand = cpool[q];
                                if (used & (UINT64_C(1) << cand)) continue;
                                if (!reg_dead_from(pcode, base_pc, nw, scan, cand, pbr,
                                                   targets, target_count, jumps, *jump_count, dynamic_sp, 0))
                                    continue;
                                pcode[p_ld[pk]] = (pcode[p_ld[pk]] & ~0x1fu) | cand;
                                pcode[p_st[pk]] = (pcode[p_st[pk]] & ~0x1fu) | cand;
                                used |= UINT64_C(1) << cand;
                                break;
                            }
                        }
                        ci = scan;
                    } else {
                        ci++;
                    }
                }
                pass_gpr_stlf(pcode, nw, pbr, prel, dynamic_sp, &frame, true,
                              pro_len ? ((const uint32_t *)sec->data + pro_start_w) : NULL, pro_len);
                /* Split `ldrh wT, [sp, #off]; ubfx wH, wT, #8, #8; uxtb wT, wT` into
                 * `ldrb wH, [sp, #off+1]; ldrb wT, [sp, #off]` when nearby stores write
                 * those bytes with `strb` (avoids partial-STLF replay stalls and saves 1 ins). */
                if (!dynamic_sp) {
                    for (uint32_t sp_i = 0; sp_i + 2u < nw; ++sp_i) {
                        if (prel[sp_i] || prel[sp_i + 1u] || prel[sp_i + 2u] ||
                            pbr[sp_i + 1u] || pbr[sp_i + 2u])
                            continue;
                        uint32_t w0 = pcode[sp_i], w1 = pcode[sp_i + 1u], w2 = pcode[sp_i + 2u];
                        if ((w0 & 0xffc003e0u) != 0x794003e0u) continue;
                        uint32_t t = bits(w0, 4, 0);
                        int64_t off = (int64_t)bits(w0, 21, 10) * 2;
                        if (t >= 31u || off < 0 || off + 1 > 4095) continue;
                        if ((w1 & 0xffffffe0u) != (0x53083c00u | (t << 5))) continue;
                        uint32_t h = bits(w1, 4, 0);
                        if (h >= 31u || h == t) continue;
                        if (w2 != (0x53001c00u | (t << 5) | t) && w2 != (0x12001c00u | (t << 5) | t)) continue;
                        uint32_t lo = sp_i > 128u ? sp_i - 128u : 0u;
                        uint32_t hi = sp_i + 128u < nw ? sp_i + 128u : nw;
                        bool byte_st = false, half_st = false;
                        for (uint32_t q = lo; q < hi; ++q) {
                            uint32_t wq = pcode[q];
                            if ((wq & 0xffc003e0u) == 0x390003e0u) {
                                int64_t qoff = (int64_t)bits(wq, 21, 10);
                                if (qoff == off || qoff == off + 1) byte_st = true;
                            } else if ((wq & 0xffc003e0u) == 0x790003e0u) {
                                int64_t qoff = (int64_t)bits(wq, 21, 10) * 2;
                                if (qoff == off) half_st = true;
                            }
                        }
                        if (!byte_st || half_st) continue;
                        pcode[sp_i] = 0x394003e0u | ((uint32_t)(off + 1) << 10) | h;
                        pcode[sp_i + 1u] = 0x394003e0u | ((uint32_t)off << 10) | t;
                        pcode[sp_i + 2u] = NOP_WORD;
                    }
                }
                pass_copy_prop_dead_moves(pcode, base_pc, nw, pbr, prel,
                                          targets, target_count, jumps, *jump_count, dynamic_sp);
                bool any_lc_changed = false;
                for (int lc_it = 0; lc_it < 4; ++lc_it) {
                    bool lc_changed = false;
                    if (!pass_promote_loop_carried_slots(e, &sec, base_pc, &end_pc, pbr, prel,
                                                         targets, target_count, jumps, *jump_count,
                                                         dynamic_sp, &frame, pro_len, scratch, &lc_changed)) {
                        g_dead_fn = NULL;
                        g_dead_sec = NULL;
                        return false;
                    }
                    if (!lc_changed) break;
                    any_lc_changed = true;
                    g_dead_sec = sec;
                    nw = (end_pc - base_pc) / 4u;
                    pcode = (uint32_t *)(sec->data + base_pc);
                    pbr = ONE_NEW_N(scratch, bool, pro_len + nw + 1u) + pro_len;
                    prel = ONE_NEW_N(scratch, bool, pro_len + nw + 1u) + pro_len;
                    for (uint32_t i = 0; i < *jump_count; ++i) {
                        uint32_t l = jumps[i].label;
                        if (l >= target_count || !targets[l].placed) continue;
                        if (targets[l].pc < base_pc || targets[l].pc > end_pc) continue;
                        pbr[(targets[l].pc - base_pc) / 4u] = true;
                    }
                    for (size_t r = 0; r < sec->nrels; ++r) {
                        uint32_t addr = (uint32_t)sec->rels[r].r_address;
                        if (addr >= base_pc && addr < end_pc) prel[(addr - base_pc) / 4u] = true;
                    }
                }
                if (any_lc_changed) {
                    pass_copy_prop_dead_moves(pcode, base_pc, nw, pbr, prel,
                                              targets, target_count, jumps, *jump_count, dynamic_sp);
                    pass_gpr_stlf(pcode, nw, pbr, prel, dynamic_sp, &frame, true,
                                  pro_len ? ((const uint32_t *)sec->data + pro_start_w) : NULL, pro_len);
                    pass_fold_const_imm(pcode, nw, pbr, prel, dynamic_sp);
                    pass_peephole_combine(pcode, base_pc, nw, pbr, prel,
                                          targets, target_count, jumps, *jump_count, dynamic_sp);
                    pass_copy_prop_dead_moves(pcode, base_pc, nw, pbr, prel,
                                              targets, target_count, jumps, *jump_count, dynamic_sp);
                    (void)pass_dead_scratch(e, sec, pcode, base_pc, nw, pbr, prel,
                                            targets, target_count, jumps, *jump_count, dynamic_sp, scratch);
                    pass_promote_loop_temps(e, pcode, base_pc, nw, pbr, prel,
                                            targets, target_count, jumps, *jump_count, dynamic_sp, &frame, pro_len);
                    pass_dse_frame_slots(e, pcode - pro_len, base_pc - pro_len * 4u, nw + pro_len,
                                         pbr - pro_len, prel - pro_len, targets, target_count,
                                         jumps, *jump_count, dynamic_sp, &frame, scratch);
                    pass_copy_prop_dead_moves(pcode, base_pc, nw, pbr, prel,
                                              targets, target_count, jumps, *jump_count, dynamic_sp);
                    (void)pass_dead_scratch(e, sec, pcode, base_pc, nw, pbr, prel,
                                            targets, target_count, jumps, *jump_count, dynamic_sp, scratch);
                }
                /* Pair the remaining adjacent argument stores only after
                 * forwarding and dead-store elimination have seen each word. */
                if (pro_len > 1) pass_pair_ldst_window(pcode - pro_len, pro_len, pbr - pro_len,
                                                       prel - pro_len, dynamic_sp, 0);
                uint32_t bias = pro_len && base_pc / 4u >= pro_len + 3u
                    ? pair_frame_bias(e, pcode - pro_len - 3u, pcode, nw) : 0u;
                pass_pair_ldst_window(pcode, nw, pbr, prel, dynamic_sp, bias);
                pass_pair_ldst_rename_fp(pcode, nw, pbr, prel, dynamic_sp);
            }
        }
    }
    g_dead_fn = NULL;
    g_dead_sec = NULL;
    sec = me_section(e->em->me, e->em->cg->secs.text);
    if (sec && sec->data && sec->len > base_pc) {
        end_pc = (uint32_t)sec->len;
        if (!pass_compact_nops(e, sec, base_pc - pro_len * 4u, end_pc, &base_pc,
                               targets, target_count, jumps, *jump_count))
            return false;
        sec = me_section(e->em->me, e->em->cg->secs.text);
        if (sec && sec->data) {
            end_pc = (uint32_t)sec->len;
            pass_shrink_wrap_fast_exit(e, sec, base_pc, end_pc, targets, target_count, jumps, jump_count);
        }
    }
    return true;
}
