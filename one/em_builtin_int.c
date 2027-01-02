/*
 * em_builtin_int.c: integers: arithmetic, comparison, overflow, conversion, literals, bits.
 *
 * Scalar operands use x9 (or x9, x10 for 128 bits) and x11 (x11, x12).
 * Vector operations without a packed form use the same code per lane.
 */
#include "em_builtin.h"
#include "em_peephole.h"
#include "em_regalloc.h"

/* ---- Constant immediate helpers (32- and 64-bit ARM64 encodings) ---- */

static uint64_t type_mask(BiType t) {
    return t.bits >= 64 ? ~UINT64_C(0) : ((UINT64_C(1) << t.bits) - 1u);
}

/* Tracks the most recently emitted single-word builtin instructions in the current
 * basic block so adjacent pairs/triples (shift+ALU, mul+add/sub, mvn+log, lsl+lsr+orr)
 * can fold directly in the text buffer without touching relocations or debug maps. */
typedef struct BiTailRec {
    const EmFn *e;
    const IrFunc *f;
    const IrBlock *blk;
    const IrInst *inst;
    uint32_t start_pc;
    uint32_t end_pc;
    uint32_t start_nrels;
    uint32_t word;
    bool single_use;
} BiTailRec;

enum { BI_TAIL_CAP = 4 };
static _Thread_local BiTailRec bi_tail_ring[BI_TAIL_CAP];
static _Thread_local uint32_t bi_tail_count = 0;

static void bi_tail_record(const Bi *b, uint32_t start_pc, uint32_t start_nrels, uint32_t word) {
    if (!b || !b->e || b->e->frame != EM_SYNC || b->e->em->debug || b->e->em->dbg) {
        bi_tail_count = 0;
        return;
    }
    MeSec *sec = me_section(b->me, b->text);
    if (!sec || sec->len != (size_t)start_pc + 4u || (uint32_t)sec->nrels != start_nrels) {
        bi_tail_count = 0;
        return;
    }
    bool single_use = (b->i->result_count == 1 && b->i->results[0]->uses == 1);
    BiTailRec rec = {
        .e = b->e,
        .f = b->e->f,
        .blk = b->i->block,
        .inst = b->i,
        .start_pc = start_pc,
        .end_pc = start_pc + 4u,
        .start_nrels = start_nrels,
        .word = word,
        .single_use = single_use,
    };
    if (bi_tail_count < BI_TAIL_CAP) {
        bi_tail_ring[bi_tail_count++] = rec;
    } else {
        for (uint32_t k = 1; k < BI_TAIL_CAP; k++) bi_tail_ring[k - 1] = bi_tail_ring[k];
        bi_tail_ring[BI_TAIL_CAP - 1] = rec;
    }
}

static bool is_zero_byte_bridge_op(IrOp op) {
    return op == IR_STRUCT_OP || op == IR_STRUCT_EXTRACT_OP ||
           op == IR_STRUCT_ELEMENT_ADDR_OP ||
           op == IR_TUPLE_OP || op == IR_TUPLE_EXTRACT_OP ||
           op == IR_DESTRUCTURE_TUPLE_OP ||
           op == IR_LOAD_OP || op == IR_LOAD_BORROW_OP ||
           op == IR_BEGIN_ACCESS_OP || op == IR_END_ACCESS_OP ||
           op == IR_BEGIN_BORROW_OP || op == IR_END_BORROW_OP ||
           op == IR_FIX_LIFETIME_OP || op == IR_END_LIFETIME_OP ||
           op == IR_UNCHECKED_OWNERSHIP_OP ||
           op == IR_INTEGER_LITERAL_OP || op == IR_DEBUG_VALUE_OP ||
           op == IR_COPY_VALUE_OP || op == IR_MOVE_VALUE_OP;
}

static bool inst_reachable_no_emit(const IrInst *from, const IrInst *to) {
    uint32_t steps = 0;
    for (const IrInst *p = to->prev; p && p->block == to->block && steps < 16u; p = p->prev, steps++) {
        if (p == from) return true;
        if (!is_zero_byte_bridge_op(p->op)) return false;
    }
    return false;
}

/* Returns true if `use_val` is `def_val` or passes through a single-use chain of
 * zero-byte wrapper ops (struct / struct_extract / copy_value / move_value / borrow). */
static bool value_is_wrapped(const IrValue *use_val, const IrValue *def_val, uint32_t depth) {
    if (!use_val || !def_val) return false;
    if (use_val == def_val) return true;
    if (depth >= 4u || !use_val->def || use_val->def->block != def_val->def->block)
        return false;
    IrOp op = use_val->def->op;
    if (op != IR_STRUCT_OP && op != IR_STRUCT_EXTRACT_OP &&
        op != IR_COPY_VALUE_OP && op != IR_MOVE_VALUE_OP &&
        op != IR_BEGIN_BORROW_OP && op != IR_UNCHECKED_OWNERSHIP_OP)
        return false;
    if (use_val->def->operand_count != 1u) return false;
    if (depth > 0u && use_val->uses != 1u) return false;
    return value_is_wrapped(use_val->def->operands[0], def_val, depth + 1u);
}

static uint32_t count_wrapped_uses(const IrInst *cur, const IrValue *def_val) {
    uint32_t hits = 0;
    for (uint32_t k = 0; k < cur->operand_count; k++)
        if (value_is_wrapped(cur->operands[k], def_val, 0u)) hits++;
    return hits;
}

static bool bi_tail_try_replace(const Bi *b, uint32_t cur_start_pc, uint32_t cur_nrels,
                                uint32_t cur_word, uint32_t *out_final_pc, uint32_t *out_final_word) {
    if (!b || !b->e || b->e->frame != EM_SYNC || b->e->em->debug || b->e->em->dbg)
        return false;
    MeSec *sec = me_section(b->me, b->text);
    if (!sec || sec->len != (size_t)cur_start_pc + 4u || (uint32_t)sec->nrels != cur_nrels)
        return false;
    if (bi_tail_count == 0u) return false;
    BiTailRec *p1 = &bi_tail_ring[bi_tail_count - 1u];
    if (p1->e != b->e || p1->f != b->e->f || p1->blk != b->i->block ||
        !inst_reachable_no_emit(p1->inst, b->i) || p1->end_pc != cur_start_pc ||
        p1->start_nrels != cur_nrels || !p1->single_use)
        return false;

    /* Try 2-word fold (also handles 2-word ROR after first shift+orr fold!). */
    const IrValue *vp = p1->inst->results[0];
    uint32_t hits = count_wrapped_uses(b->i, vp);
    uint32_t folded = 0;
    if (hits == 1u && em_peephole_fold_pair(p1->word, cur_word, true, false, &folded, NULL)) {
        memcpy(sec->data + p1->start_pc, &folded, 4u);
        sec->len = (size_t)p1->start_pc + 4u;
        uint32_t start_pc = p1->start_pc;
        bi_tail_count -= 1u;

        /* Check if the newly folded word itself folds with p0 (e.g. lsl + (orr lsr) -> ror!). */
        if (bi_tail_count >= 1u) {
            BiTailRec *p0 = &bi_tail_ring[bi_tail_count - 1u];
            if (p0->e == b->e && p0->f == b->e->f && p0->blk == b->i->block &&
                inst_reachable_no_emit(p0->inst, p1->inst) &&
                p0->end_pc == start_pc && p0->start_nrels == cur_nrels && p0->single_use &&
                count_wrapped_uses(b->i, p0->inst->results[0]) == 1u) {
                uint32_t folded2 = 0;
                if (em_peephole_fold_pair(p0->word, folded, true, false, &folded2, NULL)) {
                    memcpy(sec->data + p0->start_pc, &folded2, 4u);
                    sec->len = (size_t)p0->start_pc + 4u;
                    start_pc = p0->start_pc;
                    folded = folded2;
                    bi_tail_count -= 1u;
                }
            }
        }
        *out_final_pc = start_pc;
        *out_final_word = folded;
        return true;
    }

    /* Try 3-word ROR: lsl + lsr + orr -> extr rd, rn, rn, #ror */
    if (bi_tail_count >= 2u) {
        BiTailRec *p0 = &bi_tail_ring[bi_tail_count - 2u];
        if (p0->e == b->e && p0->f == b->e->f && p0->blk == b->i->block &&
            inst_reachable_no_emit(p0->inst, p1->inst) && p0->end_pc == p1->start_pc &&
            p0->start_nrels == cur_nrels && p0->single_use) {
            bool used0 = count_wrapped_uses(b->i, p0->inst->results[0]) == 1u;
            bool used1 = count_wrapped_uses(b->i, p1->inst->results[0]) == 1u;
            uint32_t ror_w = 0;
            if (used0 && used1 && em_peephole_fold_ror3(p0->word, p1->word, cur_word, true, &ror_w)) {
                memcpy(sec->data + p0->start_pc, &ror_w, 4u);
                sec->len = (size_t)p0->start_pc + 4u;
                bi_tail_count -= 2u;
                *out_final_pc = p0->start_pc;
                *out_final_word = ror_w;
                return true;
            }
        }
    }
    return false;
}

static void a_put_fold(const Bi *b, uint32_t word) {
    MeSec *sec = me_section(b->me, b->text);
    uint32_t start_pc = sec ? (uint32_t)sec->len : 0u;
    uint32_t start_nrels = sec ? (uint32_t)sec->nrels : 0u;
    a_put(b, word);
    uint32_t final_pc = start_pc, final_word = word;
    if (!bi_tail_try_replace(b, start_pc, start_nrels, word, &final_pc, &final_word)) {
        bi_tail_record(b, start_pc, start_nrels, word);
    } else {
        bi_tail_record(b, final_pc, start_nrels, final_word);
    }
}

static int bi_get_reg_any(const Bi *b, int fallback, const IrValue *v, BiType t, bool is_signed) {
    if (t.lanes == 1 && t.lane_size && t.lane_size <= 8 && !t.fp && !t.literal) {
        int rh = em_reg_of(b->e, v);
        if (rh && (!is_signed || t.bits == 64)) return rh;
    }
    bi_get(b, fallback, v, t, 0, is_signed);
    return fallback;
}

static int bi_set_reg_any(const Bi *b, int fallback, BiType t) {
    if (t.lanes == 1 && !t.fp && !t.literal &&
        (t.bits == 64 || t.bits == 32 || t.bits == 16 || t.bits == 8)) {
        int rh = em_reg_of(b->e, b->i->results[0]);
        if (rh) return rh;
    }
    return fallback;
}

static void bi_set_nomask(const Bi *b, int reg, BiType t) {
    int rh = (t.lanes == 1 && t.lane_size && t.lane_size <= 8 && !t.fp && !t.literal)
        ? em_reg_of(b->e, b->i->results[0]) : 0;
    if (rh) {
        if (rh != reg) a_mov(b, rh, reg);
        return;
    }
    em_store(b->e, reg, bi_at(b, b->i->results[0], 0), t.lane_size);
}

static void a_lsl_w(const Bi *b, bool is64, int d, int n, uint32_t by) {
    uint32_t width = is64 ? 64u : 32u;
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t nb = is64 ? (1u << 22) : 0u;
    a_put_fold(b, sf | 0x53000000u | nb | ((width - by) << 16) | ((width - 1u - by) << 10) | a_rd(d, n));
}

static void a_lsr_w(const Bi *b, bool is64, int d, int n, uint32_t by) {
    a_put_fold(b, em_a64_ubfx(is64, d, n, by, (is64 ? 64u : 32u) - by));
}

static void a_asr_w(const Bi *b, bool is64, int d, int n, uint32_t by) {
    a_put_fold(b, em_a64_sbfx(is64, d, n, by, (is64 ? 64u : 32u) - by));
}

/* A literal used as an operand is already a dominating SSA definition.
 * Its bits remain available when loop-invariant code has moved it out
 * of the block. Only suppress its home after checking every use. */
static bool parse_int_lit(const IrValue *v, BiType t, bool sign_extend, uint64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP || v->is_addr) return false;
    if (t.fp || t.literal || t.lanes != 1 || !t.bits || t.bits > 64) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    bool neg = s.ptr[0] == '-';
    uint32_t pos = (neg || s.ptr[0] == '+') ? 1u : 0u;
    if (pos == s.len) return false;
    uint64_t val = 0;
    for (uint32_t k = pos; k < s.len; k++) {
        unsigned d = (unsigned)(s.ptr[k] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    uint64_t mask = type_mask(t);
    if (neg) {
        if (val) {
            if (t.bits < 64 && val > (UINT64_C(1) << (t.bits - 1u))) return false;
            if (t.bits == 64 && val > (UINT64_C(1) << 63)) return false;
            val = 0u - val;
        }
    } else if (t.bits < 64 && (val & ~mask) != 0) {
        return false;
    }
    val &= mask;
    if (sign_extend && t.bits < 64) {
        uint64_t sign_bit = UINT64_C(1) << (t.bits - 1u);
        val = (val ^ sign_bit) - sign_bit;
    }
    *out = val;
    return true;
}

/* In unoptimized code block inputs stay materialized in their homes. */
static bool operand_lit(const Bi *b, const IrValue *v, BiType t, bool sign_extend, uint64_t *out) {
    if (!v || !v->def) return false;
    if (v->def->block != b->i->block && (!b->e->cx->options ||
        b->e->cx->options->optimize == ONE_LEVEL_NONE || b->e->cx->options->debug_variables))
        return false;
    return parse_int_lit(v, t, sign_extend, out);
}

/* ---- Constant division / remainder via multiplier & shift ---- */

typedef struct MagicU {
    uint64_t magic;
    uint32_t shift;
    bool is_add;
} MagicU;

/* Requires 1 < d <= 2^(W-1), d not a power of 2, W in {32, 64}. */
static MagicU compute_magic_u(uint64_t d, uint32_t W) {
    unsigned __int128 two_w = ((unsigned __int128)1) << W;
    unsigned __int128 two_wm1 = ((unsigned __int128)1) << (W - 1u);
    uint64_t max_u = (W == 64u) ? ~UINT64_C(0) : UINT32_MAX;
    uint64_t nc = max_u - (((max_u - d + 1u) & max_u) % d);
    uint32_t p = W - 1u;
    unsigned __int128 q1 = two_wm1 / nc;
    unsigned __int128 r1 = two_wm1 % nc;
    unsigned __int128 q2 = (two_wm1 - 1u) / d;
    unsigned __int128 r2 = (two_wm1 - 1u) % d;
    unsigned __int128 delta;
    do {
        p = p + 1u;
        q1 *= 2u;
        r1 *= 2u;
        if (r1 >= nc) { q1 += 1u; r1 -= nc; }
        q2 *= 2u;
        r2 *= 2u;
        r2 += 1u;
        if (r2 >= d) { q2 += 1u; r2 -= d; }
        delta = (unsigned __int128)d - 1u - r2;
    } while (p < 2u * W && (q1 < delta || (q1 == delta && r1 == 0u)));
    unsigned __int128 m = q2 + 1u;
    bool is_add = m >= two_w;
    if (is_add) m -= two_w;
    return (MagicU){ .magic = (uint64_t)m, .shift = p - W, .is_add = is_add };
}

typedef struct MagicS {
    int64_t magic; /* sign-extended W-bit multiplier */
    uint32_t shift;
} MagicS;

/* Requires |d_in| > 1, |d_in| not a power of 2, W in {32, 64}. */
static MagicS compute_magic_s(int64_t d_in, uint32_t W) {
    unsigned __int128 two_wm1 = ((unsigned __int128)1) << (W - 1u);
    uint64_t max_u = (W == 64u) ? ~UINT64_C(0) : UINT32_MAX;
    uint64_t d = (uint64_t)d_in & max_u;
    uint64_t ad = (d_in < 0) ? ((0u - d) & max_u) : d;
    uint64_t t = (uint64_t)two_wm1 + (d >> (W - 1u));
    uint64_t anc = t - 1u - (t % ad);
    uint32_t p = W - 1u;
    unsigned __int128 q1 = two_wm1 / anc;
    unsigned __int128 r1 = two_wm1 % anc;
    unsigned __int128 q2 = two_wm1 / ad;
    unsigned __int128 r2 = two_wm1 % ad;
    unsigned __int128 delta;
    do {
        p = p + 1u;
        q1 *= 2u;
        r1 *= 2u;
        if (r1 >= anc) { q1 += 1u; r1 -= anc; }
        q2 *= 2u;
        r2 *= 2u;
        if (r2 >= ad) { q2 += 1u; r2 -= ad; }
        delta = (unsigned __int128)ad - r2;
    } while (q1 < delta || (q1 == delta && r1 == 0u));
    uint64_t mag = ((uint64_t)q2 + 1u) & max_u;
    if (d_in < 0) mag = (0u - mag) & max_u;
    if (W == 32u) return (MagicS){ .magic = (int64_t)(int32_t)(uint32_t)mag, .shift = p - 32u };
    return (MagicS){ .magic = (int64_t)mag, .shift = p - 64u };
}

static bool is_divrem_barrier(IrOp op) {
    return op == IR_APPLY_OP || op == IR_TRY_APPLY_OP || op == IR_BEGIN_APPLY_OP ||
           op == IR_STORE_OP || op == IR_COPY_ADDR_OP || op == IR_DESTROY_ADDR_OP ||
           op == IR_BUILTIN_OP;
}

static bool is_safe_divrem_inter_op(const IrInst *p) {
    if (!is_divrem_barrier(p->op)) return true;
    if (p->op != IR_BUILTIN_OP) return false;
    return sv_starts_with_cstr(p->at.text, "add_") || sv_starts_with_cstr(p->at.text, "sub_") ||
           sv_starts_with_cstr(p->at.text, "mul_") || sv_starts_with_cstr(p->at.text, "and_") ||
           sv_starts_with_cstr(p->at.text, "or_") || sv_starts_with_cstr(p->at.text, "xor_") ||
           sv_starts_with_cstr(p->at.text, "shl_") || sv_starts_with_cstr(p->at.text, "lshr_") ||
           sv_starts_with_cstr(p->at.text, "ashr_") || sv_starts_with_cstr(p->at.text, "cmp_") ||
           sv_starts_with_cstr(p->at.text, "sdiv_") || sv_starts_with_cstr(p->at.text, "udiv_") ||
           sv_starts_with_cstr(p->at.text, "srem_") || sv_starts_with_cstr(p->at.text, "urem_");
}

static bool reg_unclobbered_between(const EmFn *e, const IrInst *from, const IrInst *to, int reg) {
    for (const IrInst *q = from->next; q && q != to; q = q->next) {
        if (q->block != to->block) return false;
        for (uint32_t k = 0; k < q->result_count; k++) {
            if (q->results[k] && em_reg_of(e, q->results[k]) == reg) return false;
        }
    }
    return true;
}

static int find_matching_div_imm_reg(const Bi *b, BiType t, bool is_signed, uint64_t imm) {
    const IrInst *cur = b->i;
    const IrValue *a = cur->operands[0], *d = cur->operands[1];
    const char *want = is_signed ? "sdiv_" : "udiv_";
    uint32_t scanned = 0;
    for (const IrInst *p = cur->prev; p && p->block == cur->block && scanned < 8u; p = p->prev, scanned++) {
        if (p->op == IR_BUILTIN_OP && sv_starts_with_cstr(p->at.text, want) &&
            p->operand_count == 2 && p->result_count == 1 &&
            p->operands[0] == a &&
            sv_eq(sv_make(p->at.text.ptr + 5, p->at.text.len - 5),
                  sv_make(cur->at.text.ptr + 5, cur->at.text.len - 5))) {
            uint64_t pimm = 0;
            bool d_match = (p->operands[1] == d) ||
                           (parse_int_lit(p->operands[1], t, false, &pimm) && pimm == imm);
            if (d_match) {
                int rq = em_reg_of(b->e, p->results[0]);
                if (rq && reg_unclobbered_between(b->e, p, cur, rq)) return rq;
            }
        }
        if (!is_safe_divrem_inter_op(p)) break;
    }
    return 0;
}

/* Emits unsigned rn / d -> rd (rd may equal rn; clobbers x13, x14). */
static void emit_magic_udiv(const Bi *b, bool is64, int rd, int rn, uint64_t d) {
    uint32_t W = is64 ? 64u : 32u;
    uint32_t sf = is64 ? (1u << 31) : 0u;
    if (d > (UINT64_C(1) << (W - 1u))) {
        em_const(b->e, 14, d);
        a_rrr(b, sf | 0x6B000000u, 31, rn, 14); /* cmp rn, x14/w14 */
        a_cset(b, rd, A_HS);
        return;
    }
    MagicU mu = compute_magic_u(d, W);
    em_const(b->e, 14, mu.magic);
    if (is64) {
        a_rrr(b, A_UMULH, 13, rn, 14);
        if (mu.is_add) {
            a_rrr(b, A_SUB, 14, rn, 13);
            a_lsr(b, 14, 14, 1u);
            a_rrr(b, A_ADD, 13, 13, 14);
            if (mu.shift > 1u) a_lsr(b, rd, 13, mu.shift - 1u);
            else if (rd != 13) a_mov(b, rd, 13);
        } else {
            if (mu.shift > 0u) a_lsr(b, rd, 13, mu.shift);
            else if (rd != 13) a_mov(b, rd, 13);
        }
    } else {
        a_put(b, em_a64_umaddl(13, rn, 14, 31)); /* umull x13, wn, w14 */
        if (mu.is_add) {
            a_lsr(b, 13, 13, 32u);
            a_put(b, em_a64_addsub_shifted(false, true, false, 14, rn, 13, EM_SH_LSL, 0u));
            a_lsr_w(b, false, 14, 14, 1u);
            a_put(b, em_a64_addsub_shifted(false, false, false, 13, 13, 14, EM_SH_LSL, 0u));
            if (mu.shift > 1u) a_lsr_w(b, false, rd, 13, mu.shift - 1u);
            else if (rd != 13) a_put(b, 0x2A0003E0u | (13u << 16) | (uint32_t)rd);
        } else {
            a_lsr(b, rd, 13, 32u + mu.shift);
        }
    }
}

/* Emits signed rn / d_signed -> rd (rd may equal rn; clobbers x13, x14). */
static void emit_magic_sdiv(const Bi *b, bool is64, int rd, int rn, int64_t d_signed) {
    uint32_t W = is64 ? 64u : 32u;
    MagicS ms = compute_magic_s(d_signed, W);
    em_const(b->e, 14, is64 ? (uint64_t)ms.magic : (uint64_t)(uint32_t)ms.magic);
    if (is64) {
        a_rrr(b, A_SMULH, 13, rn, 14);
        if (d_signed > 0 && ms.magic < 0)
            a_rrr(b, A_ADD, 13, 13, rn);
        else if (d_signed < 0 && ms.magic > 0)
            a_rrr(b, A_SUB, 13, 13, rn);
        if (ms.shift > 0u) a_asr(b, 13, 13, ms.shift);
        a_put(b, em_a64_addsub_shifted(true, false, false, rd, 13, 13, EM_SH_LSR, 63u));
    } else {
        a_put(b, em_a64_smaddl(13, rn, 14, 31)); /* smull x13, wn, w14 */
        a_asr(b, 13, 13, 32u);
        if (d_signed > 0 && ms.magic < 0)
            a_put(b, em_a64_addsub_shifted(false, false, false, 13, 13, rn, EM_SH_LSL, 0u));
        else if (d_signed < 0 && ms.magic > 0)
            a_put(b, em_a64_addsub_shifted(false, true, false, 13, 13, rn, EM_SH_LSL, 0u));
        if (ms.shift > 0u) a_asr_w(b, false, 13, 13, ms.shift);
        a_put(b, em_a64_addsub_shifted(false, false, false, rd, 13, 13, EM_SH_LSR, 31u));
    }
}

/* Emits signed rn / (+2^sh) -> rd (rd may equal rn; clobbers x13, x14). */
static void emit_sdiv_pow2_pos(const Bi *b, bool is64, int rd, int rn, uint32_t sh) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint64_t bias = (UINT64_C(1) << sh) - 1u;
    uint32_t enc = 0;
    if (em_a64_enc_addsub_imm(bias, &enc)) {
        a_put(b, (sf | 0x11000000u) | enc | a_rd(13, rn));
    } else {
        em_const(b->e, 14, bias);
        a_put(b, em_a64_addsub_shifted(is64, false, false, 13, rn, 14, EM_SH_LSL, 0u));
    }
    a_put(b, (sf | 0x71000000u) | a_rd(31, rn)); /* cmp rn, #0 */
    a_put(b, (sf | 0x1A800000u) | ((uint32_t)rn << 16) | (A_LT << 12) | a_rd(13, 13));
    a_put(b, em_a64_sbfx(is64, rd, 13, sh, (is64 ? 64u : 32u) - sh));
}

static bool enc_addsub_imm(uint64_t val, uint32_t *enc) {
    return em_a64_enc_addsub_imm(val, enc);
}

static bool enc_log_imm(bool is64, uint64_t val, uint32_t *enc) {
    return em_a64_enc_log_imm(is64, val, enc);
}

static uint32_t flip_cond(uint32_t cond) {
    switch (cond) {
    case A_LT: return A_GT;
    case A_LE: return A_GE;
    case A_GT: return A_LT;
    case A_GE: return A_LE;
    case A_LO: return A_HI;
    case A_LS: return A_HS;
    case A_HI: return A_LO;
    case A_HS: return A_LS;
    default: return cond;
    }
}

/* Emit immediate binary integer op if applicable; returns false to fall back to register path. */
typedef enum BinImmKind {
    BIN_IMM_NONE = 0,
    BIN_IMM_ADD, BIN_IMM_SUB,
    BIN_IMM_MUL, BIN_IMM_SDIV, BIN_IMM_UDIV, BIN_IMM_SREM, BIN_IMM_UREM,
    BIN_IMM_AND, BIN_IMM_OR, BIN_IMM_XOR,
    BIN_IMM_SHL, BIN_IMM_LSHR, BIN_IMM_ASHR,
} BinImmKind;

static bool is_pow2_u64(uint64_t v, uint32_t *shift_out) {
    if (!v || (v & (v - 1u)) != 0u) return false;
    *shift_out = (uint32_t)__builtin_ctzll(v);
    return true;
}

static bool try_binary_imm(const Bi *b, BiType t, BinImmKind kind, bool is_signed) {
    if (kind == BIN_IMM_NONE || t.lanes != 1 || t.bits > 64) return false;
    const IrValue *lhs = b->i->operands[0], *rhs = b->i->operands[1];
    uint64_t imm = 0;
    bool is_divrem = kind == BIN_IMM_SDIV || kind == BIN_IMM_UDIV ||
                     kind == BIN_IMM_SREM || kind == BIN_IMM_UREM;
    bool have = is_divrem ? parse_int_lit(rhs, t, false, &imm)
                          : operand_lit(b, rhs, t, false, &imm);
    bool commutative = kind == BIN_IMM_ADD || kind == BIN_IMM_MUL ||
                       kind == BIN_IMM_AND || kind == BIN_IMM_OR || kind == BIN_IMM_XOR;
    if (!have && commutative && operand_lit(b, lhs, t, false, &imm)) {
        lhs = b->i->operands[1];
        have = true;
    }
    if (!have) return false;
    uint64_t mask = type_mask(t);
    bool use32 = (t.bits == 32);
    bool is64 = !use32;
    uint32_t enc = 0;
    uint32_t sf = is64 ? (1u << 31) : 0u;

    switch (kind) {
    case BIN_IMM_ADD:
    case BIN_IMM_SUB: {
        bool is_add = kind == BIN_IMM_ADD;
        if (imm == 0) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        uint64_t neg = (mask - imm + 1u) & mask;
        if (enc_addsub_imm(imm, &enc)) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            uint32_t base = is_add ? (sf | 0x11000000u) : (sf | 0x51000000u);
            a_put_fold(b, base | enc | a_rd(rd, rn));
            if (t.bits == 64 || use32) bi_set_nomask(b, rd, t);
            else bi_set(b, rd, t, 0, 0);
            return true;
        }
        if (enc_addsub_imm(neg, &enc)) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            uint32_t base = is_add ? (sf | 0x51000000u) : (sf | 0x11000000u);
            a_put_fold(b, base | enc | a_rd(rd, rn));
            if (t.bits == 64 || use32) bi_set_nomask(b, rd, t);
            else bi_set(b, rd, t, 0, 0);
            return true;
        }
        return false;
    }
    case BIN_IMM_MUL: {
        if (imm == 0) {
            bi_set_nomask(b, 31, t);
            return true;
        }
        if (imm == 1) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        uint32_t sh = 0;
        if (imm == mask) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, em_a64_addsub_shifted(is64, true, false, rd, 31, rn, EM_SH_LSL, 0u));
            if (t.bits == 64 || use32) bi_set_nomask(b, rd, t);
            else bi_set(b, rd, t, 0, 0);
            return true;
        }
        if (is_pow2_u64(imm, &sh) && sh < t.bits) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_lsl_w(b, is64, rd, rn, sh);
            if (t.bits == 64 || use32) bi_set_nomask(b, rd, t);
            else bi_set(b, rd, t, 0, 0);
            return true;
        }
        if (imm > 1u && is_pow2_u64(imm - 1u, &sh) && sh < t.bits) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, em_a64_addsub_shifted(is64, false, false, rd, rn, rn, EM_SH_LSL, sh));
            if (t.bits == 64 || use32) bi_set_nomask(b, rd, t);
            else bi_set(b, rd, t, 0, 0);
            return true;
        }
        if (imm < mask && is_pow2_u64(imm + 1u, &sh) && sh >= 2u && sh < t.bits) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put(b, (sf | 0x53000000u | (is64 ? (1u << 22) : 0u)) |
                     (((is64 ? 64u : 32u) - sh) << 16) |
                     (((is64 ? 63u : 31u) - sh) << 10) | a_rd(13, rn));
            a_put(b, em_a64_addsub_shifted(is64, true, false, rd, 13, rn, EM_SH_LSL, 0u));
            if (t.bits == 64 || use32) bi_set_nomask(b, rd, t);
            else bi_set(b, rd, t, 0, 0);
            return true;
        }
        return false;
    }
    case BIN_IMM_UDIV: {
        uint32_t sh = 0;
        if (imm == 0u) return false;
        if (imm == 1u) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        if (is_pow2_u64(imm, &sh) && sh < t.bits) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_lsr_w(b, is64, rd, rn, sh);
            bi_set_nomask(b, rd, t);
            return true;
        }
        if (t.bits == 64 || t.bits == 32) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            emit_magic_udiv(b, is64, rd, rn, imm);
            bi_set_nomask(b, rd, t);
            return true;
        }
        return false;
    }
    case BIN_IMM_UREM: {
        uint32_t sh = 0;
        if (imm == 0u) return false;
        if (imm == 1u) {
            bi_set_nomask(b, 31, t);
            return true;
        }
        if (is_pow2_u64(imm, &sh) && sh < t.bits) {
            uint64_t rmask = imm - 1u;
            if (!enc_log_imm(is64, rmask, &enc)) return false;
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, (sf | 0x12000000u) | enc | a_rd(rd, rn));
            bi_set_nomask(b, rd, t);
            return true;
        }
        if (t.bits == 64 || t.bits == 32) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            int rq = find_matching_div_imm_reg(b, t, false, imm);
            if (rq) {
                em_const(b->e, 14, imm);
                a_put(b, em_a64_msub(is64, rd, rq, 14, rn));
            } else if (imm > (UINT64_C(1) << (t.bits - 1u))) {
                em_const(b->e, 14, imm);
                a_rrr(b, sf | 0x6B000000u, 13, rn, 14);
                a_put(b, (sf | 0x1A800000u) | ((uint32_t)rn << 16) | (A_HS << 12) | a_rd(rd, 13));
            } else {
                emit_magic_udiv(b, is64, 13, rn, imm);
                em_const(b->e, 14, imm);
                a_put(b, em_a64_msub(is64, rd, 13, 14, rn));
            }
            bi_set_nomask(b, rd, t);
            return true;
        }
        return false;
    }
    case BIN_IMM_SDIV: {
        if (imm == 0u) return false;
        if (imm == 1u) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        if (imm == mask) return false; /* Never fold signed divisor -1 (INT_MIN / -1 guard). */
        if (t.bits != 64 && t.bits != 32) return false;
        int64_t d_signed = is64 ? (int64_t)imm : (int64_t)(int32_t)(uint32_t)imm;
        uint64_t ad = (d_signed < 0) ? ((0u - imm) & mask) : imm;
        uint32_t sh = 0;
        int rn = bi_get_reg_any(b, 9, lhs, t, false);
        int rd = bi_set_reg_any(b, 9, t);
        if (is_pow2_u64(ad, &sh) && sh > 0u && sh < t.bits) {
            if (d_signed > 0) {
                emit_sdiv_pow2_pos(b, is64, rd, rn, sh);
            } else if (sh + 1u < t.bits) {
                emit_sdiv_pow2_pos(b, is64, 13, rn, sh);
                a_put(b, em_a64_addsub_shifted(is64, true, false, rd, 31, 13, EM_SH_LSL, 0u));
            } else {
                /* d == INT_MIN: n / INT_MIN is 1 iff n == INT_MIN else 0. */
                em_const(b->e, 14, imm);
                a_rrr(b, sf | 0x6B000000u, 31, rn, 14);
                a_cset(b, rd, A_EQ);
            }
            bi_set_nomask(b, rd, t);
            return true;
        }
        emit_magic_sdiv(b, is64, rd, rn, d_signed);
        bi_set_nomask(b, rd, t);
        return true;
    }
    case BIN_IMM_SREM: {
        if (imm == 0u) return false;
        if (imm == 1u) {
            bi_set_nomask(b, 31, t);
            return true;
        }
        if (imm == mask) return false; /* Never fold signed divisor -1 (INT_MIN / -1 guard). */
        if (t.bits != 64 && t.bits != 32) return false;
        int64_t d_signed = is64 ? (int64_t)imm : (int64_t)(int32_t)(uint32_t)imm;
        uint64_t ad = (d_signed < 0) ? ((0u - imm) & mask) : imm;
        uint32_t sh = 0;
        int rn = bi_get_reg_any(b, 9, lhs, t, false);
        int rd = bi_set_reg_any(b, 9, t);
        if (is_pow2_u64(ad, &sh) && sh > 0u && sh < t.bits) {
            /* Signed remainder by +/-2^k (truncated toward zero, NOT bare AND!):
             * t = (rn < 0) ? (rn + (2^k - 1)) : rn; rd = rn - (t & ~(2^k - 1)). */
            uint64_t bias = ad - 1u;
            uint64_t rmask = (~bias) & mask;
            if (em_a64_enc_addsub_imm(bias, &enc)) {
                a_put(b, (sf | 0x11000000u) | enc | a_rd(13, rn));
            } else {
                em_const(b->e, 14, bias);
                a_put(b, em_a64_addsub_shifted(is64, false, false, 13, rn, 14, EM_SH_LSL, 0u));
            }
            a_put(b, (sf | 0x71000000u) | a_rd(31, rn)); /* cmp rn, #0 */
            a_put(b, (sf | 0x1A800000u) | ((uint32_t)rn << 16) | (A_LT << 12) | a_rd(13, 13));
            if (enc_log_imm(is64, rmask, &enc)) {
                a_put(b, (sf | 0x12000000u) | enc | a_rd(13, 13));
            } else {
                a_asr_w(b, is64, 13, 13, sh);
                a_lsl_w(b, is64, 13, 13, sh);
            }
            a_put(b, em_a64_addsub_shifted(is64, true, false, rd, rn, 13, EM_SH_LSL, 0u));
            bi_set_nomask(b, rd, t);
            return true;
        }
        int rq = find_matching_div_imm_reg(b, t, true, imm);
        if (rq) {
            em_const(b->e, 14, is64 ? (uint64_t)d_signed : (uint64_t)(uint32_t)d_signed);
            a_put(b, em_a64_msub(is64, rd, rq, 14, rn));
        } else {
            emit_magic_sdiv(b, is64, 13, rn, d_signed);
            em_const(b->e, 14, is64 ? (uint64_t)d_signed : (uint64_t)(uint32_t)d_signed);
            a_put(b, em_a64_msub(is64, rd, 13, 14, rn));
        }
        bi_set_nomask(b, rd, t);
        return true;
    }
    case BIN_IMM_AND:
        if (imm == 0) {
            bi_set_nomask(b, 31, t);
            return true;
        }
        if (imm == mask) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        if (!enc_log_imm(is64, imm, &enc)) return false;
        {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, (sf | 0x12000000u) | enc | a_rd(rd, rn));
            bi_set_nomask(b, rd, t);
        }
        return true;
    case BIN_IMM_OR:
        if (imm == 0) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        if (imm == mask) {
            int rd = bi_set_reg_any(b, 9, t);
            em_const(b->e, rd, mask);
            bi_set_nomask(b, rd, t);
            return true;
        }
        if (!enc_log_imm(is64, imm, &enc)) return false;
        {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, (sf | 0x32000000u) | enc | a_rd(rd, rn));
            bi_set_nomask(b, rd, t);
        }
        return true;
    case BIN_IMM_XOR:
        if (imm == 0) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            bi_set_nomask(b, rn, t);
            return true;
        }
        if (imm == mask && (t.bits == 64 || use32)) {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, em_a64_orn(is64, rd, 31, rn));
            bi_set_nomask(b, rd, t);
            return true;
        }
        if (!enc_log_imm(is64, imm, &enc)) return false;
        {
            int rn = bi_get_reg_any(b, 9, lhs, t, false);
            int rd = bi_set_reg_any(b, 9, t);
            a_put_fold(b, (sf | 0x52000000u) | enc | a_rd(rd, rn));
            bi_set_nomask(b, rd, t);
        }
        return true;
    case BIN_IMM_SHL:
    case BIN_IMM_LSHR:
    case BIN_IMM_ASHR: {
        uint32_t shift = (uint32_t)(imm & 63u);
        if (use32 && shift >= 32u) return false;
        if (kind == BIN_IMM_ASHR && t.bits != 64 && t.bits != 32) {
            is64 = true;
            use32 = false;
        }
        int rn = bi_get_reg_any(b, 9, lhs, t, is_signed && !use32);
        int rd = shift ? bi_set_reg_any(b, 9, t) : rn;
        if (shift) {
            if (kind == BIN_IMM_SHL) a_lsl_w(b, is64, rd, rn, shift);
            else if (kind == BIN_IMM_LSHR) a_lsr_w(b, is64, rd, rn, shift);
            else a_asr_w(b, is64, rd, rn, shift);
        }
        if (kind == BIN_IMM_LSHR || use32 || t.bits == 64) bi_set_nomask(b, rd, t);
        else bi_set(b, rd, t, 0, 0);
        return true;
    }
    default:
        return false;
    }
}

/* ---- Two operands of one type, a result of the same type ---- */

typedef struct Binary {
    bool is_signed;                             /* how operands of fewer than 64 bits are extended */
    void (*narrow)(const Bi *b);                /* x9 = x9 op x11 */
    void (*wide)(const Bi *b);                  /* x9:x10 = x9:x10 op x11:x12; NULL: `function` */
    const char *function;                       /* of the C runtime: x0:x1 = f(x0:x1, x2:x3) */
    BinImmKind imm_kind;
    uint32_t fast_op;
    bool is_rem;
} Binary;

static void wide_by_function(const Bi *b, const char *function) {
    a_mov(b, 0, 9);
    a_mov(b, 1, 10);
    a_mov(b, 2, 11);
    a_mov(b, 3, 12);
    em_runtime(b->e, function);
    a_mov(b, 9, 0);
    a_mov(b, 10, 1);
}

static int find_matching_div_reg(const Bi *b, bool is_signed) {
    const IrInst *cur = b->i;
    const IrValue *a = cur->operands[0], *d = cur->operands[1];
    const char *want = is_signed ? "sdiv_" : "udiv_";
    uint32_t scanned = 0;
    for (const IrInst *p = cur->prev; p && p->block == cur->block && scanned < 8u; p = p->prev, scanned++) {
        if (p->op == IR_BUILTIN_OP && sv_starts_with_cstr(p->at.text, want) &&
            p->operand_count == 2 && p->result_count == 1 &&
            p->operands[0] == a && p->operands[1] == d &&
            sv_eq(sv_make(p->at.text.ptr + 5, p->at.text.len - 5),
                  sv_make(cur->at.text.ptr + 5, cur->at.text.len - 5))) {
            int rq = em_reg_of(b->e, p->results[0]);
            if (rq && reg_unclobbered_between(b->e, p, cur, rq)) return rq;
        }
        if (!is_safe_divrem_inter_op(p)) break;
    }
    return 0;
}

/* A reload for the addend can separate a product from the only use of
 * that product. Select the combined instruction before loading operands.
 * Keep immediate forms whose literal has no register or stack home. */
static bool try_madd(const Bi *b, BiType t) {
    EmFn *e = b->e;
    const IrInst *mul = b->i, *add = mul->next;
    if (e->frame != EM_SYNC || !e->labels || e->em->debug || e->em->dbg ||
        !e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE ||
        t.lanes != 1 || (t.bits != 64 && t.bits != 32) || !add ||
        add->op != IR_BUILTIN_OP || add->operand_count != 2 || add->result_count != 1 ||
        ir_find_builtin(add->at.text) != IR_BI_ADD || mul->results[0]->uses != 1)
        return false;
    const IrValue *product = mul->results[0];
    const IrValue *extra = add->operands[0] == product ? add->operands[1] :
                           add->operands[1] == product ? add->operands[0] : NULL;
    if (!extra || extra == product || extra->ty != product->ty || add->results[0]->ty != product->ty)
        return false;
    const IrValue *args[] = {mul->operands[0], mul->operands[1], extra};
    for (unsigned k = 0; k < 3; ++k) {
        const IrValue *v = args[k];
        if (v->def && v->def->op == IR_INTEGER_LITERAL_OP &&
            em_literal_all_inline_imm(e, v->def, v)) return false;
    }
    Bi sum = bi_open(e, add);
    int rn = bi_get_reg_any(b, 9, args[0], t, false);
    int rm = bi_get_reg_any(b, 11, args[1], t, false);
    int ra = bi_get_reg_any(b, 13, extra, t, false);
    int rd = bi_set_reg_any(&sum, 9, t);
    a_put(&sum, em_a64_madd(t.bits == 64, rd, rn, rm, ra));
    bi_set_nomask(&sum, rd, t);
    e->state->fused_through = add;
    return true;
}

static IrBuiltin builtin_user(const IrInst *i, unsigned operands) {
    return i && i->op == IR_BUILTIN_OP && i->operand_count == operands && i->result_count == 1 &&
           !i->results[0]->is_addr ? ir_find_builtin(i->at.text) : IR_BI_NONE;
}

static const IrValue *other_binary_input(const IrInst *i, const IrValue *v) {
    return i->operands[0] == v ? i->operands[1] : i->operands[1] == v ? i->operands[0] : NULL;
}

/* A local literal can be rematerialized immediately before its only user. */
static const IrInst *next_binary_user(const IrInst *i) {
    const IrInst *next = i->next;
    if (!next || next->op != IR_INTEGER_LITERAL_OP) return next;
    const IrInst *use = next->next;
    if (next->result_count != 1 || next->results[0]->uses != 1 || !use ||
        use->op != IR_BUILTIN_OP || use->operand_count != 2 ||
        (use->operands[0] != next->results[0] && use->operands[1] != next->results[0])) return NULL;
    return use;
}

/* Select the rotation before loading either shift. Complementary shifts
 * occupy disjoint bits, so wrapping add and exclusive or work as well. */
static bool emit_rotation(const Bi *b, BiType t, bool left, uint32_t by, const IrInst *next) {
    const IrInst *first = b->i;
    uint64_t opposite;
    if (!by || builtin_user(next, 2) != (left ? IR_BI_LSHR : IR_BI_SHL) ||
        next->operands[0] != first->operands[0] || next->operands[1]->ty != first->operands[1]->ty ||
        next->results[0]->ty != first->results[0]->ty || next->results[0]->uses != 1 ||
        !parse_int_lit(next->operands[1], t, false, &opposite) || opposite != t.bits - by) return false;
    const IrInst *merge = next->next;
    IrBuiltin op = builtin_user(merge, 2);
    if ((op != IR_BI_OR && op != IR_BI_XOR && op != IR_BI_ADD) ||
        other_binary_input(merge, first->results[0]) != next->results[0] ||
        merge->results[0]->ty != first->results[0]->ty) return false;

    /* A logical operation can rotate its second operand directly. Keep
     * immediate users independent of literal materialization. */
    const IrInst *use = merge->next;
    IrBuiltin kind = builtin_user(use, 2);
    const IrValue *rot = merge->results[0], *other = NULL;
    if (rot->uses == 1 && (kind == IR_BI_AND || kind == IR_BI_OR || kind == IR_BI_XOR)) {
        other = other_binary_input(use, rot);
        if (other && (other->ty != rot->ty || use->results[0]->ty != rot->ty ||
                      (other->def && other->def->op == IR_INTEGER_LITERAL_OP))) other = NULL;
    }

    const IrInst *last = other ? use : merge;
    Bi out = bi_open(b->e, last);
    unsigned amount = left ? t.bits - by : by;
    int rm = bi_get_reg_any(b, 9, first->operands[0], t, false);
    int rd = bi_set_reg_any(&out, 9, t);
    if (other) {
        int rn = bi_get_reg_any(b, 11, other, t, false);
        unsigned opc = kind == IR_BI_AND ? 0 : kind == IR_BI_OR ? 1 : 2;
        a_put(&out, em_a64_log_shifted(t.bits == 64, opc, false, rd, rn, rm, EM_SH_ROR, amount));
    } else {
        a_put(&out, em_a64_ror_imm(t.bits == 64, rd, rm, amount));
    }
    bi_set_nomask(&out, rd, t);
    b->e->state->fused_through = last;
    return true;
}

/* An indexed store consumes exactly the low bytes of the extended
 * bit. Fold only single-use address computations into that store. */
static const IrInst *bit_store(EmFn *e, const IrInst *ext, BiType r, EmMem *to, int *index) {
    const IrInst *offset = ext->next;
    if (ext->results[0]->uses != 1 || !offset || offset->result_count != 1 ||
        offset->results[0]->uses != 1 || offset->results[0]->ty != ty_builtin(e->cx, "Word")) return NULL;
    const IrInst *idx = offset->next;
    const Ty *ty = ext->results[0]->ty;
    if (!idx || idx->op != IR_INDEX_ADDR_OP || idx->operand_count != 2 ||
        idx->operands[1] != offset->results[0] || idx->operands[0]->ty != ty ||
        idx->result_count != 1 || idx->results[0]->ty != ty || idx->results[0]->uses != 1) return NULL;
    const IrInst *store = idx->next;
    if (!store || store->op != IR_STORE_OP || store->operand_count != 2 ||
        !(store->at.flags & IR_F_TRIVIAL) || store->operands[0] != ext->results[0] ||
        store->operands[1] != idx->results[0]) return NULL;
    if (offset->op != IR_INTEGER_LITERAL_OP) {
        if (builtin_user(offset, 1) != IR_BI_TRUNC_OR ||
            offset->operands[0]->ty != ty_builtin(e->cx, "Int64")) return NULL;
        /* A folded-away address has no register value to reuse. */
        const IrValue *base = idx->operands[0];
        int rb = em_reg_of(e, base), ix = em_reg_of(e, offset->operands[0]);
        if (!rb || !ix || em_addr_is_dead_after_fold(e, base)) return NULL;
        *index = ix;
        *to = (EmMem){(uint8_t)rb, 0};
        return store;
    }
    /* For a fixed lane, require the whole store to lie inside a
     * statically allocated slot before using a frame offset. */
    if (!e->plan || e->plan->dynamic_sp || e->plan->fast_tail) return NULL;
    const IrInst *addr = idx->operands[0]->def;
    if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP || addr->operand_count != 1) return NULL;
    const IrInst *ptr = addr->operands[0]->def;
    if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP || ptr->operand_count != 1) return NULL;
    const IrValue *slot = ptr->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
        e->homes[slot->id].kind != EM_HOME_FRAME_ADDR ||
        em_slot_reg_of(e, slot) || em_fp_slot_reg_of(e, slot)) return NULL;
    uint64_t lane;
    if (!parse_int_lit(offset->results[0], (BiType){.lanes = 1, .bits = 64}, false, &lane) ||
        lane >= e->homes[slot->id].size / r.lane_size) return NULL;
    *to = em_at(em_home(e, slot), (uint32_t)lane * r.lane_size);
    return store;
}

/* A comparison of an isolated bit with zero or one selects that bit
 * or its inverse. Sign extension of the inverse is simply bit - 1. */
static bool emit_bit_test(const Bi *b, BiType t, uint32_t by, const IrInst *mask) {
    const IrInst *cmp = next_binary_user(mask);
    const Ty *ty = b->i->results[0]->ty;
    uint64_t bit, test;
    if (mask->results[0]->ty != ty || mask->results[0]->uses != 1 ||
        !parse_int_lit(other_binary_input(mask, b->i->results[0]), t, false, &bit) || bit != 1 ||
        builtin_user(cmp, 2) != IR_BI_CMP || cmp->results[0]->uses != 1 ||
        cmp->results[0]->ty != ty_builtin(b->e->cx, "Int1") ||
        !parse_int_lit(other_binary_input(cmp, mask->results[0]), t, false, &test) || test > 1) return false;
    bool eq = sv_starts_with_cstr(cmp->at.text, "cmp_eq_");
    if (!eq && !sv_starts_with_cstr(cmp->at.text, "cmp_ne_")) return false;
    const IrInst *ext = cmp->next;
    IrBuiltin op = builtin_user(ext, 1);
    if ((op != IR_BI_SEXT && op != IR_BI_ZEXT) || ext->operands[0] != cmp->results[0]) return false;
    const Ty *dst = ext->results[0]->ty;
    BiType r;
    if (!dst || dst->kind != TY_BUILTIN || !bi_shape(dst->as.builtin, &r) ||
        r.lanes != 1 || r.fp || r.pointer || r.literal ||
        (r.bits != 8 && r.bits != 16 && r.bits != 32 && r.bits != 64)) return false;

    bool invert = eq == (test == 0), sign = op == IR_BI_SEXT;
    Bi out = bi_open(b->e, ext);
    int rn = bi_get_reg_any(b, 9, b->i->operands[0], t, false);
    EmMem to;
    int ix = 0;
    const IrInst *store = bit_store(b->e, ext, r, &to, &ix);
    int rd = store ? 9 : bi_set_reg_any(&out, 9, r);
    bool wide = by >= 32 || r.bits == 64;
    if (sign && !invert) a_put(&out, em_a64_sbfx(wide, rd, rn, by, 1));
    else {
        a_put(&out, em_a64_ubfx(wide, rd, rn, by, 1));
        if (invert) {
            uint32_t word = sign ? (r.bits == 64 ? 0xd1000400u : 0x51000400u) : 0x52000000u;
            a_put(&out, word | a_rd(rd, rd)); /* sub or eor #1 */
        }
    }
    if (store) {
        if (ix) a_put(&out, em_a64_str_scaled(__builtin_ctz(r.lane_size), false, rd, to.base, ix,
                                             r.lane_size > 1));
        else em_store(b->e, rd, to, r.lane_size);
        b->e->state->fused_through = store;
        return true;
    }
    if (sign && (r.bits < 32 || (r.bits == 32 && wide && !invert))) bi_set(&out, rd, r, 0, 0);
    else bi_set_nomask(&out, rd, r);
    b->e->state->fused_through = ext;
    return true;
}

static bool try_shift_group(const Bi *b, BiType t, BinImmKind kind) {
    EmFn *e = b->e;
    const IrInst *i = b->i;
    uint64_t by;
    if (e->frame != EM_SYNC || !e->labels || e->em->debug || e->em->dbg ||
        !e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE || t.pointer ||
        t.lanes != 1 || (t.bits != 32 && t.bits != 64) || !i->next || i->results[0]->uses != 1 ||
        (i->operands[0]->def && i->operands[0]->def->op == IR_INTEGER_LITERAL_OP) ||
        !parse_int_lit(i->operands[1], t, false, &by) || by >= t.bits) return false;
    const IrInst *next = next_binary_user(i);
    if (kind == BIN_IMM_LSHR && builtin_user(next, 2) == IR_BI_AND)
        return emit_bit_test(b, t, (uint32_t)by, next);
    return emit_rotation(b, t, kind == BIN_IMM_SHL, (uint32_t)by, next);
}

static bool binary(EmFn *e, const IrInst *i, const Binary *op) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, 2, &t) || !bi_result(&b, 0, &r)) return false;
    if (t.fp || t.literal || !bi_same(t, r)) return bi_wrong(&b);
    if (!t.lane_size) return bi_unsupported(&b);
    if (t.bits > 64) {
        if (t.bits != 128) return bi_unsupported(&b);
        bi_get_pair(&b, 9, 10, 0);
        bi_get_pair(&b, 11, 12, 1);
        if (op->wide) op->wide(&b);
        else wide_by_function(&b, op->function);
        bi_set_pair(&b, 9, 10);
        return bi_done(&b);
    }
    if ((op->imm_kind == BIN_IMM_SHL || op->imm_kind == BIN_IMM_LSHR) &&
        try_shift_group(&b, t, op->imm_kind)) return bi_done(&b);
    if (try_binary_imm(&b, t, op->imm_kind, op->is_signed)) return bi_done(&b);
    if (op->imm_kind == BIN_IMM_MUL && try_madd(&b, t)) return bi_done(&b);
    if (t.lanes == 1 && (em_reg_of(e, i->operands[0]) || em_reg_of(e, i->operands[1]) || em_reg_of(e, i->results[0])) &&
        (op->fast_op || op->is_rem)) {
        bool use32 = (t.bits == 32 || ((t.bits == 16 || t.bits == 8) && !op->is_signed)) &&
                     op->fast_op != A_LSLV && op->fast_op != A_LSRV && op->fast_op != A_ASRV;
        bool is64 = !use32;
        bool is_bitwise = (op->fast_op == A_AND || op->fast_op == A_ORR || op->fast_op == A_EOR);
        int rn = bi_get_reg_any(&b, 9, i->operands[0], t, op->is_signed && !use32);
        int rm = bi_get_reg_any(&b, 11, i->operands[1], t, op->is_signed && !use32);
        int rd = bi_set_reg_any(&b, 9, t);
        if (op->is_rem) {
            int rq = (t.bits == 64 || t.bits == 32) ? find_matching_div_reg(&b, op->is_signed) : 0;
            if (rq) {
                a_put(&b, em_a64_msub(is64, rd, rq, rm, rn));
            } else {
                uint32_t div_op = is64 ? op->fast_op : (op->fast_op & ~0x80000000u);
                a_rrr(&b, div_op, 13, rn, rm);
                a_put(&b, em_a64_msub(is64, rd, 13, rm, rn));
            }
        } else {
            uint32_t fop = is64 ? op->fast_op : (op->fast_op & ~0x80000000u);
            a_put_fold(&b, fop | ((uint32_t)rm << 16) | a_rd(rd, rn));
        }
        if (t.bits == 64 || (t.bits == 32 && use32) || is_bitwise) bi_set_nomask(&b, rd, t);
        else bi_set(&b, rd, t, 0, 0);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        bi_get(&b, 9, i->operands[0], t, lane, op->is_signed);
        bi_get(&b, 11, i->operands[1], t, lane, op->is_signed);
        op->narrow(&b);
        bi_set(&b, 9, t, lane, 0);
    }
    return bi_done(&b);
}

static void add_narrow(const Bi *b) { a_rrr(b, A_ADD, 9, 9, 11); }
static void sub_narrow(const Bi *b) { a_rrr(b, A_SUB, 9, 9, 11); }
static void mul_narrow(const Bi *b) { a_rrr(b, A_MUL, 9, 9, 11); }
static void sdiv_narrow(const Bi *b) { a_rrr(b, A_SDIV, 9, 9, 11); }
static void udiv_narrow(const Bi *b) { a_rrr(b, A_UDIV, 9, 9, 11); }
static void srem_narrow(const Bi *b) { a_rrr(b, A_SDIV, 13, 9, 11); a_madd(b, true, 9, 13, 11, 9); }
static void urem_narrow(const Bi *b) { a_rrr(b, A_UDIV, 13, 9, 11); a_madd(b, true, 9, 13, 11, 9); }
static void and_narrow(const Bi *b) { a_rrr(b, A_AND, 9, 9, 11); }
static void or_narrow(const Bi *b) { a_rrr(b, A_ORR, 9, 9, 11); }
static void xor_narrow(const Bi *b) { a_rrr(b, A_EOR, 9, 9, 11); }
static void shl_narrow(const Bi *b) { a_rrr(b, A_LSLV, 9, 9, 11); }
static void lshr_narrow(const Bi *b) { a_rrr(b, A_LSRV, 9, 9, 11); }
static void ashr_narrow(const Bi *b) { a_rrr(b, A_ASRV, 9, 9, 11); }

static void add_wide(const Bi *b) { a_rrr(b, A_ADDS, 9, 9, 11); a_rrr(b, A_ADC, 10, 10, 12); }
static void sub_wide(const Bi *b) { a_rrr(b, A_SUBS, 9, 9, 11); a_rrr(b, A_SBC, 10, 10, 12); }
static void mul_wide(const Bi *b) {
    a_rrr(b, A_UMULH, 13, 9, 11);
    a_madd(b, false, 13, 10, 11, 13);
    a_madd(b, false, 10, 9, 12, 13);
    a_rrr(b, A_MUL, 9, 9, 11);
}
static void and_wide(const Bi *b) { a_rrr(b, A_AND, 9, 9, 11); a_rrr(b, A_AND, 10, 10, 12); }
static void or_wide(const Bi *b) { a_rrr(b, A_ORR, 9, 9, 11); a_rrr(b, A_ORR, 10, 10, 12); }
static void xor_wide(const Bi *b) { a_rrr(b, A_EOR, 9, 9, 11); a_rrr(b, A_EOR, 10, 10, 12); }

/* The shift instructions take the amount modulo 64; bit 6 of it says that a whole half moves. The bits that cross from
 * one half to the other are shifted by 63 - n after one more place, so that n = 0 needs no case of its own. */
static void shl_wide(const Bi *b) {
    a_rrr(b, A_LSLV, 10, 10, 11);
    a_lsr(b, 13, 9, 1);
    a_rrr(b, A_ORN, 14, 31, 11);
    a_rrr(b, A_LSRV, 13, 13, 14);
    a_rrr(b, A_ORR, 10, 10, 13);
    a_rrr(b, A_LSLV, 9, 9, 11);
    a_put(b, 0xF27A0000u | a_rd(31, 11));        /* tst x11, #64 */
    a_csel(b, 10, 9, 10, A_NE);
    a_csel(b, 9, 31, 9, A_NE);
}
static void shift_right_wide(const Bi *b, bool is_signed) {
    a_rrr(b, A_LSRV, 9, 9, 11);
    a_put(b, 0xD37FF800u | a_rd(13, 10));        /* lsl x13, x10, #1 */
    a_rrr(b, A_ORN, 14, 31, 11);
    a_rrr(b, A_LSLV, 13, 13, 14);
    a_rrr(b, A_ORR, 9, 9, 13);
    if (is_signed) a_asr(b, 15, 10, 63);
    a_rrr(b, is_signed ? A_ASRV : A_LSRV, 10, 10, 11);
    a_put(b, 0xF27A0000u | a_rd(31, 11));
    a_csel(b, 9, 10, 9, A_NE);
    a_csel(b, 10, is_signed ? 15 : 31, 10, A_NE);
}
static void lshr_wide(const Bi *b) { shift_right_wide(b, false); }
static void ashr_wide(const Bi *b) { shift_right_wide(b, true); }

#define BINARY(ID, ...) \
    bool em_builtin_##ID(EmFn *e, const IrInst *i) { \
        static const Binary op = {__VA_ARGS__}; \
        return binary(e, i, &op); \
    }
BINARY(ADD, false, add_narrow, add_wide, NULL, BIN_IMM_ADD, A_ADD, false)
BINARY(SUB, false, sub_narrow, sub_wide, NULL, BIN_IMM_SUB, A_SUB, false)
BINARY(MUL, false, mul_narrow, mul_wide, NULL, BIN_IMM_MUL, A_MUL, false)
BINARY(SDIV, true, sdiv_narrow, NULL, "__divti3", BIN_IMM_SDIV, A_SDIV, false)
BINARY(UDIV, false, udiv_narrow, NULL, "__udivti3", BIN_IMM_UDIV, A_UDIV, false)
BINARY(SREM, true, srem_narrow, NULL, "__modti3", BIN_IMM_SREM, A_SDIV, true)
BINARY(UREM, false, urem_narrow, NULL, "__umodti3", BIN_IMM_UREM, A_UDIV, true)
static bool bi_slots_overlap(int64_t off_a, uint32_t sz_a, int64_t off_b, uint32_t sz_b) {
    return off_a < off_b + (int64_t)sz_b && off_b < off_a + (int64_t)sz_a;
}

static bool bi_is_same_block_no_clobber_call(const EmFn *e, const IrInst *it) {
    switch (it->op) {
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP: case IR_END_LIFETIME_OP:
    case IR_END_BORROW_OP: case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP:
    case IR_COPY_VALUE_OP: case IR_UNCHECKED_OWNERSHIP_OP: case IR_MARK_DEPENDENCE_OP:
    case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_POINTER_TO_ADDRESS_OP: case IR_INDEX_RAW_POINTER_OP: case IR_INDEX_ADDR_OP:
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP: case IR_LOAD_OP: case IR_STORE_OP:
        return true;
    case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
        return !(it->at.flags & IR_F_DYNAMIC);
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(it->at.text);
        return id != IR_BI_NONE && !(ir_builtins[id].flags & IR_BIF_CALL);
    }
    default:
        (void)e;
        return false;
    }
}

static bool bi_idx_unclobbered(const EmFn *e, const IrInst *after, const IrInst *before, const IrValue *leaf) {
    if (!leaf || !after || !before || after->block != before->block || leaf->id >= e->f->value_count)
        return false;
    const EmHome *lh = &e->homes[leaf->id];
    int lreg = em_reg_of(e, leaf);
    if (!lreg && (lh->kind != EM_HOME_SLOT || lh->size != 8)) return false;
    for (const IrInst *it = after; it; it = it->next) {
        if (it == before) return true;
        if (lreg) {
            if (!(lreg >= 19 && lreg <= 28) && !bi_is_same_block_no_clobber_call(e, it)) return false;
            if (it->op == IR_STORE_OP && it->operand_count >= 2 &&
                em_slot_reg_of(e, it->operands[1]) == lreg)
                return false;
            for (uint32_t j = 0; j < it->result_count; ++j)
                if (it->results[j] && em_reg_of(e, it->results[j]) == lreg)
                    return false;
        } else {
            if (it->op == IR_ALLOC_STACK_OP && it->result_count == 1 && it->results[0] &&
                e->homes[it->results[0]->id].kind != EM_HOME_FRAME_ADDR)
                return false;
            for (uint32_t j = 0; j < it->result_count; ++j) {
                const IrValue *r = it->results[j];
                if (!r || r->id >= e->f->value_count) continue;
                if (em_reg_of(e, r) || em_fp_reg_of(e, r)) continue;
                const EmHome *rh = &e->homes[r->id];
                if (rh->kind == EM_HOME_SLOT && bi_slots_overlap(lh->offset, lh->size, rh->offset, rh->size))
                    return false;
            }
        }
    }
    return false;
}

static bool bi_is_fwd_addr_op(IrOp op) {
    return op == IR_BEGIN_BORROW_OP || op == IR_MOVE_VALUE_OP ||
           op == IR_COPY_VALUE_OP || op == IR_UNCHECKED_OWNERSHIP_OP ||
           op == IR_MARK_DEPENDENCE_OP;
}

static bool bi_addr_uses_match_scaled_sz(const EmFn *e, const IrInst *shl_inst, const IrValue *idx,
                                        const IrValue *addr_v, const IrInst *def_inst,
                                        uint32_t want_sz, int depth) {
    if (!addr_v || !def_inst || !def_inst->block || depth > 6) return false;
    if (!addr_v->uses) return true;
    uint32_t found = 0;
    for (const IrInst *it = def_inst->next; it; it = it->next) {
        for (uint32_t k = 0; k < it->operand_count; ++k) {
            if (it->operands[k] != addr_v) continue;
            found++;
            if (it->op == IR_END_BORROW_OP || it->op == IR_END_LIFETIME_OP ||
                it->op == IR_FIX_LIFETIME_OP || it->op == IR_DEBUG_VALUE_OP)
                continue;
            if (it->op == IR_END_ACCESS_OP) {
                if (addr_v->def && addr_v->def->op == IR_BEGIN_ACCESS_OP && !(addr_v->def->at.flags & IR_F_DYNAMIC))
                    continue;
                return false;
            }
            if (it->op == IR_LOAD_OP && k == 0 && it->result_count == 1) {
                if (!(it->at.flags & IR_F_TRIVIAL) || e->homes[it->results[0]->id].size != want_sz)
                    return false;
                if (!bi_idx_unclobbered(e, shl_inst, it, idx)) return false;
                continue;
            }
            if (it->op == IR_STORE_OP && k == 1 && it->operand_count >= 2 && it->operands[0] != addr_v) {
                if (!(it->at.flags & IR_F_TRIVIAL) || e->homes[it->operands[0]->id].size != want_sz)
                    return false;
                if (!bi_idx_unclobbered(e, shl_inst, it, idx)) return false;
                continue;
            }
            if (it->op == IR_POINTER_TO_ADDRESS_OP && k == 0 && it->result_count == 1 &&
                e->homes[addr_v->id].size == 8 && e->homes[it->results[0]->id].size == 8) {
                if (!bi_addr_uses_match_scaled_sz(e, shl_inst, idx, it->results[0], it, want_sz, depth + 1))
                    return false;
                continue;
            }
            if ((bi_is_fwd_addr_op(it->op) ||
                 (it->op == IR_BEGIN_ACCESS_OP && !(it->at.flags & IR_F_DYNAMIC))) &&
                k == 0 && it->result_count == 1) {
                if (!bi_addr_uses_match_scaled_sz(e, shl_inst, idx, it->results[0], it, want_sz, depth + 1))
                    return false;
                continue;
            }
            return false;
        }
    }
    return found == addr_v->uses;
}

/* True if every use of shl_Int64(idx, #1/#2/#3) is folded into scaled
 * [base, idx, lsl #1/#2/#3] loads/stores in em_misc.c without reading res. */
static bool shl_is_dead_after_fold(EmFn *e, const IrInst *i) {
    if (!e || !e->plan || !e->f || !i || !i->block || i->op != IR_BUILTIN_OP) return false;
    if (e->frame != EM_SYNC || e->plan->dynamic_sp || e->plan->fast_tail) return false;
    if (e->em && e->em->dbg) return false;
    if (i->result_count != 1 || i->operand_count != 2) return false;
    const IrValue *res = i->results[0], *idx = i->operands[0], *amt = i->operands[1];
    if (!res || !idx || !amt || res->is_addr || idx->is_addr || amt->is_addr) return false;
    if (!res->uses || res->id >= e->f->value_count || idx->id >= e->f->value_count) return false;
    if (e->homes[res->id].size != 8 || e->homes[idx->id].size != 8) return false;
    if (!amt->def || amt->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView sv = amt->def->at.text;
    if (!sv.ptr || sv.len != 1 || sv.ptr[0] < '1' || sv.ptr[0] > '3') return false;
    uint32_t sh = (uint32_t)(sv.ptr[0] - '0');
    uint32_t want_sz = 1u << sh;

    int sh_r = em_reg_of(e, res);
    int idx_r = em_reg_of(e, idx);
    if (sh_r && idx_r && sh_r == idx_r) return false;
    if (sh_r == 0 && idx_r == 0 &&
        e->homes[res->id].kind == EM_HOME_SLOT &&
        e->homes[idx->id].kind == EM_HOME_SLOT &&
        bi_slots_overlap(e->homes[res->id].offset, e->homes[res->id].size,
                         e->homes[idx->id].offset, e->homes[idx->id].size))
        return false;

    uint32_t found = 0;
    for (const IrInst *it = i->next; it; it = it->next) {
        for (uint32_t k = 0; k < it->operand_count; ++k) {
            if (it->operands[k] != res) continue;
            found++;
            if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP ||
                it->op == IR_END_LIFETIME_OP || it->op == IR_END_BORROW_OP)
                continue;
            if (it->op == IR_INDEX_RAW_POINTER_OP && k == 1 && it->result_count == 1 &&
                it->operand_count == 2 && it->operands[0] != res &&
                e->homes[it->operands[0]->id].size == 8 &&
                em_addr_is_dead_after_fold(e, it->results[0]) &&
                bi_addr_uses_match_scaled_sz(e, i, idx, it->results[0], it, want_sz, 0))
                continue;
            return false;
        }
    }
    return found == res->uses;
}

BINARY(AND, false, and_narrow, and_wide, NULL, BIN_IMM_AND, A_AND, false)
BINARY(OR, false, or_narrow, or_wide, NULL, BIN_IMM_OR, A_ORR, false)
BINARY(XOR, false, xor_narrow, xor_wide, NULL, BIN_IMM_XOR, A_EOR, false)
bool em_builtin_SHL(EmFn *e, const IrInst *i) {
    if (shl_is_dead_after_fold(e, i)) return em_ok(e);
    static const Binary op = {false, shl_narrow, shl_wide, NULL, BIN_IMM_SHL, A_LSLV, false};
    return binary(e, i, &op);
}
BINARY(LSHR, false, lshr_narrow, lshr_wide, NULL, BIN_IMM_LSHR, A_LSRV, false)
BINARY(ASHR, true, ashr_narrow, ashr_wide, NULL, BIN_IMM_ASHR, A_ASRV, false)

/* ---- Overflow: (value, Int1). The third operand says whether the program wants a report; code does not depend on it ---- */

typedef enum Arith { ARITH_ADD, ARITH_SUB, ARITH_MUL } Arith;

/* Fewer than 64 bits: 64-bit registers hold the exact result, which has to come out of its own low bits again. */
static void overflow_small_regs(const Bi *b, Arith what, bool is_signed, uint32_t bits,
                                int rd, int rf, int rn, int rm) {
    a_rrr(b, what == ARITH_ADD ? A_ADD : what == ARITH_SUB ? A_SUB : A_MUL, rd, rn, rm);
    a_extend(b, is_signed, 13, rd, bits);
    a_cmp(b, 13, rd);
    a_cset(b, rf, A_NE);
}

static void overflow_w32_regs(const Bi *b, Arith what, bool is_signed,
                              int rd, int rf, int rn, int rm) {
    if (what == ARITH_MUL) {
        if (is_signed) {
            a_put(b, em_a64_smaddl(13, rn, rm, 31)); /* smull x13, wn, wm */
            a_ubfx(b, rd, 13, 0, 32u);
            a_sbfx(b, 14, 13, 0, 32u);
            a_cmp(b, 14, 13);
        } else {
            a_put(b, em_a64_umaddl(13, rn, rm, 31)); /* umull x13, wn, wm */
            a_ubfx(b, rd, 13, 0, 32u);
            a_lsr(b, 14, 13, 32u);
            a_cmp_imm(b, 14, 0u);
        }
        if (rf >= 0) a_cset(b, rf, A_NE);
        return;
    }
    a_rrr(b, what == ARITH_ADD ? 0x2B000000u : 0x6B000000u, rd, rn, rm);
    if (rf >= 0) a_cset(b, rf, is_signed ? A_VS : what == ARITH_ADD ? A_HS : A_LO);
}

static void overflow_word_regs(const Bi *b, Arith what, bool is_signed,
                               int rd, int rf, int rn, int rm) {
    if (what == ARITH_MUL) {
        /* Compute high half before writing rd so rd may alias rn or rm. */
        a_rrr(b, is_signed ? A_SMULH : A_UMULH, 13, rn, rm);
        a_rrr(b, A_MUL, rd, rn, rm);
        if (is_signed) a_cmp_asr63(b, 13, rd);
        else a_cmp_imm(b, 13, 0);
        if (rf >= 0) a_cset(b, rf, A_NE);
        return;
    }
    a_rrr(b, what == ARITH_ADD ? A_ADDS : A_SUBS, rd, rn, rm);
    if (rf >= 0) a_cset(b, rf, is_signed ? A_VS : what == ARITH_ADD ? A_HS : A_LO);
}

/* Unsigned 128 by 128. The high halves count only if at most one of them is set, and then their products add to the high
 * half of the result; anything beyond that is overflow. */
static void umul_overflow_wide(const Bi *b) {
    a_cmp_imm(b, 10, 0);
    a_ccmp(b, 12, 31, 4, A_NE);                 /* both high halves set? */
    a_cset(b, 14, A_NE);
    a_rrr(b, A_UMULH, 13, 10, 11);
    a_rrr(b, A_ORR, 14, 14, 13);
    a_rrr(b, A_UMULH, 13, 9, 12);
    a_rrr(b, A_ORR, 14, 14, 13);
    a_rrr(b, A_MUL, 13, 10, 11);
    a_madd(b, false, 13, 9, 12, 13);
    a_rrr(b, A_UMULH, 15, 9, 11);
    a_rrr(b, A_MUL, 9, 9, 11);
    a_rrr(b, A_ADDS, 10, 15, 13);
    a_cset(b, 13, A_HS);
    a_rrr(b, A_ORR, 14, 14, 13);
    a_cmp_imm(b, 14, 0);
    a_cset(b, 14, A_NE);
}

static bool overflow_wide(const Bi *b, Arith what, bool is_signed) {
    if (what == ARITH_MUL && is_signed) return bi_unsupported(b);
    bi_get_pair(b, 9, 10, 0);
    bi_get_pair(b, 11, 12, 1);
    if (what == ARITH_MUL) umul_overflow_wide(b);
    else {
        a_rrr(b, what == ARITH_ADD ? A_ADDS : A_SUBS, 9, 9, 11);
        a_rrr(b, what == ARITH_ADD ? A_ADCS : A_SBCS, 10, 10, 12);
        a_cset(b, 14, is_signed ? A_VS : what == ARITH_ADD ? A_HS : A_LO);
    }
    bi_set_pair(b, 9, 10);
    return true;
}

/* A checked operation often feeds a flag extraction and a trap. The
 * value may already have been split into a wrapping operation by scalar
 * simplification. Match the complete group before selecting a destination.
 * No other instruction can observe the temporary tuple or condition. */
static const IrInst *checked_group(EmFn *e, const IrInst *i, Arith what, const IrValue **dest) {
    if (e->frame != EM_SYNC || !e->labels || !e->state->branches || e->em->debug ||
        e->em->dbg || !e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE ||
        i->result_count != 1 || i->operand_count != 3) return NULL;
    const IrValue *tuple = i->results[0];
    const IrInst *p = i->next;
    const IrValue *value = NULL;
    uint32_t uses = 1;
    if (p && p->op == IR_BUILTIN_OP && p->operand_count == 2 && p->result_count == 1) {
        IrBuiltin plain = what == ARITH_ADD ? IR_BI_ADD : what == ARITH_SUB ? IR_BI_SUB : IR_BI_MUL;
        if (ir_find_builtin(p->at.text) != plain ||
            p->operands[0] != i->operands[0] || p->operands[1] != i->operands[1]) return NULL;
        value = p->results[0];
        p = p->next;
    } else if (p && p->op == IR_TUPLE_EXTRACT_OP && p->at.index == 0 && p->operands[0] == tuple) {
        value = p->results[0];
        ++uses;
        p = p->next;
    }
    if (tuple->uses != uses || (value && value->ty != i->operands[0]->ty) ||
        !p || p->op != IR_TUPLE_EXTRACT_OP || p->at.index != 1 || p->operands[0] != tuple ||
        p->results[0]->uses != 1 || !p->next || p->next->op != IR_COND_FAIL_OP ||
        p->next->operands[0] != p->results[0]) return NULL;
    *dest = value;
    return p->next;
}

static bool overflow(EmFn *e, const IrInst *i, Arith what, bool is_signed) {
    Bi b = bi_open(e, i);
    BiType t, r, flag;
    if (!bi_operands_same(&b, 2, &t) || !bi_result(&b, 0, &r) || !bi_result(&b, 1, &flag)) return false;
    if (t.fp || t.literal || !bi_same(t, r) || flag.bits != 1 || flag.lanes != 1) return bi_wrong(&b);
    if (t.lanes != 1 || (t.bits > 64 && t.bits != 128)) return bi_unsupported(&b);
    if (what == ARITH_MUL && t.bits > 32 && t.bits < 64) return bi_unsupported(&b);
    if (t.bits == 128) {
        if (!overflow_wide(&b, what, is_signed)) return false;
    } else {
        int res_reg = (i->results[0]->ty && i->results[0]->ty->kind != TY_TUPLE)
                          ? em_reg_of(e, i->results[0]) : 0;
        int rd = (res_reg && (t.bits == 64 || t.bits == 32)) ? res_reg : 9;
        const IrValue *dest = NULL;
        const IrInst *guard = (t.bits == 64 || t.bits == 32) ? checked_group(e, i, what, &dest) : NULL;
        if (dest && em_reg_of(e, dest)) rd = em_reg_of(e, dest);
        int rf = guard ? -1 : 14;
        bool folded = false;
        if (what == ARITH_ADD || what == ARITH_SUB) {
            const IrValue *lhs = i->operands[0], *rhs = i->operands[1];
            uint64_t imm = 0;
            bool have = operand_lit(&b, rhs, t, is_signed && t.bits < 64, &imm);
            if (!have && what == ARITH_ADD && operand_lit(&b, lhs, t, is_signed && t.bits < 64, &imm)) {
                lhs = i->operands[1];
                have = true;
            }
            uint32_t enc = 0;
            if (have && t.bits == 64 && enc_addsub_imm(imm, &enc)) {
                int rn = bi_get_reg_any(&b, 9, lhs, t, is_signed);
                a_put(&b, (what == ARITH_ADD ? 0xB1000000u : 0xF1000000u) | enc | a_rd(rd, rn));
                if (!guard) a_cset(&b, rf, is_signed ? A_VS : what == ARITH_ADD ? A_HS : A_LO);
                folded = true;
            } else if (have && t.bits == 32) {
                bool pos_fit = enc_addsub_imm(imm, &enc);
                bool neg_fit = is_signed && !pos_fit && imm != 0 && enc_addsub_imm(0u - imm, &enc);
                if (pos_fit || neg_fit) {
                    bool do_add = (what == ARITH_ADD) != neg_fit;
                    int rn = bi_get_reg_any(&b, 9, lhs, t, false);
                    a_put(&b, (do_add ? 0x31000000u : 0x71000000u) | enc | a_rd(rd, rn));
                    if (!guard) a_cset(&b, rf, is_signed ? A_VS : what == ARITH_ADD ? A_HS : A_LO);
                    folded = true;
                }
            } else if (have && t.bits < 64) {
                bool pos_fit = enc_addsub_imm(imm, &enc);
                bool neg_fit = !pos_fit && imm != 0 && enc_addsub_imm(0u - imm, &enc);
                if (pos_fit || neg_fit) {
                    bool do_add = (what == ARITH_ADD) != neg_fit;
                    int rn = bi_get_reg_any(&b, 9, lhs, t, is_signed);
                    a_put(&b, (do_add ? 0x91000000u : 0xD1000000u) | enc | a_rd(rd, rn));
                    a_extend(&b, is_signed, 13, rd, t.bits);
                    a_cmp(&b, 13, rd);
                    a_cset(&b, rf, A_NE);
                    folded = true;
                }
            }
        }
        if (!folded) {
            bool ext_op = is_signed && t.bits < 64 && t.bits != 32;
            int rn = bi_get_reg_any(&b, 9, i->operands[0], t, ext_op);
            int rm = bi_get_reg_any(&b, 11, i->operands[1], t, ext_op);
            if (t.bits == 64) overflow_word_regs(&b, what, is_signed, rd, rf, rn, rm);
            else if (t.bits == 32) overflow_w32_regs(&b, what, is_signed, rd, rf, rn, rm);
            else overflow_small_regs(&b, what, is_signed, t.bits, rd, rf, rn, rm);
        }
        if (guard) {
            uint32_t cc = what == ARITH_MUL ? A_NE : is_signed ? A_VS : what == ARITH_ADD ? A_HS : A_LO;
            em_jump_cond(e, cc, em_cold_trap_label(e));
            if (dest && !em_reg_of(e, dest)) em_put(e, rd, dest);
            e->state->fused_through = guard;
            return bi_done(&b);
        }
        bi_set(&b, rd, t, 0, 0);
    }
    bi_set(&b, 14, flag, 0, t.size);
    return bi_done(&b);
}

bool em_builtin_SADD_O(EmFn *e, const IrInst *i) { return overflow(e, i, ARITH_ADD, true); }
bool em_builtin_UADD_O(EmFn *e, const IrInst *i) { return overflow(e, i, ARITH_ADD, false); }
bool em_builtin_SSUB_O(EmFn *e, const IrInst *i) { return overflow(e, i, ARITH_SUB, true); }
bool em_builtin_USUB_O(EmFn *e, const IrInst *i) { return overflow(e, i, ARITH_SUB, false); }
bool em_builtin_SMUL_O(EmFn *e, const IrInst *i) { return overflow(e, i, ARITH_MUL, true); }
bool em_builtin_UMUL_O(EmFn *e, const IrInst *i) { return overflow(e, i, ARITH_MUL, false); }

/* ---- Comparison ---- */

typedef struct Predicate { const char *name; uint32_t cond; bool is_signed; } Predicate;
static const Predicate predicates[] = {
    {"eq", A_EQ, false}, {"ne", A_NE, false},
    {"slt", A_LT, true}, {"sle", A_LE, true}, {"sgt", A_GT, true}, {"sge", A_GE, true},
    {"ult", A_LO, false}, {"ule", A_LS, false}, {"ugt", A_HI, false}, {"uge", A_HS, false},
};

static const Predicate *find_predicate(StrView name) {
    for (size_t k = 0; k < sizeof predicates / sizeof *predicates; k++)
        if (sv_eq_cstr(name, predicates[k].name)) return &predicates[k];
    return NULL;
}

static void compare_wide(const Bi *b, uint32_t cond) {
    if (cond == A_EQ || cond == A_NE) {
        bi_get_pair(b, 9, 10, 0);
        bi_get_pair(b, 11, 12, 1);
        a_cmp(b, 9, 11);
        a_ccmp(b, 10, 12, 0, A_EQ);
        a_cset(b, 9, cond);
        return;
    }
    /* A subtraction with borrow answers < and >= only: a > b is b < a. */
    bool swap = cond == A_GT || cond == A_LE || cond == A_HI || cond == A_LS;
    if (swap) cond = cond == A_GT ? A_LT : cond == A_LE ? A_GE : cond == A_HI ? A_LO : A_HS;
    bi_get_pair(b, 9, 10, swap ? 1 : 0);
    bi_get_pair(b, 11, 12, swap ? 0 : 1);
    a_cmp(b, 9, 11);
    a_rrr(b, A_SBCS, 31, 10, 12);
    a_cset(b, 9, cond);
}

static void record_last_cmp(const Bi *b, uint32_t cmp_pc, uint32_t cset_pc,
                            uint32_t cond, uint8_t cbz_reg) {
    if (!b || !b->e || b->e->frame != EM_SYNC || b->i->result_count != 1 ||
        b->i->results[0]->uses != 1)
        return;
    MeSec *sec = me_section(b->me, b->text);
    if (!sec || sec->len != (size_t)cset_pc + 4) return;
    b->e->state->has_last_cmp = true;
    b->e->state->last_cmp_val = b->i->results[0];
    b->e->state->last_cmp_pc = cmp_pc;
    b->e->state->last_cmp_cset_pc = cset_pc;
    b->e->state->last_cmp_nrels = (uint32_t)sec->nrels;
    b->e->state->last_cmp_cond = (uint8_t)cond;
    b->e->state->last_cmp_cbz_reg = cbz_reg;
}

static bool is_int_lit(const IrValue *val) {
    return val && val->def && val->def->op == IR_INTEGER_LITERAL_OP && !val->is_addr;
}

bool em_literal_all_inline_imm(const EmFn *e, const IrInst *lit, const IrValue *v) {
    if (!e || !lit || !v || !v->uses || v->is_addr || lit->op != IR_INTEGER_LITERAL_OP ||
        lit->result_count != 1 || lit->results[0] != v || !lit->block)
        return false;
    if (!v->ty || !ty_is(v->ty, TY_BUILTIN)) return false;
    BiType t;
    if (!bi_shape(v->ty->as.builtin, &t) || t.fp || t.literal || t.lanes != 1 ||
        !t.lane_size || !t.bits || t.bits > 64)
        return false;
    uint64_t mask = type_mask(t);
    uint32_t seen = 0;
    for (const IrInst *p = lit->next; p; p = p->next) {
        uint32_t hits = 0;
        for (uint32_t k = 0; k < p->operand_count; k++)
            if (p->operands[k] == v) hits++;
        if (!hits) continue;
        if (hits != 1 || p->op != IR_BUILTIN_OP) return false;
        IrBuiltin id = ir_find_builtin(p->at.text);
        bool ok = false;
        uint32_t enc = 0;
        if (id == IR_BI_ADD || id == IR_BI_SUB || id == IR_BI_MUL ||
            id == IR_BI_AND || id == IR_BI_OR || id == IR_BI_XOR || id == IR_BI_SHL ||
            id == IR_BI_LSHR || id == IR_BI_ASHR) {
            if (p->operand_count != 2 || p->result_count != 1) return false;
            if (p->operands[0] == v && is_int_lit(p->operands[1]))
                return false;
            BiType ot0, ot1, rt;
            if (!p->operands[0]->ty || !ty_is(p->operands[0]->ty, TY_BUILTIN) ||
                !p->operands[1]->ty || !ty_is(p->operands[1]->ty, TY_BUILTIN) ||
                !p->results[0]->ty || !ty_is(p->results[0]->ty, TY_BUILTIN))
                return false;
            if (!bi_shape(p->operands[0]->ty->as.builtin, &ot0) ||
                !bi_shape(p->operands[1]->ty->as.builtin, &ot1) ||
                !bi_shape(p->results[0]->ty->as.builtin, &rt) ||
                !bi_same(ot0, t) || !bi_same(ot1, t) || !bi_same(rt, t))
                return false;
            uint64_t imm = 0;
            if (!parse_int_lit(v, t, false, &imm)) return false;
            uint64_t neg = (mask - imm + 1u) & mask;
            uint32_t sh = 0;
            if (id == IR_BI_ADD) ok = imm == 0 || enc_addsub_imm(imm, &enc) || enc_addsub_imm(neg, &enc);
            else if (id == IR_BI_SUB) ok = p->operands[1] == v && (imm == 0 || enc_addsub_imm(imm, &enc) || enc_addsub_imm(neg, &enc));
            else if (id == IR_BI_MUL) {
                ok = imm == 0 || imm == 1 || imm == mask ||
                     (is_pow2_u64(imm, &sh) && sh < t.bits) ||
                     (imm > 1u && is_pow2_u64(imm - 1u, &sh) && sh < t.bits) ||
                     (imm < mask && is_pow2_u64(imm + 1u, &sh) && sh >= 2u && sh < t.bits);
            }
            else if (id == IR_BI_AND || id == IR_BI_OR) ok = imm == 0 || imm == mask || enc_log_imm(true, imm, &enc);
            else if (id == IR_BI_XOR) ok = imm == 0 || enc_log_imm(true, imm, &enc);
            else ok = p->operands[1] == v;
        } else if (id == IR_BI_CMP) {
            if (p->operand_count != 2 || p->result_count != 1) return false;
            if (p->operands[0] == v && is_int_lit(p->operands[1]))
                return false;
            BiType ot0, ot1, rt;
            if (!p->operands[0]->ty || !ty_is(p->operands[0]->ty, TY_BUILTIN) ||
                !p->operands[1]->ty || !ty_is(p->operands[1]->ty, TY_BUILTIN) ||
                !p->results[0]->ty || !ty_is(p->results[0]->ty, TY_BUILTIN))
                return false;
            if (!bi_shape(p->operands[0]->ty->as.builtin, &ot0) ||
                !bi_shape(p->operands[1]->ty->as.builtin, &ot1) ||
                !bi_shape(p->results[0]->ty->as.builtin, &rt) ||
                !bi_same(ot0, t) || !bi_same(ot1, t) ||
                rt.bits != 1 || rt.lanes != 1 || !rt.lane_size)
                return false;
            if (!sv_starts_with_cstr(p->at.text, "cmp_")) return false;
            StrView rest = sv_make(p->at.text.ptr + 4, p->at.text.len - 4);
            uint32_t wl = 0;
            while (wl < rest.len && rest.ptr[wl] != '_') wl++;
            const Predicate *pr = find_predicate(sv_make(rest.ptr, wl));
            if (!pr) return false;
            uint64_t imm = 0;
            if (!parse_int_lit(v, t, pr->is_signed, &imm)) return false;
            ok = enc_addsub_imm(imm, &enc) || (imm != 0 && enc_addsub_imm(0u - imm, &enc));
        } else if (id == IR_BI_SADD_O || id == IR_BI_UADD_O ||
                   id == IR_BI_SSUB_O || id == IR_BI_USUB_O) {
            if (p->operand_count != 3 || p->result_count != 1) return false;
            if (p->operands[0] == v && is_int_lit(p->operands[1]))
                return false;
            BiType ot0, ot1;
            if (!p->operands[0]->ty || !ty_is(p->operands[0]->ty, TY_BUILTIN) ||
                !p->operands[1]->ty || !ty_is(p->operands[1]->ty, TY_BUILTIN))
                return false;
            if (!bi_shape(p->operands[0]->ty->as.builtin, &ot0) ||
                !bi_shape(p->operands[1]->ty->as.builtin, &ot1) ||
                !bi_same(ot0, t) || !bi_same(ot1, t))
                return false;
            bool is_add = (id == IR_BI_SADD_O || id == IR_BI_UADD_O);
            bool is_signed = (id == IR_BI_SADD_O || id == IR_BI_SSUB_O);
            if (!is_add && p->operands[1] != v) return false;
            if (p->operands[0] != v && p->operands[1] != v) return false;
            uint64_t imm = 0;
            if (!parse_int_lit(v, t, is_signed && t.bits < 64, &imm)) return false;
            if (t.bits == 64) ok = enc_addsub_imm(imm, &enc);
            else if (t.bits < 64) ok = enc_addsub_imm(imm, &enc) || (imm != 0 && enc_addsub_imm(0u - imm, &enc));
        }
        if (!ok) return false;
        seen += hits;
        if (seen == v->uses) return true;
    }
    return false;
}

/* Keep a left-associated chain of comparisons in flags. A conjunction
 * executes the next comparison on true, a disjunction on false. Otherwise
 * select flags that force its predicate to the short-circuit result. */
static bool finish_compare(Bi b, BiType t, BiType r, uint32_t cmp_pc, uint32_t cond, uint8_t cbz) {
    static const uint8_t reject[A_LE + 1] = {
        [A_NE] = 4, [A_LO] = 2, [A_LS] = 2, [A_GE] = 1, [A_GT] = 4
    };
    EmFn *e = b.e;
    if (e->frame == EM_SYNC && e->labels && !e->em->debug && !e->em->dbg &&
        e->cx->options && e->cx->options->optimize != ONE_LEVEL_NONE &&
        !t.pointer && (t.bits == 32 || t.bits == 64)) {
        const Ty *input = b.i->operands[0]->ty;
        while (b.i->results[0]->uses == 1) {
            const IrInst *next = next_binary_user(b.i);
            if (builtin_user(next, 2) != IR_BI_CMP || next->results[0]->uses != 1 ||
                next->results[0]->ty != b.i->results[0]->ty ||
                next->operands[0]->ty != input || next->operands[1]->ty != input ||
                next->operands[0]->is_addr || next->operands[1]->is_addr) break;
            const IrInst *merge = next->next;
            IrBuiltin op = builtin_user(merge, 2);
            if ((op != IR_BI_AND && op != IR_BI_OR) ||
                merge->results[0]->ty != next->results[0]->ty ||
                other_binary_input(merge, b.i->results[0]) != next->results[0]) break;
            Bi cmp = bi_open(e, next);
            StrView rest = bi_rest(&cmp, "cmp_");
            const Predicate *p = find_predicate(bi_word(&rest));
            if (!p) break;
            const IrValue *x = next->operands[0], *y = next->operands[1];
            uint32_t pred = p->cond;
            if (is_int_lit(x)) {
                x = next->operands[1];
                y = next->operands[0];
                pred = flip_cond(pred);
            }
            if (is_int_lit(x)) break;
            uint64_t imm = 0;
            bool literal = is_int_lit(y);
            if (literal && (!parse_int_lit(y, t, false, &imm) || imm > 31)) break;
            int rn = bi_get_reg_any(&cmp, 9, x, t, false);
            int rm = literal ? (int)imm : bi_get_reg_any(&cmp, 11, y, t, false);
            unsigned invert = op == IR_BI_OR;
            uint32_t word = (t.bits == 64 ? 0xfa400000u : 0x7a400000u) |
                            (literal ? 0x800u : 0u) | ((cond ^ invert) << 12);
            cmp_pc = em_pc(e);
            a_rrr(&cmp, word, reject[pred ^ invert], rn, rm);
            cond = pred;
            cbz = 31;
            b = bi_open(e, merge);
            e->state->fused_through = merge;
        }
    }
    int rd = em_reg_of(e, b.i->results[0]);
    uint32_t cset_pc = em_pc(e);
    a_cset(&b, rd ? rd : 9, cond);
    record_last_cmp(&b, cmp_pc, cset_pc, cond, cbz);
    if (!rd) bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}

bool em_builtin_CMP(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, 2, &t) || !bi_result(&b, 0, &r)) return false;
    StrView rest = bi_rest(&b, "cmp_");
    const Predicate *p = find_predicate(bi_word(&rest));
    if (!p || t.fp || t.literal || r.bits != 1 || r.lanes != t.lanes) return bi_wrong(&b);
    if (!t.lane_size || t.lanes > 64 || (t.bits > 64 && t.bits != 128)) return bi_unsupported(&b);
    if (t.bits == 128) {
        compare_wide(&b, p->cond);
        bi_set(&b, 9, r, 0, 0);
        return bi_done(&b);
    }
    bool packed = !r.lane_size;
    bool use32_cmp = (t.bits == 32);
    uint32_t sf_cmp = use32_cmp ? 0u : (1u << 31);
    if (t.lanes == 1 && !packed) {
        const IrValue *lhs = i->operands[0], *rhs = i->operands[1];
        uint32_t cond = p->cond;
        uint64_t imm = 0;
        bool have = operand_lit(&b, rhs, t, p->is_signed && !use32_cmp, &imm);
        if (!have && operand_lit(&b, lhs, t, p->is_signed && !use32_cmp, &imm)) {
            lhs = i->operands[1];
            cond = flip_cond(cond);
            have = true;
        }
        uint32_t enc = 0;
        if (have && enc_addsub_imm(imm, &enc)) {
            int rn = bi_get_reg_any(&b, 9, lhs, t, p->is_signed && !use32_cmp);
            uint32_t cmp_pc = em_pc(e);
            a_put(&b, (sf_cmp | 0x71000000u) | enc | a_rd(31, rn));
            uint8_t cbz_r = (imm == 0 && !p->is_signed && (cond == A_EQ || cond == A_NE) &&
                             rn >= 0 && rn < 31 && rn != 18) ? (uint8_t)rn : 31u;
            return finish_compare(b, t, r, cmp_pc, cond, cbz_r);
        }
        uint64_t neg_imm = use32_cmp ? ((UINT64_C(0) - imm) & UINT32_MAX) : (UINT64_C(0) - imm);
        if (have && imm != 0 && enc_addsub_imm(neg_imm, &enc)) {
            int rn = bi_get_reg_any(&b, 9, lhs, t, p->is_signed && !use32_cmp);
            uint32_t cmp_pc = em_pc(e);
            a_put(&b, (sf_cmp | 0x31000000u) | enc | a_rd(31, rn));
            return finish_compare(b, t, r, cmp_pc, cond, 31u);
        }
    }
    if (t.lanes == 1 && !packed && (em_reg_of(e, i->operands[0]) || em_reg_of(e, i->operands[1]) || em_reg_of(e, i->results[0]))) {
        int rn = bi_get_reg_any(&b, 9, i->operands[0], t, p->is_signed && !use32_cmp);
        int rm = bi_get_reg_any(&b, 11, i->operands[1], t, p->is_signed && !use32_cmp);
        uint32_t cmp_pc = em_pc(e);
        a_rrr(&b, sf_cmp | 0x6B000000u, 31, rn, rm);
        return finish_compare(b, t, r, cmp_pc, p->cond, 31u);
    }
    if (packed) em_const(e, 13, 0);
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        bi_get(&b, 9, i->operands[0], t, lane, p->is_signed);
        bi_get(&b, 11, i->operands[1], t, lane, p->is_signed);
        a_cmp(&b, 9, 11);
        a_cset(&b, 9, p->cond);
        if (packed) a_orr_lsl(&b, 13, 9, lane);
    }
    if (packed) em_store(e, 13, bi_at(&b, i->results[0], 0), r.size);
    else bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}

/* ---- Conversion ---- */

typedef enum Direction { NARROWER, WIDER } Direction;

static bool convert(EmFn *e, const IrInst *i, bool is_signed, Direction to_what) {
    Bi b = bi_open(e, i);
    BiType from, to;
    if (!bi_operand(&b, 0, &from) || !bi_result(&b, 0, &to)) return false;
    if (from.fp || to.fp || from.literal || to.literal || from.lanes != to.lanes) return bi_wrong(&b);
    if (to_what == NARROWER ? to.bits > from.bits : to.bits < from.bits) return bi_wrong(&b);
    if (!to.lane_size || (from.bits > 64 && from.bits != 128) || (to.bits > 64 && to.bits != 128))
        return bi_unsupported(&b);
    if (from.bits == 128 && to.bits == 128) return bi_copy(&b, 0);
    if (from.lanes == 1 && from.bits <= 64 && to.bits <= 64 &&
        (em_reg_of(e, i->operands[0]) || em_reg_of(e, i->results[0]))) {
        /* Read raw low bits without pre-extending; the sbfx/ubfx below extends once. */
        int rn = bi_get_reg_any(&b, 9, i->operands[0], from, false);
        int rd = em_reg_of(e, i->results[0]);
        if (!rd) rd = 9;
        if (to_what == NARROWER) {
            if (to.bits == from.bits) {
                bi_set_nomask(&b, rn, to);
            } else if (to.bits < 32) {
                a_put_fold(&b, em_a64_ubfx(false, rd, rn, 0, to.bits));
                bi_set_nomask(&b, rd, to);
            } else if (to.bits == 32) {
                a_put_fold(&b, em_a64_ubfx(true, rd, rn, 0, 32));
                bi_set_nomask(&b, rd, to);
            } else {
                bi_set_nomask(&b, rn, to);
            }
            return bi_done(&b);
        }
        /* WIDER */
        if (to.bits == from.bits) {
            bi_set_nomask(&b, rn, to);
            return bi_done(&b);
        }
        if (!is_signed) {
            /* If source is already zero-extended to 64 bits (same register contract), avoid redundant ubfx. */
            if (em_reg_of(e, i->operands[0]) && (from.bits == 8 || from.bits == 16 || from.bits == 32)) {
                bi_set_nomask(&b, rn, to);
            } else {
                a_put_fold(&b, em_a64_ubfx(to.bits == 64, rd, rn, 0, from.bits));
                bi_set_nomask(&b, rd, to);
            }
            return bi_done(&b);
        }
        if (to.bits == 32 || to.bits == 64) {
            a_put_fold(&b, em_a64_sbfx(to.bits == 64, rd, rn, 0, from.bits));
            bi_set_nomask(&b, rd, to);
            return bi_done(&b);
        }
    }
    for (uint32_t lane = 0; lane < from.lanes; lane++) {
        bi_get(&b, 9, i->operands[0], from, lane, is_signed);
        if (to.bits <= 64) {
            bi_set(&b, 9, to, lane, 0);
            continue;
        }
        if (is_signed) a_asr(&b, 10, 9, 63);
        else a_mov(&b, 10, 31);
        bi_set_pair(&b, 9, 10);
    }
    return bi_done(&b);
}

bool em_builtin_TRUNC(EmFn *e, const IrInst *i) { return convert(e, i, false, NARROWER); }
bool em_builtin_ZEXT(EmFn *e, const IrInst *i) { return convert(e, i, false, WIDER); }
bool em_builtin_SEXT(EmFn *e, const IrInst *i) { return convert(e, i, true, WIDER); }
bool em_builtin_TRUNC_OR(EmFn *e, const IrInst *i) { return convert(e, i, false, NARROWER); }
bool em_builtin_ZEXT_OR(EmFn *e, const IrInst *i) { return convert(e, i, false, WIDER); }
bool em_builtin_SEXT_OR(EmFn *e, const IrInst *i) { return convert(e, i, true, WIDER); }

static bool copy_first(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    return bi_copy(&b, 0);
}
bool em_builtin_BITCAST(EmFn *e, const IrInst *i) { return copy_first(e, i); }
bool em_builtin_PTR_TO_INT(EmFn *e, const IrInst *i) { return copy_first(e, i); }
bool em_builtin_INT_TO_PTR(EmFn *e, const IrInst *i) { return copy_first(e, i); }
bool em_builtin_ASSUME_NONNEG(EmFn *e, const IrInst *i) { return copy_first(e, i); }
bool em_builtin_ASSUME_ALIGN(EmFn *e, const IrInst *i) { return copy_first(e, i); }
bool em_builtin_EXPECT(EmFn *e, const IrInst *i) { return copy_first(e, i); }
bool em_builtin_ASSUME(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }
bool em_builtin_STRING_OBJECT(EmFn *e, const IrInst *i) { return em_builtin_OR(e, i); }

/* A hint for optimizers. Whoever asks has to work with either answer. */
bool em_builtin_IS_CONSTANT(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r;
    if (!bi_result(&b, 0, &r)) return false;
    if (r.bits != 1 || r.lanes != 1) return bi_wrong(&b);
    em_const(e, 9, 0);
    bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}

/* ---- Integer literals of any size ---- */

/* In: x9 the address of the words, x10 the flags. Out: x9 (and x10) the value, 0 if it does not fit; x14 whether it did
 * not. The words extend the sign, and the first is always there; the second is read only if the literal has one. */
static void literal_value(const Bi *b, bool to_unsigned, uint32_t bits) {
    uint32_t spare = to_unsigned ? 1 : 0;       /* a number without sign may have a zero more in front */
    a_lsr(b, 11, 10, 8);
    a_cmp_imm(b, 11, bits + spare);
    a_cset(b, 14, A_HI);
    if (to_unsigned) {
        a_ubfx(b, 13, 10, 0, 1);
        a_rrr(b, A_ORR, 14, 14, 13);
    }
    em_load(b->e, 12, (EmMem){.base = 9, .offset = 0}, 8);
    if (bits > 64) {
        a_cmp_imm(b, 11, 64 + spare);
        a_add_imm(b, 13, 9, 8);
        a_csel(b, 13, 13, 9, A_HI);
        em_load(b->e, 13, (EmMem){.base = 13, .offset = 0}, 8);
        if (to_unsigned) a_mov(b, 15, 31);
        else a_asr(b, 15, 12, 63);
        a_csel(b, 10, 13, 15, A_HI);
    }
    a_cmp_imm(b, 14, 0);
    a_csel(b, 9, 12, 31, A_EQ);
    if (bits > 64) a_csel(b, 10, 10, 31, A_EQ);
}

/* In: x9:x10 the number with its sign. Out: x14 whether the low `bits` alone do not say the same. */
static void check_fits(const Bi *b, bool to_unsigned, uint32_t bits) {
    if (bits == 64) a_mov(b, 11, 9);
    else a_extend(b, !to_unsigned, 11, 9, bits);
    a_cmp(b, 9, 11);
    if (to_unsigned) a_mov(b, 12, 31);
    else a_asr(b, 12, 11, 63);
    a_ccmp(b, 10, 12, 0, A_EQ);
    a_cset(b, 14, A_NE);
}

static bool checked_trunc(EmFn *e, const IrInst *i, bool to_unsigned) {
    Bi b = bi_open(e, i);
    BiType from, to, flag;
    if (!bi_operand(&b, 0, &from) || !bi_result(&b, 0, &to) || !bi_result(&b, 1, &flag)) return false;
    if (from.fp || to.fp || to.literal || flag.bits != 1 || flag.lanes != 1) return bi_wrong(&b);
    if (from.lanes != 1 || to.lanes != 1 || (from.bits > 64 && from.bits != 128) || (to.bits > 64 && to.bits != 128))
        return bi_unsupported(&b);
    if (from.literal || from.bits == 128) bi_get_pair(&b, 9, 10, 0);
    else {
        bi_get(&b, 9, i->operands[0], from, 0, true);
        a_asr(&b, 10, 9, 63);
    }
    if (from.literal) literal_value(&b, to_unsigned, to.bits);
    else if (to.bits == 128) {
        if (to_unsigned) a_lsr(&b, 14, 10, 63);
        else a_mov(&b, 14, 31);
    } else if (to.bits > 64) return bi_unsupported(&b);
    else check_fits(&b, to_unsigned, to.bits);
    if (to.bits > 64) bi_set_pair(&b, 9, 10);
    else bi_set(&b, 9, to, 0, 0);
    bi_set(&b, 14, flag, 0, to.size);
    return bi_done(&b);
}

bool em_builtin_S_TO_S(EmFn *e, const IrInst *i) { return checked_trunc(e, i, false); }
bool em_builtin_S_TO_U(EmFn *e, const IrInst *i) { return checked_trunc(e, i, true); }

/* Reads the literal into x9 and x10 and checks that the result has `bits` bits. */
static bool open_literal(const Bi *b, uint32_t bits, BiType *r) {
    BiType t;
    if (!bi_operand(b, 0, &t) || !bi_result(b, 0, r)) return false;
    if (!t.literal || r->fp || r->bits != bits || r->lanes != 1) return bi_wrong(b);
    bi_get_pair(b, 9, 10, 0);
    return true;
}

bool em_builtin_WORD_AT(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r, index;
    if (!bi_operand(&b, 1, &index) || !open_literal(&b, 64, &r)) return false;
    if (index.fp || index.literal || index.bits != 64 || index.lanes != 1) return bi_wrong(&b);
    bi_get(&b, 11, i->operands[1], index, 0, false);
    a_rrr(&b, 0xF8607800u, 9, 9, 11);            /* ldr x9, [x9, x11, lsl #3] */
    bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}

bool em_builtin_IS_NEGATIVE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r;
    if (!open_literal(&b, 1, &r)) return false;
    bi_set(&b, 10, r, 0, 0);
    return bi_done(&b);
}

bool em_builtin_BIT_WIDTH(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r;
    if (!open_literal(&b, 64, &r)) return false;
    a_lsr(&b, 9, 10, 8);
    bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}

/* ---- Bits ---- */

/* Narrow lanes are zero-extended. Wide values use the fixed register pair. */
static bool unary(EmFn *e, const IrInst *i, void (*f)(const Bi *, BiType, int, int),
                  void (*wide)(const Bi *b)) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operand(&b, 0, &t) || !bi_result(&b, 0, &r)) return false;
    if (t.fp || t.literal || !bi_same(t, r)) return bi_wrong(&b);
    if (!t.lane_size) return bi_unsupported(&b);
    if (t.bits > 64) {
        if (t.bits != 128 || t.lanes != 1 || !wide) return bi_unsupported(&b);
        bi_get_pair(&b, 9, 10, 0);
        wide(&b);
        bi_set_pair(&b, 9, 10);
        return bi_done(&b);
    }
    if (t.bits == 64 && t.lanes == 1) {
        int rn = bi_get_reg_any(&b, 9, i->operands[0], t, false);
        int rd = bi_set_reg_any(&b, 9, t);
        f(&b, t, rd, rn);
        bi_set_nomask(&b, rd, t);
        return bi_done(&b);
    }
    for (uint32_t lane = 0; lane < t.lanes; lane++) {
        bi_get(&b, 9, i->operands[0], t, lane, false);
        f(&b, t, 9, 9);
        bi_set(&b, 9, t, lane, 0);
    }
    return bi_done(&b);
}

static void leading_zeros(const Bi *b, BiType t, int rd, int rn) {
    a_clz(b, rd, rn);
    if (t.bits < 64) a_sub_imm(b, rd, rd, 64 - t.bits);
}
static void leading_zeros_wide(const Bi *b) {
    a_clz(b, 11, 10);
    a_clz(b, 12, 9);
    a_add_imm(b, 12, 12, 64);
    a_cmp_imm(b, 10, 0);
    a_csel(b, 9, 12, 11, A_EQ);
    a_mov(b, 10, 31);
}
static void trailing_zeros(const Bi *b, BiType t, int rd, int rn) {
    if (t.bits < 64) {                           /* a one behind the number stops the count at its width */
        em_const(b->e, 10, (uint64_t)1 << t.bits);
        a_rrr(b, A_ORR, rd, rn, 10);
        rn = rd;
    }
    a_rbit(b, rd, rn);
    a_clz(b, rd, rd);
}
static void trailing_zeros_wide(const Bi *b) {
    a_rbit(b, 11, 9);
    a_clz(b, 11, 11);
    a_rbit(b, 12, 10);
    a_clz(b, 12, 12);
    a_add_imm(b, 12, 12, 64);
    a_cmp_imm(b, 9, 0);
    a_csel(b, 9, 12, 11, A_EQ);
    a_mov(b, 10, 31);
}
static void count_ones(const Bi *b, BiType t, int rd, int rn) {
    (void)t;
    a_put(b, 0x9E670000u | a_rd(16, rn));
    a_put(b, 0x0E205800u | a_rd(16, 16));        /* cnt v16.8b, v16.8b */
    a_put(b, 0x0E31B800u | a_rd(16, 16));        /* addv b16, v16.8b */
    a_put(b, 0x1E260000u | a_rd(rd, 16));
}
static void count_ones_wide(const Bi *b) {
    a_put(b, 0x9E670000u | a_rd(16, 9));         /* fmov d16, x9 */
    a_put(b, 0x0E205800u | a_rd(16, 16));        /* cnt v16.8b, v16.8b */
    a_put(b, 0x0E31B800u | a_rd(16, 16));        /* addv b16, v16.8b */
    a_put(b, 0x1E260000u | a_rd(11, 16));        /* fmov w11, s16 */
    a_put(b, 0x9E670000u | a_rd(16, 10));        /* fmov d16, x10 */
    a_put(b, 0x0E205800u | a_rd(16, 16));        /* cnt v16.8b, v16.8b */
    a_put(b, 0x0E31B800u | a_rd(16, 16));        /* addv b16, v16.8b */
    a_put(b, 0x1E260000u | a_rd(12, 16));        /* fmov w12, s16 */
    a_rrr(b, A_ADD, 9, 11, 12);
    a_mov(b, 10, 31);
}
static void swap_bytes(const Bi *b, BiType t, int rd, int rn) {
    a_rev(b, rd, rn);
    if (t.bits < 64) a_lsr(b, rd, rd, 64 - t.bits);
}
static void swap_bytes_wide(const Bi *b) {
    a_rev(b, 11, 9);
    a_rev(b, 9, 10);
    a_mov(b, 10, 11);
}

bool em_builtin_CTLZ(EmFn *e, const IrInst *i) { return unary(e, i, leading_zeros, leading_zeros_wide); }
bool em_builtin_CTTZ(EmFn *e, const IrInst *i) { return unary(e, i, trailing_zeros, trailing_zeros_wide); }
bool em_builtin_CTPOP(EmFn *e, const IrInst *i) { return unary(e, i, count_ones, count_ones_wide); }
bool em_builtin_BSWAP(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t;
    if (!bi_operand(&b, 0, &t)) return false;
    return t.bits % 16 ? bi_wrong(&b) : unary(e, i, swap_bytes, swap_bytes_wide);
}

/* ---- Zero ---- */

static bool size_of_result(const Bi *b, uint32_t *size) {
    const IrValue *r = b->i->results[0];
    BiType t;
    if (r->ty->kind == TY_BUILTIN && bi_shape(r->ty->as.builtin, &t)) {
        *size = t.size;
        return true;
    }
    const TlInfo *info = tl_info(b->e->cx, r->ty, b->e->f->generics);
    if (!info || !info->is.known || !info->fixed)
        return em_refuse(b->e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, b->i, "zeroInitializer of a type of unknown size");
    *size = info->size;
    return true;
}

bool em_builtin_ZERO(EmFn *e, const IrInst *i) {
    enum { LOOP_FROM = 256 };
    Bi b = bi_open(e, i);
    uint32_t size;
    if (i->result_count != 1 || i->results[0]->is_addr) return bi_wrong(&b);
    if (!size_of_result(&b, &size)) return false;
    if (!size) return bi_done(&b);
    /* An integer vector dot initializes each accumulator in place when
     * its seed is zero. Avoid clearing an unobserved temporary. */
    const IrInst *dot = i->next;
    BiType t;
    if (e->frame == EM_SYNC && !e->em->debug && !e->em->dbg && i->results[0]->uses == 1 &&
        dot && dot->op == IR_BUILTIN_OP && dot->operand_count == 4 &&
        dot->operands[3] == i->results[0] && ir_find_builtin(dot->at.text) == IR_BI_FP_DOT &&
        ty_is(i->results[0]->ty, TY_BUILTIN) && bi_shape(i->results[0]->ty->as.builtin, &t) &&
        !t.fp && t.lanes > 1) return bi_done(&b);
    EmMem to = bi_at(&b, i->results[0], 0);
    em_const(e, 9, 0);
    if (size >= LOOP_FROM) {
        int again = em_label(e);
        em_lea(e, 10, to);
        em_const(e, 11, size / 8);
        em_place(e, again);
        a_put(&b, 0xF8008400u | a_rd(9, 10));    /* str x9, [x10], #8 */
        a_put(&b, 0xF1000400u | a_rd(11, 11));   /* subs x11, x11, #1 */
        em_jump_cond(e, A_NE, again);
        to = (EmMem){.base = 10, .offset = 0};
        size %= 8;
    }
    for (uint32_t at = 0, n; at < size; at += n) {
        for (n = 8; n > size - at; n /= 2) {}
        em_store(e, 9, (EmMem){.base = to.base, .offset = to.offset + at}, n);
    }
    return bi_done(&b);
}
