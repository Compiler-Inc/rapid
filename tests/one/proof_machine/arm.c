/*
 * arm.c: independent ARM64 instruction decoder and bit-vector semantics.
 *
 * Written directly from the Arm Architecture Reference Manual pseudocode for all
 * instruction families emitted by one/em_*.c. Shares zero code with one/em_*.c.
 * Unknown or invalid encodings are always hard errors, never silently skipped.
 */
#include "pm.h"

#include <string.h>

int pm_E = -1;

static PmStep arm_err(const char *fmt, ...) {
    PmStep s = {.kind = PM_S_ERROR};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s.why, sizeof s.why, fmt, ap);
    va_end(ap);
    return s;
}

bool pm_stack_offset(int t, int64_t *o) {
    if (t == pm_E) { *o = 0; return true; }
    if (t >= 0 && pm_T[t].op == PM_ADD && pm_T[t].a == pm_E && pm_isk(pm_T[t].b)) {
        *o = (int64_t)(uint64_t)pm_T[pm_T[t].b].k;
        return true;
    }
    return false;
}

int pm_arm_load(PmArmState *s, int64_t o, int bytes) {
    int r = -1;
    for (int i = 0; i < bytes; i++) {
        int *m = &s->mem[PM_BELOW + o + i];
        if (*m < 0) *m = pm_var(8, "m%lld", (long long)(o + i));
        r = r < 0 ? *m : pm_cat(*m, r);
    }
    return r;
}

void pm_arm_store(PmArmState *s, int64_t o, int bytes, int t) {
    for (int i = 0; i < bytes; i++) s->mem[PM_BELOW + o + i] = pm_cut(t, i * 8, 8);
}

static int cond_term(const PmArmState *s, uint32_t c) {
    int r;
    switch (c >> 1) {
    case 0: r = s->z; break;
    case 1: r = s->c; break;
    case 2: r = s->n; break;
    case 3: r = s->v; break;
    case 4: r = pm_and(s->c, pm_not(s->z)); break;
    case 5: r = pm_rel(PM_EQ, s->n, s->v); break;
    case 6: r = pm_and(pm_rel(PM_EQ, s->n, s->v), pm_not(s->z)); break;
    default: return pm_num(1, 1);
    }
    return (c & 1u) ? pm_not(r) : r;
}

static int add_carry_flags(int a, int b, int carry, bool flags, int *fn, int *fz, int *fc, int *fv) {
    int w = pm_T[a].w;
    int r = pm_bin(PM_ADD, pm_bin(PM_ADD, a, b), pm_zext(carry, w));
    if (flags) {
        int wide = pm_bin(PM_ADD, pm_bin(PM_ADD, pm_zext(a, w + 1), pm_zext(b, w + 1)), pm_zext(carry, w + 1));
        int exact = pm_bin(PM_ADD, pm_bin(PM_ADD, pm_sext(a, w + 1), pm_sext(b, w + 1)), pm_zext(carry, w + 1));
        *fn = pm_cut(r, w - 1, 1);
        *fz = pm_rel(PM_EQ, r, pm_num(0, w));
        *fc = pm_cut(wide, w, 1);
        *fv = pm_not(pm_rel(PM_EQ, exact, pm_sext(r, w + 1)));
    }
    return r;
}

static int add_carry(PmArmState *s, int a, int b, int carry, bool flags) {
    return add_carry_flags(a, b, carry, flags, &s->n, &s->z, &s->c, &s->v);
}

static int shifted(int t, uint32_t type, uint32_t by) {
    int w = pm_T[t].w;
    int n = pm_num(by, w);
    if (type == 3) {
        return by ? pm_or(pm_bin(PM_LSHR, t, n), pm_bin(PM_SHL, t, pm_num((pm_u128)(w - (int)by), w))) : t;
    }
    return pm_bin(type == 0 ? PM_SHL : type == 1 ? PM_LSHR : PM_ASHR, t, n);
}

static bool decode_bit_mask(uint32_t n, uint32_t imms, uint32_t immr, int w, uint64_t *out) {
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

static PmStep set_sp(PmArmState *s, int t, uint32_t word) {
    int64_t o = 0;
    if (!pm_stack_offset(t, &o)) return arm_err("%08x: sp is not entry sp + constant", word);
    if (o & 15) return arm_err("%08x: sp is not 16-byte aligned", word);
    if (o < -(PM_BELOW - 256) || o > 0) return arm_err("%08x: sp %lld bytes from entry sp", word, (long long)o);
    for (int64_t i = s->low; i < o; i++) s->mem[PM_BELOW + i] = -1;
    s->sp = t;
    s->low = (int)o;
    return (PmStep){.kind = PM_S_NEXT};
}

static PmStep check_place(const PmArmState *s, int64_t o, int bytes, bool writes, uint32_t word) {
    if (o < s->low) return arm_err("%08x touches entry sp%+lld, below sp", word, (long long)o);
    if (o + bytes > PM_ABOVE) return arm_err("%08x touches memory above modelled frame", word);
    if (writes && o + bytes > 0) return arm_err("%08x writes into caller's frame", word);
    return (PmStep){.kind = PM_S_NEXT};
}

#define BITS(hi, lo) ((word >> (lo)) & ((1u << ((hi) - (lo) + 1)) - 1u))
#define READ(var, reg) \
    int var; \
    do { \
        uint32_t r_ = (reg); \
        var = r_ == 31 ? pm_num(0, 64) : s->x[r_]; \
        if (var < 0) return arm_err("%08x reads uninitialized x%u", word, r_); \
        if (!sf) var = pm_cut(var, 0, 32); \
    } while (0)
#define WRITE(reg, t) \
    do { \
        uint32_t r_ = (reg); \
        int t_ = (t); \
        if (r_ == 18) return arm_err("%08x writes reserved platform register x18", word); \
        if (r_ != 31) s->x[r_] = pm_zext(t_, 64); \
    } while (0)
#define FLAGS() \
    do { \
        if (s->n < 0) return arm_err("%08x reads unset NZCV flags", word); \
    } while (0)

PmStep pm_arm_step(PmArmState *s, uint32_t word) {
    const PmStep next = {.kind = PM_S_NEXT};
    uint32_t rd = BITS(4, 0), rn = BITS(9, 5), rm = BITS(20, 16), ra = BITS(14, 10);
    bool sf = (word >> 31) != 0;
    int w = sf ? 64 : 32;

    /* Branches, calls, ret, brk, nop */
    if ((word & 0x7c000000u) == 0x14000000u) {
        int64_t d = (int64_t)((int32_t)(word << 6) >> 6) * 4;
        return (PmStep){.kind = (word >> 31) ? PM_S_CALL : PM_S_JUMP, .delta = d, .cond = pm_num(1, 1)};
    }
    if ((word & 0xff000010u) == 0x54000000u) {
        FLAGS();
        int64_t d = (int64_t)((int32_t)(word << 8) >> 13) * 4;
        return (PmStep){.kind = PM_S_COND, .cond = cond_term(s, BITS(3, 0)), .delta = d};
    }
    if ((word & 0x7e000000u) == 0x34000000u) {
        READ(t, rd);
        int zero = pm_rel(PM_EQ, t, pm_num(0, w));
        int64_t d = (int64_t)((int32_t)(word << 8) >> 13) * 4;
        return (PmStep){.kind = PM_S_COND, .cond = BITS(24, 24) ? pm_not(zero) : zero, .delta = d};
    }
    if ((word & 0x7e000000u) == 0x36000000u) {
        int bit = (int)((BITS(31, 31) << 5) | BITS(23, 19));
        sf = true;
        READ(t, rd);
        int one = pm_cut(t, bit, 1);
        int64_t d = (int64_t)((int32_t)(word << 13) >> 18) * 4;
        return (PmStep){.kind = PM_S_COND, .cond = BITS(24, 24) ? one : pm_not(one), .delta = d};
    }
    if (word == 0xd65f03c0u) return (PmStep){.kind = PM_S_RET};
    if ((word & 0xfffffc1fu) == 0xd61f0000u) {
        if (rn == 31 || s->x[rn] < 0) return arm_err("%08x: br reads invalid/uninitialized x%u", word, rn);
        return (PmStep){.kind = PM_S_INDIR_JUMP, .cond = pm_num(1, 1), .reg = (int)rn};
    }
    if ((word & 0xffe0001fu) == 0xd4200000u) return (PmStep){.kind = PM_S_BRK};
    if (word == 0xd503201fu) return next;

    /* Add/sub immediate */
    if ((word & 0x1f800000u) == 0x11000000u) {
        bool sub = BITS(30, 30) != 0, set = BITS(29, 29) != 0;
        if (BITS(23, 23)) return arm_err("%08x is not a valid add/sub immediate", word);
        int imm = pm_num(BITS(22, 22) ? ((pm_u128)BITS(21, 10) << 12) : BITS(21, 10), w);
        int a = rn == 31 ? s->sp : s->x[rn];
        if (a < 0) return arm_err("%08x reads uninitialized x%u", word, rn);
        if (!sf) a = pm_cut(a, 0, 32);
        int r = set ? add_carry(s, a, sub ? pm_not(imm) : imm, pm_num(sub, 1), true)
                    : pm_bin(sub ? PM_SUB : PM_ADD, a, imm);
        if (!set && rd == 31) return sf ? set_sp(s, r, word) : arm_err("%08x: 32-bit sp write", word);
        WRITE(rd, r);
        return next;
    }

    /* Add/sub shifted or extended register */
    if ((word & 0x1f200000u) == 0x0b000000u || (word & 0x1fe00000u) == 0x0b200000u) {
        bool sub = BITS(30, 30) != 0, set = BITS(29, 29) != 0, ext = BITS(21, 21) != 0;
        int a, b;
        if (ext) {
            uint32_t option = BITS(15, 13), by = BITS(12, 10);
            a = rn == 31 ? s->sp : s->x[rn];
            if (a < 0) return arm_err("%08x reads uninitialized x%u", word, rn);
            if (BITS(23, 22) || by > 4) return arm_err("%08x is not a valid extended add/sub", word);
            if (!sf) a = pm_cut(a, 0, 32);
            const bool wide = sf;
            sf = true;
            READ(m, rm);
            sf = wide;
            int from = 8 << (option & 3u);
            if (from > w) from = w;
            m = pm_cut(m, 0, from);
            b = shifted((option & 4u) ? pm_sext(m, w) : pm_zext(m, w), 0, by);
        } else {
            if (BITS(23, 22) == 3 || (!sf && BITS(15, 15)))
                return arm_err("%08x is not a valid shifted add/sub", word);
            READ(n, rn);
            READ(m, rm);
            a = n;
            b = shifted(m, BITS(23, 22), BITS(15, 10));
        }
        int r = set ? add_carry(s, a, sub ? pm_not(b) : b, pm_num(sub, 1), true)
                    : pm_bin(sub ? PM_SUB : PM_ADD, a, b);
        if (ext && !set && rd == 31) return sf ? set_sp(s, r, word) : arm_err("%08x: 32-bit sp write", word);
        WRITE(rd, r);
        return next;
    }

    /* ADC, ADCS, SBC, SBCS */
    if ((word & 0x1fe0fc00u) == 0x1a000000u) {
        bool sub = BITS(30, 30) != 0, set = BITS(29, 29) != 0;
        FLAGS();
        READ(n, rn);
        READ(m, rm);
        int r = add_carry(s, n, sub ? pm_not(m) : m, s->c, set);
        WRITE(rd, r);
        return next;
    }

    /* Logical shifted register */
    if ((word & 0x1f000000u) == 0x0a000000u) {
        if (!sf && BITS(15, 15)) return arm_err("%08x is not a valid 32-bit logical op", word);
        READ(n, rn);
        READ(m, rm);
        m = shifted(m, BITS(23, 22), BITS(15, 10));
        if (BITS(21, 21)) m = pm_not(m);
        uint32_t what = BITS(30, 29);
        int r = pm_bin(what == 1 ? PM_OR : what == 2 ? PM_XOR : PM_AND, n, m);
        if (what == 3) {
            s->n = pm_cut(r, w - 1, 1);
            s->z = pm_rel(PM_EQ, r, pm_num(0, w));
            s->c = s->v = pm_num(0, 1);
        }
        WRITE(rd, r);
        return next;
    }

    /* Logical immediate */
    if ((word & 0x1f800000u) == 0x12000000u) {
        uint64_t mask = 0;
        if ((!sf && BITS(22, 22)) || !decode_bit_mask(BITS(22, 22), BITS(15, 10), BITS(21, 16), w, &mask))
            return arm_err("%08x is not a valid logical immediate", word);
        READ(n, rn);
        uint32_t what = BITS(30, 29);
        int r = pm_bin(what == 1 ? PM_OR : what == 2 ? PM_XOR : PM_AND, n, pm_num(mask, w));
        if (what == 3) {
            s->n = pm_cut(r, w - 1, 1);
            s->z = pm_rel(PM_EQ, r, pm_num(0, w));
            s->c = s->v = pm_num(0, 1);
        } else if (rd == 31) {
            return arm_err("%08x writes sp via logical immediate", word);
        }
        WRITE(rd, r);
        return next;
    }

    /* MOVN, MOVZ, MOVK */
    if ((word & 0x1f800000u) == 0x12800000u) {
        uint32_t what = BITS(30, 29), at = BITS(22, 21) * 16, imm = BITS(20, 5);
        if (what == 1 || (!sf && at > 16)) return arm_err("%08x is not a valid move-wide", word);
        if (what == 3) {
            READ(old, rd);
            int r = pm_num(imm, 16);
            if (at) r = pm_cat(r, pm_cut(old, 0, (int)at));
            if ((int)at + 16 < w) r = pm_cat(pm_cut(old, (int)at + 16, w - (int)at - 16), r);
            WRITE(rd, r);
        } else {
            WRITE(rd, pm_num(what ? ((pm_u128)imm << at) : ~((pm_u128)imm << at), w));
        }
        return next;
    }

    /* SBFM, BFM, UBFM */
    if ((word & 0x1f800000u) == 0x13000000u) {
        uint32_t what = BITS(30, 29);
        int r = (int)BITS(21, 16), e = (int)BITS(15, 10);
        if (what == 3 || BITS(22, 22) != (uint32_t)sf || r >= w || e >= w)
            return arm_err("%08x: invalid bitfield instruction", word);
        if (what == 1 && rn != 31 && s->x[rn] < 0) s->x[rn] = pm_var(64, "any x%u", rn);
        READ(n, rn);
        if (what == 1) {
            if (rd != 31 && s->x[rd] < 0) s->x[rd] = pm_var(64, "any x%u", rd);
            READ(old, rd);
            int lo = e >= r ? 0 : w - r;
            int len = e >= r ? e - r + 1 : e + 1;
            int v = pm_cut(n, e >= r ? r : 0, len);
            if (lo) v = pm_cat(v, pm_cut(old, 0, lo));
            if (lo + len < w) v = pm_cat(pm_cut(old, lo + len, w - lo - len), v);
            WRITE(rd, v);
            return next;
        }
        int t = e >= r ? pm_cut(n, r, e - r + 1) : pm_cat(pm_cut(n, 0, e + 1), pm_num(0, w - r));
        WRITE(rd, what ? pm_zext(t, w) : pm_sext(t, w));
        return next;
    }

    /* EXTR */
    if ((word & 0x7fa00000u) == 0x13800000u) {
        int by = (int)BITS(15, 10);
        if (BITS(22, 22) != (uint32_t)sf || by >= w) return arm_err("%08x is not a valid EXTR", word);
        READ(n, rn);
        READ(m, rm);
        WRITE(rd, by ? pm_cat(pm_cut(n, 0, by), pm_cut(m, by, w - by)) : m);
        return next;
    }

    /* SMADDL, UMADDL, SMSUBL, UMSUBL */
    if ((word & 0xff600000u) == 0x9b200000u) {
        bool u = BITS(23, 23) != 0;
        READ(n, rn); READ(m, rm); READ(a, ra);
        n = pm_cut(n, 0, 32);
        m = pm_cut(m, 0, 32);
        WRITE(rd, pm_bin(BITS(15, 15) ? PM_SUB : PM_ADD, a,
                         pm_bin(PM_MUL, u ? pm_zext(n, 64) : pm_sext(n, 64),
                                        u ? pm_zext(m, 64) : pm_sext(m, 64))));
        return next;
    }

    /* MADD, MSUB */
    if ((word & 0x7fe00000u) == 0x1b000000u) {
        READ(n, rn); READ(m, rm); READ(a, ra);
        WRITE(rd, pm_bin(BITS(15, 15) ? PM_SUB : PM_ADD, a, pm_bin(PM_MUL, n, m)));
        return next;
    }

    /* SMULH, UMULH */
    if ((word & 0xff60fc00u) == 0x9b407c00u) {
        READ(n, rn); READ(m, rm);
        bool u = BITS(23, 23) != 0;
        WRITE(rd, pm_cut(pm_bin(PM_MUL, u ? pm_zext(n, 128) : pm_sext(n, 128),
                                        u ? pm_zext(m, 128) : pm_sext(m, 128)), 64, 64));
        return next;
    }

    /* SDIV, UDIV */
    if ((word & 0x7fe0f800u) == 0x1ac00800u) {
        READ(n, rn); READ(m, rm);
        WRITE(rd, pm_ite(pm_rel(PM_EQ, m, pm_num(0, w)), pm_num(0, w),
                         pm_bin(BITS(10, 10) ? PM_SDIV : PM_UDIV, n, m)));
        return next;
    }

    /* LSLV, LSRV, ASRV, RORV */
    if ((word & 0x7fe0f000u) == 0x1ac02000u) {
        READ(n, rn); READ(m, rm);
        uint32_t what = BITS(11, 10);
        if (what == 3) {
            int by = pm_and(m, pm_num((pm_u128)(w - 1), w));
            WRITE(rd, pm_or(pm_bin(PM_LSHR, n, by),
                            pm_bin(PM_SHL, n, pm_and(pm_bin(PM_SUB, pm_num(0, w), by), pm_num((pm_u128)(w - 1), w)))));
            return next;
        }
        WRITE(rd, pm_bin(what == 0 ? PM_SHL : what == 1 ? PM_LSHR : PM_ASHR, n, pm_and(m, pm_num((pm_u128)(w - 1), w))));
        return next;
    }

    /* CSEL, CSINC, CSINV, CSNEG */
    if ((word & 0x3fe00800u) == 0x1a800000u) {
        FLAGS();
        READ(n, rn); READ(m, rm);
        if (BITS(30, 30)) m = pm_not(m);
        if (BITS(10, 10)) m = pm_bin(PM_ADD, m, pm_num(1, w));
        WRITE(rd, pm_ite(cond_term(s, BITS(15, 12)), n, m));
        return next;
    }

    /* CCMN, CCMP */
    if ((word & 0x3fe00410u) == 0x3a400000u) {
        FLAGS();
        READ(n, rn);
        int m;
        if (BITS(11, 11)) m = pm_num(rm, w);
        else { READ(reg, rm); m = reg; }
        int holds = cond_term(s, BITS(15, 12));
        bool sub = BITS(30, 30) != 0;
        int pn = 0, pz = 0, pc = 0, pv = 0;
        (void)add_carry_flags(n, sub ? pm_not(m) : m, pm_num((pm_u128)sub, 1), true, &pn, &pz, &pc, &pv);
        s->n = pm_ite(holds, pn, pm_num(BITS(3, 3), 1));
        s->z = pm_ite(holds, pz, pm_num(BITS(2, 2), 1));
        s->c = pm_ite(holds, pc, pm_num(BITS(1, 1), 1));
        s->v = pm_ite(holds, pv, pm_num(BITS(0, 0), 1));
        return next;
    }

    /* RBIT, REV, REV16, CLZ */
    if ((word & 0x7ffff000u) == 0x5ac00000u || (word & 0x7ffff800u) == 0x5ac01000u) {
        uint32_t what = BITS(15, 10);
        READ(n, rn);
        int r = -1;
        if (what == 0) {
            for (int i = 0; i < w; i++) { int b = pm_cut(n, i, 1); r = r < 0 ? b : pm_cat(r, b); }
        } else if (what == (sf ? 3u : 2u)) {
            for (int i = 0; i < w; i += 8) { int b = pm_cut(n, i, 8); r = r < 0 ? b : pm_cat(r, b); }
        } else if (what == 1 && !sf) {
            for (int i = 0; i < 4; i++) { int b = pm_cut(n, (i ^ 1) * 8, 8); r = r < 0 ? b : pm_cat(b, r); }
        } else if (what == 4) {
            r = pm_num((pm_u128)w, w);
            for (int i = 0; i < w; i++) r = pm_ite(pm_cut(n, i, 1), pm_num((pm_u128)(w - 1 - i), w), r);
        } else {
            return arm_err("%08x: unmodelled 1-source data op", word);
        }
        WRITE(rd, r);
        return next;
    }

    /* FMOV, UMOV, CNT 8B, ADDV 8B, UADDLV 8B */
    if ((word & 0xfffffc00u) == 0x9e670000u) { sf = true; READ(n, rn); s->d[rd] = n; return next; }
    if ((word & 0xfffffc00u) == 0x1e270000u) { sf = false; READ(n, rn); s->d[rd] = pm_zext(n, 64); return next; }
    if ((word & 0xffe0fc00u) == 0x0e003c00u && (BITS(16, 16) + BITS(17, 17) + BITS(18, 18))) {
        int size = BITS(16, 16) ? 8 : BITS(17, 17) ? 16 : 32;
        int lane = (int)BITS(20, 16) / (size / 4);
        if (s->d[rn] < 0 || (lane + 1) * size > 64)
            return arm_err("%08x reads unmodelled lane of v%u", word, rn);
        WRITE(rd, pm_cut(s->d[rn], lane * size, size));
        return next;
    }
    if ((word & 0xfffffc00u) == 0x9e660000u) {
        if (s->d[rn] < 0) return arm_err("%08x reads uninitialized d%u", word, rn);
        WRITE(rd, s->d[rn]);
        return next;
    }
    if ((word & 0xfffffc00u) == 0x1e260000u) {
        if (s->d[rn] < 0) return arm_err("%08x reads uninitialized d%u", word, rn);
        WRITE(rd, pm_cut(s->d[rn], 0, 32));
        return next;
    }
    if ((word & 0xfffffc00u) == 0x0e205800u || (word & 0xfffffc00u) == 0x0e31b800u ||
        (word & 0xfffffc00u) == 0x2e303800u) {
        const int wide = (word & 0xfffffc00u) == 0x2e303800u ? 16 : 8;
        bool count = (word & 0xfffffc00u) == 0x0e205800u;
        if (s->d[rn] < 0) return arm_err("%08x reads uninitialized d%u", word, rn);
        int r = -1, sum = pm_num(0, wide);
        for (int lane = 0; lane < 8; lane++) {
            int b = pm_cut(s->d[rn], lane * 8, 8);
            if (count) {
                int n = pm_num(0, 8);
                for (int i = 0; i < 8; i++) n = pm_bin(PM_ADD, n, pm_zext(pm_cut(b, i, 1), 8));
                r = r < 0 ? n : pm_cat(n, r);
            } else {
                sum = pm_bin(PM_ADD, sum, pm_zext(b, wide));
            }
        }
        s->d[rd] = count ? r : pm_zext(sum, 64);
        return next;
    }

    /* LDR, STR: unsigned offset, unscaled, register offset (scaled or unscaled) */
    bool fp_scalar = (word & 0xbf800000u) == 0xbd000000u;
    if (fp_scalar || (word & 0x3f000000u) == 0x39000000u || (word & 0x3f200c00u) == 0x38000000u ||
        (word & 0x3f20ec00u) == 0x38206800u) {
        int size = 1 << BITS(31, 30);
        uint32_t opc = BITS(23, 22);
        if (opc > 1 && size == 8) return arm_err("%08x: prefetch not modelled", word);
        if (opc == 3 && size == 4) return arm_err("%08x is not a valid load/store", word);
        sf = true;
        int base = rn == 31 ? s->sp : s->x[rn];
        int64_t o = 0;
        if (base < 0) return arm_err("%08x reads uninitialized base x%u", word, rn);
        if (BITS(24, 24)) base = pm_bin(PM_ADD, base, pm_num((pm_u128)BITS(21, 10) * (pm_u128)size, 64));
        else if (!BITS(21, 21)) base = pm_bin(PM_ADD, base, pm_num((pm_u128)(pm_s128)((int32_t)(word << 11) >> 23), 64));
        else {
            READ(m, rm);
            if (BITS(12, 12)) m = pm_bin(PM_SHL, m, pm_num(BITS(31, 30), 64));
            base = pm_bin(PM_ADD, base, m);
        }
        if (!pm_stack_offset(base, &o)) return arm_err("%08x: address outside frame", word);
        PmStep p = check_place(s, o, size, !opc, word);
        if (p.kind) return p;
        if (fp_scalar) {
            if (opc) s->d[rd] = pm_zext(pm_arm_load(s, o, size), 64);
            else if (s->d[rd] < 0) return arm_err("%08x reads uninitialized d%u", word, rd);
            else pm_arm_store(s, o, size, s->d[rd]);
        } else if (opc > 1) {
            int t = pm_arm_load(s, o, size);
            WRITE(rd, opc == 2 ? pm_sext(t, 64) : pm_sext(t, 32));
        } else if (opc) {
            WRITE(rd, pm_arm_load(s, o, size));
        } else {
            READ(t, rd);
            pm_arm_store(s, o, size, t);
        }
        return next;
    }

    /* LDR, STR pre/post-indexed on sp */
    if ((word & 0x3f200400u) == 0x38000400u) {
        int size = 1 << BITS(31, 30);
        uint32_t opc = BITS(23, 22);
        bool before = BITS(11, 11) != 0;
        if (opc > 1 || rn != 31) return arm_err("%08x: writeback form not modelled", word);
        sf = true;
        int moved = pm_bin(PM_ADD, s->sp, pm_num((pm_u128)(pm_s128)((int32_t)(word << 11) >> 23), 64));
        int at = before ? moved : s->sp, t = -1;
        int64_t o = 0;
        if (!pm_stack_offset(at, &o)) return arm_err("%08x: address outside frame", word);
        if (!opc) { READ(from, rd); t = from; }
        if (before) { PmStep p = set_sp(s, moved, word); if (p.kind) return p; }
        PmStep p = check_place(s, o, size, !opc, word);
        if (p.kind) return p;
        if (opc) WRITE(rd, pm_arm_load(s, o, size));
        else pm_arm_store(s, o, size, t);
        return before ? next : set_sp(s, moved, word);
    }

    /* LDP, STP, including fixed-offset pairs of preserved FP words. */
    bool fp_pair = (word & 0xff800000u) == 0x6d000000u;
    if (fp_pair || (word & 0x7e000000u) == 0x28000000u) {
        uint32_t mode = BITS(24, 23), second = ra;
        bool loads = BITS(22, 22) != 0;
        if (!mode) return arm_err("%08x: ldnp/stnp not modelled", word);
        const int size = (fp_pair || sf) ? 8 : 4;
        sf = true;
        int64_t imm = (int64_t)((int32_t)(word << 10) >> 25) * size, o = 0;
        int base = rn == 31 ? s->sp : s->x[rn];
        if (base < 0) return arm_err("%08x reads uninitialized base x%u", word, rn);
        int moved = pm_bin(PM_ADD, base, pm_num((pm_u128)(pm_s128)imm, 64));
        int at = mode == 1 ? base : moved;
        if (!pm_stack_offset(at, &o)) return arm_err("%08x: address outside frame", word);
        if (mode != 2 && rn != 31) return arm_err("%08x: writeback to x%u not modelled", word, rn);
        if (loads && rd == second) return arm_err("%08x loads one register twice", word);
        int a = -1, b = -1;
        if (!loads && fp_pair) {
            a = s->d[rd];
            b = s->d[second];
            if (a < 0 || b < 0) return arm_err("%08x reads an uninitialized FP pair", word);
        } else if (!loads) { READ(t, rd); READ(u, second); a = t; b = u; }
        if (mode == 3) { PmStep p = set_sp(s, moved, word); if (p.kind) return p; }
        PmStep p = check_place(s, o, 2 * size, !loads, word);
        if (p.kind) return p;
        if (loads) {
            a = pm_arm_load(s, o, size);
            b = pm_arm_load(s, o + size, size);
            if (fp_pair) {
                s->d[rd] = a;
                s->d[second] = b;
            } else {
                WRITE(rd, a);
                WRITE(second, b);
            }
        } else {
            pm_arm_store(s, o, size, a);
            pm_arm_store(s, o + size, size, b);
        }
        if (mode == 1) return set_sp(s, moved, word);
        return next;
    }

    return arm_err("%08x: unknown or unmodelled ARM64 instruction", word);
}
