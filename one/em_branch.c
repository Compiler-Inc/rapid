#include "em_internal.h"
#include "em_regalloc.h"
#include "em_regcache.h"
#include "em_sched.h"

#include <limits.h>
#include <mach-o/loader.h>
#include <stdlib.h>

enum { JUMP_B = EM_JUMP_B, JUMP_BCOND = EM_JUMP_BCOND, JUMP_CB = EM_JUMP_CB, JUMP_TB = EM_JUMP_TB };

typedef EmLabelTarget Target;
typedef EmJumpEntry Jump;
struct EmBranches {
    ONE_VEC(Target) targets;
    ONE_VEC(Jump) jumps;
    uint32_t last_pc, last_nrels, last_label, last_index;
    bool has_last;
    bool tb_forward_checked, tb_forward_ok;
    bool has_cold_trap;
    int cold_trap_label;
    uint32_t lut_seq;
};

static bool branch_error(EmFn *e, const char *message) {
    return one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE,
                      e->state->inst ? e->state->inst->loc : e->f->loc, "%s", message);
}

/* An async function is cut into pieces, and compiler/async_frame.c leads from one to the other. Labels are its blocks,
 * those of the IR's blocks are made when the function is open. */
static bool in_pieces(const EmFn *e) { return e->frame == EM_ASYNC; }

static inline bool fits_signed(int64_t bytes, unsigned bits) {
    int64_t limit = INT64_C(1) << (bits + 1);
    return (bytes & 3) == 0 && bytes >= -limit && bytes < limit;
}

static bool tb_forward_ok(EmFn *e) {
    struct EmBranches *b = e->state->branches;
    if (b->tb_forward_checked) return b->tb_forward_ok;
    b->tb_forward_checked = true;
    const uint32_t big_flags = TY_HAS_OPAQUE | TY_HAS_PACK | TY_HAS_PACK_ELEMENT;
    bool ok = e->f && !e->f->generics && e->f->block_count <= 64;
    uint32_t n = 0;
    if (ok && e->f->blocks.items) {
        for (uint32_t bi = 0; bi < e->f->blocks.count && ok; ++bi) {
            const IrBlock *bb = e->f->blocks.items[bi];
            if (!bb) continue;
            for (const IrInst *in = bb->first; in && ok; in = in->next) {
                if (++n > 384 || (in->at.ty && (in->at.ty->flags & big_flags))) ok = false;
                for (uint32_t k = 0; ok && k < in->operand_count; ++k)
                    if (in->operands[k] && in->operands[k]->ty && (in->operands[k]->ty->flags & big_flags)) ok = false;
                for (uint32_t k = 0; ok && k < in->result_count; ++k)
                    if (in->results[k] && in->results[k]->ty && (in->results[k]->ty->flags & big_flags)) ok = false;
            }
        }
    }
    b->tb_forward_ok = ok;
    return ok;
}

static const IrBlock *next_block(const EmFn *e, const IrBlock *cur) {
    if (!e->f || !e->f->blocks.items || !cur) return NULL;
    uint32_t count = e->f->blocks.count;
    if (cur->id < count && e->f->blocks.items[cur->id] == cur)
        return cur->id + 1 < count ? e->f->blocks.items[cur->id + 1] : NULL;
    for (uint32_t n = 0; n + 1 < count; ++n)
        if (e->f->blocks.items[n] == cur) return e->f->blocks.items[n + 1];
    return NULL;
}

static void record_jump(EmFn *e, uint8_t kind, int label, uint32_t word, bool allow_pop) {
    struct EmBranches *b = e->state->branches;
    uint32_t pc = em_pc(e);
    uint32_t idx = b->jumps.count;
    *ONE_PUSH(e->cx->scratch, &b->jumps) = (Jump){pc, (uint32_t)label, kind};
    em_word(e, word);
    MeSec *section = me_section(e->em->me, e->em->cg->secs.text);
    b->last_pc = pc;
    b->last_nrels = section ? (uint32_t)section->nrels : 0;
    b->last_label = (uint32_t)label;
    b->last_index = idx;
    b->has_last = allow_pop && em_ok(e) && section && section->len == (size_t)pc + 4;
}

static void emit_trampoline_pair(EmFn *e, uint32_t inv_word, int label) {
    em_word(e, inv_word);
    record_jump(e, JUMP_B, label, 0x14000000u, false);
}

static void pop_redundant_branch(EmFn *e, int label) {
    struct EmBranches *b = e->state->branches;
    if (!b || !b->has_last) return;
    bool match = ((uint32_t)label == b->last_label);
    b->has_last = false;
    e->state->has_last_cmp = false;
    if (!match) return;
    MeSec *section = me_section(e->em->me, e->em->cg->secs.text);
    if (!section || section->len != (size_t)b->last_pc + 4 || section->nrels != b->last_nrels)
        return;
    if (b->jumps.count != b->last_index + 1) return;
    section->len = b->last_pc;
    b->jumps.count--;
}

int em_label(EmFn *e) {
    if (in_pieces(e)) return e->state->async ? af_block(e->state->async) : -1;
    if (!e->state->branches)
        e->state->branches = ONE_NEW(e->cx->scratch, struct EmBranches);
    struct EmBranches *b = e->state->branches;
    if (b->targets.count >= INT_MAX) {
        branch_error(e, "too many branch labels");
        return -1;
    }
    int label = (int)b->targets.count;
    *ONE_PUSH(e->cx->scratch, &b->targets) = (Target){0};
    return label;
}

static Target *target(EmFn *e, int label) {
    struct EmBranches *b = e->state->branches;
    if (!b || label < 0 || (uint32_t)label >= b->targets.count) {
        branch_error(e, "unknown branch label");
        return NULL;
    }
    return &b->targets.items[label];
}

void em_place(EmFn *e, int label) {
    if (in_pieces(e)) {
        /* Inside an instruction registers go on. */
        AfModule *m = e->em->async;
        bool poison = m->poison;
        m->poison = poison && !e->state->inst;
        af_place(e->state->async, label);
        m->poison = poison;
        return;
    }
    Target *t = target(e, label);
    if (!t) return;
    if (t->placed) {
        branch_error(e, "branch label defined twice");
        return;
    }
    pop_redundant_branch(e, label);
    e->state->has_last_cmp = false;
    em_regcache_clear(e);
    *t = (Target){.pc = em_pc(e), .placed = true};
}

void em_jump(EmFn *e, int label) {
    if (in_pieces(e)) {
        af_jump(e->state->async, label);
        return;
    }
    if (!target(e, label)) return;
    record_jump(e, JUMP_B, label, 0x14000000u, true);
}

/* Unconditional jump that must never be elided by fallthrough branch popping
 * (e.g., dense jump-table slots). */
void em_jump_fixed(EmFn *e, int label) {
    if (in_pieces(e)) {
        af_jump(e->state->async, label);
        return;
    }
    if (!target(e, label)) return;
    record_jump(e, JUMP_B, label, 0x14000000u, false);
}

/* Direct CBZ/CBNZ for intra-function targets; falls back to an inverted
 * skip + B only when a backward target is already outside signed 19-bit range. */
void em_jump_zero(EmFn *e, int reg, bool is64, bool if_zero, int label) {
    if ((unsigned)reg > 31 || reg == 18) {
        branch_error(e, "invalid register in compare and branch");
        return;
    }
    if (in_pieces(e)) {
        if (reg != 31) af_branch_zero(e->state->async, reg, is64, if_zero, label);
        else if (if_zero) af_jump(e->state->async, label);
        return;
    }
    if (reg == 31) {
        if (if_zero) em_jump(e, label);
        return;
    }
    Target *t = target(e, label);
    if (!t) return;
    uint32_t word = (is64 ? 0xb4000000u : 0x34000000u) | (if_zero ? 0u : 0x01000000u) | (uint32_t)reg;
    if (t->placed && !fits_signed((int64_t)t->pc - (int64_t)em_pc(e), 19)) {
        emit_trampoline_pair(e, (word ^ 0x01000000u) | (2u << 5), label);
        return;
    }
    record_jump(e, JUMP_CB, label, word, true);
}

void em_jump_cond(EmFn *e, uint32_t cond, int label) {
    if (cond > 15) {
        branch_error(e, "invalid branch condition");
        return;
    }
    if (in_pieces(e) && cond < 14) {
        af_branch_cond(e->state->async, cond, label);
        return;
    }
    if (cond >= 14) {
        em_jump(e, label);
        return;
    }
    Target *t = target(e, label);
    if (!t) return;
    uint32_t word = 0x54000000u | cond;
    if (t->placed && !fits_signed((int64_t)t->pc - (int64_t)em_pc(e), 19)) {
        emit_trampoline_pair(e, 0x54000000u | (2u << 5) | (cond ^ 1u), label);
        return;
    }
    record_jump(e, JUMP_BCOND, label, word, true);
}

void em_jump_bit(EmFn *e, int reg, uint32_t bit, bool if_zero, int label) {
    if ((unsigned)reg > 31 || reg == 18 || bit >= 64) {
        branch_error(e, "invalid register or bit in test and branch");
        return;
    }
    if (in_pieces(e)) {
        em_word(e, 0xd3400010u | bit << 16 | bit << 10 | (uint32_t)reg << 5);      /* ubfx x16, reg, #bit, #1 */
        af_branch_zero(e->state->async, 16, true, if_zero, label);
        return;
    }
    Target *t = target(e, label);
    if (!t) return;
    uint32_t word = (if_zero ? 0x36000000u : 0x37000000u) | ((bit & 32u) << 26) |
                    ((bit & 31u) << 19) | (uint32_t)reg;
    bool use_trampoline = t->placed
        ? !fits_signed((int64_t)t->pc - (int64_t)em_pc(e), 14)
        : !tb_forward_ok(e);
    if (use_trampoline) {
        emit_trampoline_pair(e, (word ^ 0x01000000u) | (2u << 5), label);
        return;
    }
    record_jump(e, JUMP_TB, label, word, true);
}

static void patch_tb(MeBuilder *m, int si, size_t at, size_t to) {
    MeSec *s = me_section(m, si);
    if (!s || s->is_zerofill || !s->data || at > s->len || s->len - at < 4 ||
        s->len > s->cap || to > s->len || ((at | to) & 3)) {
        me_fail(m, "invalid branch offset");
        return;
    }
    int64_t words = ((int64_t)to - (int64_t)at) / 4;
    if (words < -(1 << 13) || words >= (1 << 13)) {
        me_fail(m, "branch out of range");
        return;
    }
    uint32_t insn;
    memcpy(&insn, s->data + at, 4);
    insn = (insn & 0xFFF8001Fu) | (((uint32_t)words & 0x3FFFu) << 5);
    memcpy(s->data + at, &insn, 4);
}

static uint32_t emit_trampoline(EmFn *e, uint32_t target_pc) {
    uint32_t stub = em_pc(e);
    if (!fits_signed((int64_t)target_pc - (int64_t)stub, 26)) {
        one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, e->f->loc,
                   "local branch is outside the signed 26-bit instruction range");
        return 0;
    }
    em_word(e, 0x14000000u);
    if (em_ok(e)) me_patch_b(e->em->me, e->em->cg->secs.text, stub, target_pc);
    return stub;
}

static bool relax_is_unreloc_b(uint32_t w) { return (w & 0xfc000000u) == 0x14000000u; }
static bool relax_is_bcond(uint32_t w) { return (w & 0xff000010u) == 0x54000000u; }
static bool relax_is_cb(uint32_t w) { return (w & 0x7e000000u) == 0x34000000u; }
static bool relax_is_tb(uint32_t w) { return (w & 0x7e000000u) == 0x36000000u; }
static bool relax_is_adr(uint32_t w) { return (w & 0x9f000000u) == 0x10000000u; }

/* In-place ARM64 branch-range relaxation for functions where an end-of-function
 * trampoline is outside signed 14-bit (tbz/tbnz) or 19-bit (cbz/cbnz/b.cond)
 * range. Expands each unreachable conditional branch into:
 *   <inverted conditional branch> +8
 *   b <target>
 * and shifts labels, jump records, inline PC-relative instructions, relocations,
 * and local text symbols in a single mapped pass. */
static bool relax_out_of_range_branches(EmFn *e, struct EmBranches *b) {
    if (!b || !b->jumps.count || e->em->debug) return true;
    MeBuilder *m = e->em->me;
    int text = e->em->cg->secs.text;
    MeSec *section = me_section(m, text);
    if (!section || !section->data || section->len < 4u || (section->len & 3u)) return true;

    uint32_t end_pc = (uint32_t)section->len;
    uint32_t base_pc = end_pc;
    bool need_relax = false;
    uint32_t fast_tramp_bytes = 0u;
    for (uint32_t i = 0; i < b->jumps.count; ++i) {
        Jump jump = b->jumps.items[i];
        if (jump.at < base_pc) base_pc = jump.at;
        if (jump.label >= b->targets.count || !b->targets.items[jump.label].placed) continue;
        uint32_t tpc = b->targets.items[jump.label].pc;
        if (tpc < base_pc) base_pc = tpc;
        if (jump.kind == JUMP_B) continue;
        unsigned bits = jump.kind == JUMP_TB ? 14u : 19u;
        int64_t bytes = (int64_t)tpc - (int64_t)jump.at;
        if (fits_signed(bytes, bits)) continue;
        int64_t end_bytes = (int64_t)end_pc + (int64_t)fast_tramp_bytes - (int64_t)jump.at;
        if (fits_signed(end_bytes, bits)) {
            fast_tramp_bytes += 4u;
            continue;
        }
        need_relax = true;
    }
    if (!need_relax) return true;
    if (base_pc >= end_pc || ((base_pc | end_pc) & 3u)) return true;

    uint32_t nw = (end_pc - base_pc) / 4u;
    const uint32_t *code = (const uint32_t *)(section->data + base_pc);
    Arena *scratch = e->cx->scratch;

    int32_t *jump_at_w = ONE_NEW_N(scratch, int32_t, nw);
    bool *has_reloc = ONE_NEW_N(scratch, bool, nw);
    bool *expand = ONE_NEW_N(scratch, bool, nw);
    uint32_t *old_to_new_w = ONE_NEW_N(scratch, uint32_t, nw + 1u);
    for (uint32_t p = 0; p < nw; ++p) jump_at_w[p] = -1;
    memset(has_reloc, 0, sizeof(bool) * nw);
    memset(expand, 0, sizeof(bool) * nw);

    for (uint32_t i = 0; i < b->jumps.count; ++i) {
        uint32_t at = b->jumps.items[i].at;
        if (at < base_pc || at >= end_pc || ((at - base_pc) & 3u)) return true;
        uint32_t w = (at - base_pc) / 4u;
        if (jump_at_w[w] >= 0) return true;
        jump_at_w[w] = (int32_t)i;
    }
    for (size_t r = 0; r < section->nrels; ++r) {
        uint32_t addr = (uint32_t)section->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        if (section->rels[r].r_length != 2 || (addr & 3u) != 0u) return true;
        uint32_t w = (addr - base_pc) / 4u;
        if (jump_at_w[w] >= 0) return true;
        has_reloc[w] = true;
    }

    uint32_t new_nw = nw;
    bool changed = true;
    uint32_t expand_count = 0u;
    while (changed) {
        changed = false;
        uint32_t cursor = 0u;
        for (uint32_t p = 0; p < nw; ++p) {
            old_to_new_w[p] = cursor;
            cursor += expand[p] ? 2u : 1u;
        }
        old_to_new_w[nw] = cursor;
        new_nw = cursor;

        uint32_t tramp_bytes = 0u;
        for (uint32_t i = 0; i < b->jumps.count; ++i) {
            Jump jump = b->jumps.items[i];
            if (jump.kind == JUMP_B) continue;
            if (jump.label >= b->targets.count || !b->targets.items[jump.label].placed) continue;
            uint32_t tpc = b->targets.items[jump.label].pc;
            if (tpc < base_pc || tpc > end_pc) continue;
            uint32_t src_w = (jump.at - base_pc) / 4u;
            if (expand[src_w]) continue;
            uint32_t tgt_w = (tpc - base_pc) / 4u;
            unsigned bits = jump.kind == JUMP_TB ? 14u : 19u;
            int64_t dist = ((int64_t)old_to_new_w[tgt_w] - (int64_t)old_to_new_w[src_w]) * 4;
            if (fits_signed(dist, bits)) continue;
            int64_t end_dist = ((int64_t)new_nw - (int64_t)old_to_new_w[src_w]) * 4 + (int64_t)tramp_bytes;
            if (fits_signed(end_dist, bits)) {
                tramp_bytes += 4u;
                continue;
            }
            expand[src_w] = true;
            expand_count++;
            changed = true;
        }
    }
    if (!expand_count) return true;

    /* Verify inline PC-relative instructions and reloc targets stay valid before mutating. */
    for (uint32_t p = 0; p < nw; ++p) {
        if (jump_at_w[p] >= 0 || has_reloc[p]) continue;
        uint32_t w = code[p];
        int64_t delta = 0;
        unsigned bits = 0;
        bool is_adr = false;
        if (relax_is_unreloc_b(w)) {
            delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
            bits = 26u;
        } else if (relax_is_bcond(w) || relax_is_cb(w)) {
            delta = (int64_t)((int32_t)(w << 8) >> 13) * 4;
            bits = 19u;
        } else if (relax_is_tb(w)) {
            delta = (int64_t)((int32_t)(w << 13) >> 18) * 4;
            bits = 14u;
        } else if (relax_is_adr(w)) {
            int64_t imm = (int64_t)((((w >> 5) & 0x7ffffu) << 2) | ((w >> 29) & 3u));
            if (imm & (INT64_C(1) << 20)) imm -= (INT64_C(1) << 21);
            delta = imm;
            is_adr = true;
        } else {
            continue;
        }
        int64_t dest_bytes = (int64_t)p * 4 + delta;
        if (dest_bytes < 0 || (dest_bytes & 3) != 0 || dest_bytes > (int64_t)nw * 4) return true;
        uint32_t dest_w = (uint32_t)dest_bytes / 4u;
        int64_t new_delta = ((int64_t)old_to_new_w[dest_w] - (int64_t)old_to_new_w[p]) * 4;
        if (new_delta == delta) continue;
        if (is_adr) {
            if (new_delta < -(INT64_C(1) << 20) || new_delta >= (INT64_C(1) << 20)) return true;
        } else if (!fits_signed(new_delta, bits)) {
            return true;
        }
    }

    uint32_t *new_code = ONE_NEW_N(scratch, uint32_t, new_nw);
    uint32_t dst = 0u;
    for (uint32_t p = 0; p < nw; ++p) {
        uint32_t w = code[p];
        if (expand[p]) {
            uint8_t kind = b->jumps.items[jump_at_w[p]].kind;
            uint32_t skip = 0u;
            if (kind == JUMP_TB) skip = ((w ^ 0x01000000u) & 0xfff8001fu) | (2u << 5);
            else if (kind == JUMP_CB) skip = ((w ^ 0x01000000u) & 0xff00001fu) | (2u << 5);
            else skip = 0x54000040u | ((w & 0xfu) ^ 1u);
            new_code[dst++] = skip;
            new_code[dst++] = 0x14000000u;
            continue;
        }
        if (jump_at_w[p] < 0 && !has_reloc[p]) {
            if (relax_is_unreloc_b(w)) {
                int64_t delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
                uint32_t dest_w = (uint32_t)((int64_t)p * 4 + delta) / 4u;
                int64_t nd = ((int64_t)old_to_new_w[dest_w] - (int64_t)dst) * 4;
                w = (w & 0xfc000000u) | ((uint32_t)(nd / 4) & 0x03ffffffu);
            } else if (relax_is_bcond(w) || relax_is_cb(w)) {
                int64_t delta = (int64_t)((int32_t)(w << 8) >> 13) * 4;
                uint32_t dest_w = (uint32_t)((int64_t)p * 4 + delta) / 4u;
                int64_t nd = ((int64_t)old_to_new_w[dest_w] - (int64_t)dst) * 4;
                w = (w & 0xff00001fu) | (((uint32_t)(nd / 4) & 0x7ffffu) << 5);
            } else if (relax_is_tb(w)) {
                int64_t delta = (int64_t)((int32_t)(w << 13) >> 18) * 4;
                uint32_t dest_w = (uint32_t)((int64_t)p * 4 + delta) / 4u;
                int64_t nd = ((int64_t)old_to_new_w[dest_w] - (int64_t)dst) * 4;
                w = (w & 0xfff8001fu) | (((uint32_t)(nd / 4) & 0x3fffu) << 5);
            } else if (relax_is_adr(w)) {
                int64_t imm = (int64_t)((((w >> 5) & 0x7ffffu) << 2) | ((w >> 29) & 3u));
                if (imm & (INT64_C(1) << 20)) imm -= (INT64_C(1) << 21);
                uint32_t dest_w = (uint32_t)((int64_t)p * 4 + imm) / 4u;
                int64_t nd = ((int64_t)old_to_new_w[dest_w] - (int64_t)dst) * 4;
                uint32_t u = (uint32_t)nd & 0x1fffffu;
                w = (w & 0x9f00001fu) | ((u & 3u) << 29) | (((u >> 2) & 0x7ffffu) << 5);
            }
        }
        new_code[dst++] = w;
    }

    for (uint32_t k = 0; k < expand_count; ++k) me_emit_u32(m, text, 0xd503201fu);
    if (!me_ok(m)) return branch_error(e, "cannot grow text section for branch relaxation");
    section = me_section(m, text);
    if (!section || !section->data || section->len < (size_t)base_pc + (size_t)new_nw * 4u)
        return branch_error(e, "missing text section after branch relaxation");

    for (uint32_t i = 0; i < b->targets.count; ++i) {
        if (!b->targets.items[i].placed) continue;
        uint32_t pc = b->targets.items[i].pc;
        if (pc < base_pc || pc > end_pc) continue;
        b->targets.items[i].pc = base_pc + old_to_new_w[(pc - base_pc) / 4u] * 4u;
    }
    for (uint32_t i = 0; i < b->jumps.count; ++i) {
        uint32_t old_w = (b->jumps.items[i].at - base_pc) / 4u;
        uint32_t new_w = old_to_new_w[old_w];
        if (expand[old_w]) {
            b->jumps.items[i].at = base_pc + (new_w + 1u) * 4u;
            b->jumps.items[i].kind = JUMP_B;
        } else {
            b->jumps.items[i].at = base_pc + new_w * 4u;
        }
    }
    for (size_t r = 0; r < section->nrels; ++r) {
        uint32_t addr = (uint32_t)section->rels[r].r_address;
        if (addr < base_pc || addr >= end_pc) continue;
        section->rels[r].r_address = (int32_t)(base_pc + old_to_new_w[(addr - base_pc) / 4u] * 4u);
    }
    for (size_t s = 0; s < m->nsyms; ++s) {
        MeSym *sym = &m->syms[s];
        if (sym->sec_idx != text) continue;
        if (sym->sec_off < base_pc || sym->sec_off > end_pc) continue;
        sym->sec_off = (uint64_t)base_pc + (uint64_t)old_to_new_w[(uint32_t)(sym->sec_off - base_pc) / 4u] * 4u;
    }
    memcpy(section->data + base_pc, new_code, (size_t)new_nw * 4u);
    return em_ok(e);
}

bool em_patch_branches(EmFn *e) {
    struct EmBranches *b = e->state->branches;
    if (!em_ok(e)) return false;
    if (!b) return true;
    /* Emit shared cold trap stub at the end of the function before optimization/patching. */
    if (b->has_cold_trap && !in_pieces(e)) {
        b->has_cold_trap = false;
        em_place(e, b->cold_trap_label);
        em_word(e, 0xd4200020u); /* brk #1 */
    }
    /* Post-emission peephole, if-conversion, latency scheduling, and hot/cold block placement. */
    if (!em_sched_optimize(e, b->targets.items, b->targets.count, b->jumps.items, &b->jumps.count))
        return false;
    if (!relax_out_of_range_branches(e, b)) return false;
    MeBuilder *m = e->em->me;
    int text = e->em->cg->secs.text;
    MeSec *section = me_section(m, text);
    if (!section) return branch_error(e, "missing text section");
    uint32_t original_count = b->jumps.count;
    for (uint32_t i = 0; i < original_count; ++i) {
        Jump jump = b->jumps.items[i];
        Target t = b->targets.items[jump.label];
        if (!t.placed || t.pc >= section->len)
            return branch_error(e, "branch target is not an instruction");
        int64_t bytes = (int64_t)t.pc - (int64_t)jump.at;
        if (jump.kind == JUMP_B) {
            if (!fits_signed(bytes, 26))
                return one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, e->f->loc,
                                  "local branch is outside the signed 26-bit instruction range");
            me_patch_b(m, text, jump.at, t.pc);
        } else {
            unsigned bits = jump.kind == JUMP_TB ? 14u : 19u;
            uint32_t dest = t.pc;
            if (!fits_signed(bytes, bits)) {
                dest = emit_trampoline(e, t.pc);
                if (!em_ok(e)) return false;
                if (!fits_signed((int64_t)dest - (int64_t)jump.at, bits))
                    return one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, e->f->loc,
                                      jump.kind == JUMP_TB
                                          ? "test-bit branch is outside the signed 14-bit instruction range"
                                          : "conditional branch is outside the signed 19-bit instruction range");
                section = me_section(m, text);
            }
            if (jump.kind == JUMP_BCOND) me_patch_bcond(m, text, jump.at, dest);
            else if (jump.kind == JUMP_CB) me_patch_cb(m, text, jump.at, dest);
            else patch_tb(m, text, jump.at, dest);
        }
        if (!me_ok(m)) return branch_error(e, "cannot patch local branch");
        section = me_section(m, text);
    }
    return em_ok(e);
}

static uint64_t edge_bytes(uint32_t size) {
    return ((uint64_t)size + 15u) & ~UINT64_C(15);
}

typedef struct EmFpRegMove {
    uint8_t dst, src, size;
} EmFpRegMove;

static void emit_fp_parallel_moves(EmFn *e, EmFpRegMove *moves, uint32_t count) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (moves[i].dst != moves[i].src) moves[n++] = moves[i];
    if (!n) return;
    while (n > 0) {
        uint32_t pick = n;
        for (uint32_t i = 0; i < n; ++i) {
            bool clobbers = false;
            for (uint32_t j = 0; j < n; ++j) {
                if (i != j && moves[j].src == moves[i].dst) { clobbers = true; break; }
            }
            if (!clobbers) { pick = i; break; }
        }
        if (pick < n) {
            em_regalloc_fmov(e, moves[pick].dst, moves[pick].src, moves[pick].size);
            moves[pick] = moves[--n];
        } else {
            /* d0 is never assigned by em_fp_regalloc_plan (pool is d3..d7, d8..d15, d16..d31). */
            uint8_t saved = moves[0].dst;
            uint32_t save_sz = moves[0].size == 8 ? 8u : 4u;
            for (uint32_t j = 0; j < n; ++j)
                if (moves[j].size == 8) { save_sz = 8u; break; }
            em_regalloc_fmov(e, 0, saved, save_sz);
            for (uint32_t j = 0; j < n; ++j)
                if (moves[j].src == saved) moves[j].src = 0;
        }
    }
}

static bool edge_has_copies(const EmFn *e, const IrInst *term, uint32_t index) {
    if (index >= term->at.succ_count) return true;
    const IrSucc *s = &term->at.succs[index];
    const IrBlock *to = s->block;
    if (!to || to->id >= e->f->block_count || s->count > to->params.count ||
        (uint64_t)s->first + s->count > term->operand_count)
        return true;
    if (s->count != to->params.count) return true;
    for (uint32_t i = 0; i < s->count; ++i) {
        const IrValue *dst = to->params.items[i];
        const IrValue *src = term->operands[s->first + i];
        const EmHome *d = &e->homes[dst->id];
        if (d->kind != EM_HOME_NONE && src != dst) {
            int dr = em_reg_of(e, dst), sr = em_reg_of(e, src);
            if (dr && sr && dr == sr) continue;
            int dfr = em_fp_reg_of(e, dst), sfr = em_fp_reg_of(e, src);
            if (dfr && sfr && dfr == sfr) continue;
            return true;
        }
    }
    return false;
}

static bool parse_int_lit_u64(const IrValue *v, uint64_t *out);

static bool remat_const_scalar(const EmFn *e, const IrValue *v, uint32_t size, uint64_t *out) {
    if (!v || v->is_addr || !v->def || size == 0 || size > 8u) return false;
    uint64_t val_mask = size >= 8u ? UINT64_MAX : (UINT64_C(1) << (size * 8u)) - 1u;
    if (v->def->op == IR_INTEGER_LITERAL_OP) {
        uint64_t cv = 0;
        if (!parse_int_lit_u64(v, &cv)) return false;
        *out = cv & val_mask;
        return true;
    }
    if (v->def->op == IR_ENUM_OP && v->def->operand_count == 0 && v->def->at.decl) {
        const TlEnum *en = tl_enum(e->cx, v->ty, e->f->generics);
        const TlInfo *info = en ? tl_info(e->cx, v->ty, e->f->generics) : NULL;
        if (!en || !info || !info->is.known || !info->fixed || info->size != size) return false;
        const TlCase *c = NULL;
        for (uint32_t i = 0; i < en->case_count; ++i) {
            if (en->cases[i].decl == v->def->at.decl) { c = &en->cases[i]; break; }
        }
        if (!c) return false;
        uint64_t val = 0;
        for (uint32_t k = 0; k < c->bit_count; ++k) {
            const TlBits *b = &c->bits[k];
            if (b->offset + b->size > size) return false;
            uint64_t all = b->size == 8u ? UINT64_MAX : (UINT64_C(1) << (b->size * 8u)) - 1u;
            uint64_t m = (b->mask & all) << (b->offset * 8u);
            uint64_t bv = (b->value & b->mask & all) << (b->offset * 8u);
            val = (val & ~m) | bv;
        }
        *out = val & val_mask;
        return true;
    }
    return false;
}

/* Each edge runs in isolation. Snapshot all sources before writing even
 * one parameter, including when an address is itself the value moved. */
static bool emit_result_edge(EmFn *e, const IrInst *term, uint32_t index,
                             const AbiResults *results, EmMem value, bool can_fallthrough) {
    if (index >= term->at.succ_count) return branch_error(e, "missing successor");
    const IrSucc *s = &term->at.succs[index];
    const IrBlock *to = s->block;
    if (!to || to->id >= e->f->block_count || s->count > to->params.count ||
        (uint64_t)s->first + s->count > term->operand_count)
        return branch_error(e, "invalid successor operands");
    uint32_t first = to->params.count - s->count;
    if (results && results->count != first)
        return branch_error(e, "implicit result count mismatch");
    uint64_t bytes = 0;
    bool has_slot_dst = false;
    bool has_reg_edge = false;
    for (uint32_t i = 0; i < s->count; ++i) {
        const IrValue *dst = to->params.items[first + i];
        const IrValue *src = term->operands[s->first + i];
        const EmHome *d = &e->homes[dst->id], *a = &e->homes[src->id];
        if (d->kind == EM_HOME_NONE || src == dst) continue;
        if (d->kind != EM_HOME_SLOT || src->is_addr != dst->is_addr || a->kind == EM_HOME_NONE ||
            (a->kind == EM_HOME_FRAME_ADDR ? !src->is_addr || d->size != 8 : a->size != d->size))
            return branch_error(e, "incompatible edge homes");
        int dr = em_reg_of(e, dst), sr = em_reg_of(e, src);
        int dfr = em_fp_reg_of(e, dst), sfr = em_fp_reg_of(e, src);
        uint64_t cval = 0;
        if (dr && !sr && !sfr && remat_const_scalar(e, src, d->size, &cval)) {
            has_reg_edge = true;
            continue;
        }
        if (dr && sr) {
            has_reg_edge = true;
            continue;
        }
        if (dfr && sfr) {
            has_reg_edge = true;
            continue;
        }
        if ((dr && sfr) || (dfr && sr)) {
            has_reg_edge = true;
            has_slot_dst = true;
            bytes += edge_bytes(d->size);
            continue;
        }
        if (dr || sr || dfr || sfr) {
            has_reg_edge = true;
            if (!dr && !dfr) has_slot_dst = true;
            bytes += edge_bytes(d->size);
        } else {
            has_slot_dst = true;
            bytes += edge_bytes(d->size);
        }
    }
    if (bytes > UINT32_MAX) return branch_error(e, "edge scratch size overflow");
    if (has_reg_edge) {
        uint32_t gp_move_count = 0, fp_move_count = 0;
        EmRegMove *gp_moves = ONE_NEW_N(e->cx->scratch, EmRegMove, s->count + 1u);
        EmFpRegMove *fp_moves = ONE_NEW_N(e->cx->scratch, EmFpRegMove, s->count + 1u);
        uint32_t mark = e->state->scratch_used;
        EmMem saved = (has_slot_dst && bytes) ? em_scratch(e, (uint32_t)bytes, 16) : (EmMem){0};
        /* Phase 1: snapshot all slot destinations (slot->slot, reg->slot), mixed GP<->FP,
         * and slot->reg if any slot is written. */
        if (has_slot_dst && bytes) {
            uint32_t offset = 0;
            for (uint32_t i = 0; i < s->count; ++i) {
                const IrValue *dst = to->params.items[first + i];
                const IrValue *src = term->operands[s->first + i];
                const EmHome *d = &e->homes[dst->id];
                if (d->kind == EM_HOME_NONE || src == dst) continue;
                int dr = em_reg_of(e, dst), sr = em_reg_of(e, src);
                int dfr = em_fp_reg_of(e, dst), sfr = em_fp_reg_of(e, src);
                uint64_t cval = 0;
                if ((dr && sr) || (dfr && sfr)) continue;
                if (dr && !sr && !sfr && remat_const_scalar(e, src, d->size, &cval)) continue;
                EmMem tmp = em_at(saved, offset);
                if (sr) em_store(e, sr, tmp, d->size);
                else if (sfr) em_store_fp(e, sfr, tmp, d->size);
                else if (e->homes[src->id].kind == EM_HOME_FRAME_ADDR) {
                    em_get_addr(e, 9, src);
                    em_store(e, 9, tmp, 8);
                } else em_copy_bytes(e, tmp, em_home(e, src), d->size);
                offset += (uint32_t)edge_bytes(d->size);
            }
        }
        /* Phase 2: parallel reg->reg moves (GP uses x14, FP uses d0 to break cycles). */
        for (uint32_t i = 0; i < s->count; ++i) {
            const IrValue *dst = to->params.items[first + i];
            const IrValue *src = term->operands[s->first + i];
            const EmHome *d = &e->homes[dst->id];
            if (d->kind == EM_HOME_NONE || src == dst) continue;
            int dr = em_reg_of(e, dst), sr = em_reg_of(e, src);
            int dfr = em_fp_reg_of(e, dst), sfr = em_fp_reg_of(e, src);
            if (dr && sr) {
                if (dr != sr) gp_moves[gp_move_count++] = (EmRegMove){(uint8_t)dr, (uint8_t)sr};
            } else if (dfr && sfr) {
                if (dfr != sfr) fp_moves[fp_move_count++] = (EmFpRegMove){(uint8_t)dfr, (uint8_t)sfr, (uint8_t)d->size};
            }
        }
        if (gp_move_count) em_regalloc_parallel_moves(e, gp_moves, gp_move_count);
        if (fp_move_count) emit_fp_parallel_moves(e, fp_moves, fp_move_count);
        /* Phase 3: commit staged writes to slot destinations, rematerialize constant scalars
         * directly into GP registers, and load slot->reg destinations. */
        uint32_t offset = 0;
        for (uint32_t i = 0; i < s->count && em_ok(e); ++i) {
            const IrValue *dst = to->params.items[first + i];
            const IrValue *src = term->operands[s->first + i];
            const EmHome *d = &e->homes[dst->id];
            if (d->kind == EM_HOME_NONE || src == dst) continue;
            int dr = em_reg_of(e, dst), sr = em_reg_of(e, src);
            int dfr = em_fp_reg_of(e, dst), sfr = em_fp_reg_of(e, src);
            uint64_t cval = 0;
            if ((dr && sr) || (dfr && sfr)) continue;
            if (dr && !sr && !sfr && remat_const_scalar(e, src, d->size, &cval)) {
                em_const(e, dr, cval);
                continue;
            }
            if (has_slot_dst && bytes) {
                EmMem tmp = em_at(saved, offset);
                if (dr) em_load(e, dr, tmp, d->size);
                else if (dfr) em_load_fp(e, dfr, tmp, d->size);
                else em_copy_bytes(e, em_home(e, dst), tmp, d->size);
                offset += (uint32_t)edge_bytes(d->size);
            } else if (dr) {
                if (e->homes[src->id].kind == EM_HOME_FRAME_ADDR) em_get_addr(e, dr, src);
                else em_load(e, dr, em_home(e, src), d->size);
            } else if (dfr) {
                em_load_fp(e, dfr, em_home(e, src), d->size);
            }
        }
        if (has_slot_dst && bytes) e->state->scratch_used = mark;
        if (!em_ok(e)) return false;
    } else if (bytes) {
        uint32_t mark = e->state->scratch_used;
        EmMem saved = em_scratch(e, (uint32_t)bytes, 16);
        for (unsigned pass = 0; pass < 2 && em_ok(e); ++pass) {
            uint32_t offset = 0;
            for (uint32_t i = 0; i < s->count; ++i) {
                const IrValue *dst = to->params.items[first + i];
                const IrValue *src = term->operands[s->first + i];
                const EmHome *d = &e->homes[dst->id];
                if (d->kind == EM_HOME_NONE || src == dst) continue;
                EmMem tmp = em_at(saved, offset);
                if (pass) em_copy_bytes(e, em_home(e, dst), tmp, d->size);
                else if (e->homes[src->id].kind == EM_HOME_FRAME_ADDR) {
                    em_get_addr(e, 9, src);
                    em_store(e, 9, tmp, 8);
                } else em_copy_bytes(e, tmp, em_home(e, src), d->size);
                offset += (uint32_t)edge_bytes(d->size);
            }
        }
        e->state->scratch_used = mark;
        if (!em_ok(e)) return false;
    }
    /* Install staged call results after the move. A backedge may
     * forward the old contents of an implicit destination. */
    if (results) {
        for (uint32_t i = 0; i < first; ++i) {
            const AbiResult *slice = results->slots + i;
            IrValue *v = to->params.items[i];
            if (e->homes[v->id].size != slice->size)
                return branch_error(e, "implicit result size mismatch");
            em_copy_bytes(e, em_home(e, v), em_at(value, slice->offset), slice->size);
        }
    }
    if (!in_pieces(e) && can_fallthrough && !term->next && to == next_block(e, term->block))
        return em_ok(e);
    em_jump(e, e->labels[to->id]);
    return em_ok(e);
}

bool em_result_edge(EmFn *e, const IrInst *term, uint32_t index,
                    const AbiResults *results, EmMem value) {
    return emit_result_edge(e, term, index, results, value, false);
}

bool em_edge(EmFn *e, const IrInst *term, uint32_t index) {
    return emit_result_edge(e, term, index, NULL, (EmMem){0}, false);
}

bool em_op_br(EmFn *e, const IrInst *i) {
    return emit_result_edge(e, i, 0, NULL, (EmMem){0}, true);
}

static int cond_reg(EmFn *e, const IrValue *v) {
    int r = em_reg_of(e, v);
    if (r) return r;
    em_get(e, 9, v);
    return 9;
}

static bool try_fuse_last_cmp(EmFn *e, const IrInst *i, uint32_t *cond_out, uint8_t *cbz_reg_out) {
    EmFnState *st = e->state;
    bool ok = !in_pieces(e) && st->has_last_cmp && i->prev && i->operand_count >= 1 &&
              i->operands[0] == st->last_cmp_val && i->operands[0]->uses == 1;
    uint32_t cset_pc = st->last_cmp_cset_pc;
    uint32_t cmp_pc = st->last_cmp_pc;
    uint32_t nrels = st->last_cmp_nrels;
    uint32_t cond = st->last_cmp_cond;
    uint8_t cbz_reg = st->last_cmp_cbz_reg;
    st->has_last_cmp = false;
    if (!ok) return false;
    MeSec *section = me_section(e->em->me, e->em->cg->secs.text);
    if (!section || section->len != (size_t)cset_pc + 4 || (uint32_t)section->nrels != nrels)
        return false;
    if (cset_pc == cmp_pc && cbz_reg == 31u) {
        /* fcmp skipped emitting cset; flags are already live at section->len. */
        *cbz_reg_out = 31u;
    } else if (cbz_reg != 31u && cmp_pc + 4 == cset_pc) {
        section->len = cmp_pc;
        *cbz_reg_out = cbz_reg;
    } else {
        section->len = cset_pc;
        *cbz_reg_out = 31u;
    }
    em_regcache_clear(e);
    *cond_out = cond;
    return true;
}

static void emit_fused_branch(EmFn *e, uint32_t cond, uint8_t cbz_reg, bool take_if_true, int label) {
    if (cbz_reg != 31u) {
        bool if_zero = take_if_true ? (cond == 0 /* A_EQ */) : (cond == 1 /* A_NE */);
        em_jump_zero(e, (int)cbz_reg, true, if_zero, label);
    } else {
        em_jump_cond(e, take_if_true ? cond : (cond ^ 1u), label);
    }
}

bool em_op_cond_br(EmFn *e, const IrInst *i) {
    uint32_t fcond = 0;
    uint8_t fcbz = 31u;
    bool fused = try_fuse_last_cmp(e, i, &fcond, &fcbz);
    if (!in_pieces(e) && i->at.succ_count >= 2 && i->at.succs && e->labels) {
        const IrBlock *tbb = i->at.succs[0].block;
        const IrBlock *fbb = i->at.succs[1].block;
        if (tbb && fbb && tbb->id < e->f->block_count && fbb->id < e->f->block_count) {
            const IrBlock *next = !i->next ? next_block(e, i->block) : NULL;
            bool t_empty = !edge_has_copies(e, i, 0);
            bool f_empty = !edge_has_copies(e, i, 1);
            if (t_empty && f_empty) {
                if (tbb == fbb) {
                    if (tbb != next) em_jump(e, e->labels[tbb->id]);
                    return em_ok(e);
                }
                if (fused) {
                    if (tbb == next) emit_fused_branch(e, fcond, fcbz, false, e->labels[fbb->id]);
                    else {
                        emit_fused_branch(e, fcond, fcbz, true, e->labels[tbb->id]);
                        if (fbb != next) em_jump(e, e->labels[fbb->id]);
                    }
                    return em_ok(e);
                }
                int cr = cond_reg(e, i->operands[0]);
                if (tbb == next) {
                    em_jump_bit(e, cr, 0, true, e->labels[fbb->id]);
                } else {
                    em_jump_bit(e, cr, 0, false, e->labels[tbb->id]);
                    if (fbb != next) em_jump(e, e->labels[fbb->id]);
                }
                return em_ok(e);
            }
            if (t_empty) {
                if (fused) emit_fused_branch(e, fcond, fcbz, true, e->labels[tbb->id]);
                else {
                    int cr = cond_reg(e, i->operands[0]);
                    em_jump_bit(e, cr, 0, false, e->labels[tbb->id]);
                }
                return emit_result_edge(e, i, 1, NULL, (EmMem){0}, true);
            }
            if (f_empty) {
                if (fused) emit_fused_branch(e, fcond, fcbz, false, e->labels[fbb->id]);
                else {
                    int cr = cond_reg(e, i->operands[0]);
                    em_jump_bit(e, cr, 0, true, e->labels[fbb->id]);
                }
                return emit_result_edge(e, i, 0, NULL, (EmMem){0}, true);
            }
            if (tbb == next) {
                int yes = em_label(e);
                if (fused) emit_fused_branch(e, fcond, fcbz, true, yes);
                else {
                    int cr = cond_reg(e, i->operands[0]);
                    em_jump_bit(e, cr, 0, false, yes);
                }
                if (!emit_result_edge(e, i, 1, NULL, (EmMem){0}, false)) return false;
                em_place(e, yes);
                return emit_result_edge(e, i, 0, NULL, (EmMem){0}, true);
            }
        }
    }
    int no = em_label(e);
    if (fused) emit_fused_branch(e, fcond, fcbz, false, no);
    else {
        int cr = cond_reg(e, i->operands[0]);
        em_jump_bit(e, cr, 0, true, no);
    }
    if (!emit_result_edge(e, i, 0, NULL, (EmMem){0}, false)) return false;
    em_place(e, no);
    return emit_result_edge(e, i, 1, NULL, (EmMem){0}, true);
}

typedef struct CaseEdge {
    uint64_t number;
    uint32_t index;
    int label;
    bool direct;
} CaseEdge;

static int compare_case(const void *lhs, const void *rhs) {
    uint64_t x = ((const CaseEdge *)lhs)->number, y = ((const CaseEdge *)rhs)->number;
    return (x > y) - (x < y);
}

static bool parse_int_lit_u64(const IrValue *v, uint64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP || v->is_addr) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    bool neg = false;
    uint32_t idx = 0;
    if (s.ptr[0] == '-') {
        neg = true;
        idx = 1;
        if (idx >= s.len) return false;
    }
    uint64_t val = 0;
    for (; idx < s.len; ++idx) {
        unsigned d = (unsigned)(s.ptr[idx] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    *out = neg ? (0u - val) : val;
    return true;
}

static bool switch_edge_const(const EmFn *e, const IrInst *sw, uint32_t edge_idx,
                              const IrBlock **join_out, uint64_t *val_out) {
    if (edge_idx >= sw->at.succ_count) return false;
    const IrSucc *s = &sw->at.succs[edge_idx];
    const IrBlock *to = s->block;
    if (!to || to->id >= e->f->block_count || s->count != to->params.count) return false;
    /* Direct edge: switch -> join(const) */
    if (s->count == 1u && to->params.count == 1u) {
        uint64_t cv = 0;
        if (parse_int_lit_u64(sw->operands[s->first], &cv)) {
            *join_out = to;
            *val_out = cv;
            return true;
        }
        return false;
    }
    /* One-hop constant trampoline block: switch -> stub() -> join(const) */
    if (s->count == 0u && to->params.count == 0u && to->first) {
        const IrInst *i0 = to->first;
        const IrInst *i1 = i0->next;
        if (i0->op == IR_INTEGER_LITERAL_OP && i1 && i1->op == IR_BR_OP && !i1->next &&
            i1->at.succ_count == 1u && i1->at.succs[0].count == 1u &&
            i1->operands[i1->at.succs[0].first] == i0->results[0]) {
            const IrBlock *j = i1->at.succs[0].block;
            uint64_t cv = 0;
            if (j && j->id < e->f->block_count && j->params.count == 1u &&
                parse_int_lit_u64(i0->results[0], &cv)) {
                *join_out = j;
                *val_out = cv;
                return true;
            }
        }
    }
    return false;
}

/* Compute dense table range [min_val, min_val + span - 1] (unsigned or signed wraparound). */
static bool compute_dense_range(const CaseEdge *edges, uint32_t count, unsigned bits,
                                uint64_t *min_out, uint32_t *span_out, bool *is32_out,
                                uint32_t min_cases, uint32_t max_span) {
    if (count < min_cases || bits < 8u) return false;
    uint64_t umin = edges[0].number, umax = edges[count - 1u].number;
    uint64_t uspan = umax - umin + 1u;
    if (uspan >= count && uspan <= max_span && (uint64_t)count * 2u >= uspan) {
        *min_out = umin;
        *span_out = (uint32_t)uspan;
        *is32_out = false;
        return true;
    }
    if (bits == 64u || bits == 32u) {
        /* Try signed order across 0 boundary (e.g. -4, -3, -2, -1, 0, 1, 2). */
        int64_t smin = INT64_MAX, smax = INT64_MIN;
        for (uint32_t j = 0; j < count; ++j) {
            int64_t sv = (bits == 32u) ? (int64_t)(int32_t)(uint32_t)edges[j].number
                                       : (int64_t)edges[j].number;
            if (sv < smin) smin = sv;
            if (sv > smax) smax = sv;
        }
        uint64_t sspan = (uint64_t)smax - (uint64_t)smin + 1u;
        if (sspan >= count && sspan <= max_span && (uint64_t)count * 2u >= sspan) {
            *min_out = (bits == 32u) ? (uint64_t)(uint32_t)(int32_t)smin : (uint64_t)smin;
            *span_out = (uint32_t)sspan;
            *is32_out = (bits == 32u);
            return true;
        }
    }
    return false;
}

static void emit_range_check(EmFn *e, uint64_t min_val, uint32_t span, bool is32, int miss) {
    /* On entry: selector is in x9 (zero-extended for < 64-bit).
     * On fallthrough: normalized index is in x9 (0 <= x9 < span). */
    if (min_val != 0u) {
        if (min_val < 4096u) {
            em_word(e, (is32 ? 0x51000129u : 0xd1000129u) | ((uint32_t)min_val << 10));
        } else if ((min_val & 0xfffu) == 0u && (min_val >> 12) < 4096u) {
            em_word(e, (is32 ? 0x51400129u : 0xd1400129u) | ((uint32_t)(min_val >> 12) << 10));
        } else {
            em_const(e, 10, min_val);
            em_word(e, is32 ? 0x4b0a0129u : 0xcb0a0129u); /* sub w9/x9, w9/x9, w10/x10 */
        }
    }
    uint32_t limit = span - 1u;
    if (limit < 4096u) {
        em_word(e, (is32 ? 0x7100013fu : 0xf100013fu) | (limit << 10));
    } else {
        em_const(e, 10, limit);
        em_word(e, is32 ? 0x6b0a013fu : 0xeb0a013fu);
    }
    em_jump_cond(e, 8u /* A_HI */, miss);
}

static bool try_emit_switch_lut(EmFn *e, const IrInst *i, const CaseEdge *edges,
                                uint32_t count, uint32_t other, unsigned bits) {
    if (in_pieces(e) || !e->labels || !e->cx || !e->cx->options ||
        e->cx->options->optimize == ONE_LEVEL_NONE)
        return false;
    uint64_t min_val = 0;
    uint32_t span = 0;
    bool is32 = false;
    if (!compute_dense_range(edges, count, bits, &min_val, &span, &is32, 4u, 256u))
        return false;

    const IrBlock *join = NULL;
    uint64_t def_val = 0;
    if (!switch_edge_const(e, i, other, &join, &def_val)) return false;
    if (!join || join->params.count != 1u || !join->params.items[0]) return false;
    const IrValue *dst = join->params.items[0];
    const EmHome *dh = &e->homes[dst->id];
    if (dst->is_addr || dh->kind != EM_HOME_SLOT ||
        (dh->size != 1u && dh->size != 2u && dh->size != 4u && dh->size != 8u))
        return false;
    uint64_t val_mask = dh->size >= 8u ? UINT64_MAX : (UINT64_C(1) << (dh->size * 8u)) - 1u;

    uint64_t *table = ONE_NEW_N(e->cx->scratch, uint64_t, span);
    uint64_t max_val = def_val & val_mask;
    for (uint32_t k = 0; k < span; ++k) table[k] = def_val & val_mask;
    for (uint32_t j = 0; j < count; ++j) {
        const IrBlock *ej = NULL;
        uint64_t ev = 0;
        if (!switch_edge_const(e, i, edges[j].index, &ej, &ev) || ej != join)
            return false;
        uint64_t off = is32 ? (uint64_t)((uint32_t)edges[j].number - (uint32_t)min_val)
                            : (edges[j].number - min_val);
        if (off >= span) return false;
        ev &= val_mask;
        table[off] = ev;
        if (ev > max_val) max_val = ev;
    }

    int dst_reg = em_reg_of(e, dst);
    int out_reg = dst_reg ? dst_reg : 10;

    /* Fast path: 0/1 bitmask lookup when span <= 64 (0 memory loads, 0 indirect branches!). */
    if (span <= 64u && max_val <= 1u) {
        uint64_t mask = 0;
        for (uint32_t k = 0; k < span; ++k)
            if (table[k]) mask |= UINT64_C(1) << k;
        if (min_val != 0u) {
            if (min_val < 4096u)
                em_word(e, (is32 ? 0x51000129u : 0xd1000129u) | ((uint32_t)min_val << 10));
            else {
                em_const(e, 10, min_val);
                em_word(e, is32 ? 0x4b0a0129u : 0xcb0a0129u);
            }
        }
        em_word(e, (is32 ? 0x7100013fu : 0xf100013fu) | ((span - 1u) << 10)); /* cmp w9/x9, #(span-1) */
        em_const(e, 11, mask);
        em_word(e, 0x9ac9256au); /* lsr x10, x11, x9 */
        em_word(e, 0x9240014au); /* and x10, x10, #1 */
        uint32_t def_r = (def_val & 1u) ? 12u : 31u;
        if (def_r == 12u) em_const(e, 12, 1u);
        em_word(e, 0x9a800140u | (def_r << 16) | (9u /* A_LS */ << 12) | (uint32_t)out_reg); /* csel out, x10, def_r, ls */
        if (!dst_reg) em_store(e, out_reg, em_home(e, dst), dh->size);
        if (!i->next && join == next_block(e, i->block)) return em_ok(e);
        em_jump(e, e->labels[join->id]);
        return em_ok(e);
    }

    /* General constant lookup table in __TEXT,__const (bounds-checked, safe default). */
    uint32_t elem_size = max_val <= 0xffu ? 1u : max_val <= 0xffffu ? 2u :
                         max_val <= 0xffffffffu ? 4u : 8u;
    uint32_t align_p2 = elem_size == 1u ? 0u : elem_size == 2u ? 1u : elem_size == 4u ? 2u : 3u;
    MeBuilder *me = e->em->me;
    int csec = me_sec(me, "__TEXT", "__const", align_p2, S_REGULAR);
    if (csec < 0) return false;
    me_align(me, csec, align_p2);
    struct EmBranches *b = e->state->branches;
    uint32_t lut_id = ++b->lut_seq;
    const char *lut_sym = one_printf(e->cx->scratch, "l_sw_lut_%s_%u",
                                     (e->f && e->f->symbol) ? e->f->symbol : "fn", lut_id);
    if (me_def_here(me, lut_sym, csec, false, false, false) < 0) return false;
    for (uint32_t k = 0; k < span; ++k) {
        if (elem_size == 1u) me_emit_u8(me, csec, (uint8_t)table[k]);
        else if (elem_size == 2u) me_emit_u16(me, csec, (uint16_t)table[k]);
        else if (elem_size == 4u) me_emit_u32(me, csec, (uint32_t)table[k]);
        else me_emit_u64(me, csec, table[k]);
    }
    if (!me_ok(me)) return false;

    int l_def = em_label(e);
    int l_done = em_label(e);
    emit_range_check(e, min_val, span, is32, l_def);
    me_emit_adr_sym(me, e->em->cg->secs.text, 11, lut_sym);
    em_regcache_clobber_reg(e, 11);
    if (elem_size == 1u) em_word(e, 0x38696960u | (uint32_t)out_reg);      /* ldrb w<out>, [x11, x9] */
    else if (elem_size == 2u) em_word(e, 0x78697960u | (uint32_t)out_reg); /* ldrh w<out>, [x11, x9, lsl #1] */
    else if (elem_size == 4u) em_word(e, 0xb8697960u | (uint32_t)out_reg); /* ldr  w<out>, [x11, x9, lsl #2] */
    else em_word(e, 0xf8697960u | (uint32_t)out_reg);                      /* ldr  x<out>, [x11, x9, lsl #3] */
    em_jump(e, l_done);
    em_place(e, l_def);
    em_const(e, out_reg, def_val & val_mask);
    em_place(e, l_done);
    if (!dst_reg) em_store(e, out_reg, em_home(e, dst), dh->size);
    if (!i->next && join == next_block(e, i->block)) return em_ok(e);
    em_jump(e, e->labels[join->id]);
    return em_ok(e);
}

static bool try_emit_switch_jump_table(EmFn *e, const CaseEdge *edges, uint32_t count,
                                       unsigned bits, int miss) {
    if (in_pieces(e) || !e->labels || !e->cx || !e->cx->options ||
        e->cx->options->optimize == ONE_LEVEL_NONE)
        return false;
    uint64_t min_val = 0;
    uint32_t span = 0;
    bool is32 = false;
    if (!compute_dense_range(edges, count, bits, &min_val, &span, &is32, 6u, 512u))
        return false;
    emit_range_check(e, min_val, span, is32, miss);
    /* Inline PC-relative branch sled: 0 relocations, 0 D-cache loads, execute-only safe. */
    em_word(e, 0x1000006au); /* adr x10, #12 */
    em_word(e, 0x8b09094au); /* add x10, x10, x9, lsl #2 */
    em_word(e, 0xd61f0140u); /* br  x10 */
    int *slots = ONE_NEW_N(e->cx->scratch, int, span);
    for (uint32_t k = 0; k < span; ++k) slots[k] = miss;
    for (uint32_t j = 0; j < count; ++j) {
        uint64_t off = is32 ? (uint64_t)((uint32_t)edges[j].number - (uint32_t)min_val)
                            : (edges[j].number - min_val);
        slots[off] = edges[j].label;
    }
    for (uint32_t k = 0; k < span; ++k) {
        record_jump(e, JUMP_B, slots[k], 0x14000000u, false);
    }
    return true;
}

static void match_case(EmFn *e, const CaseEdge *edge, bool need_flags) {
    if (!need_flags && edge->number == 0) {
        em_jump_zero(e, 9, true, true, edge->label);
        return;
    }
    if (edge->number < 4096)
        em_word(e, 0xf100013fu | (uint32_t)edge->number << 10); /* cmp x9, #imm */
    else {
        em_const(e, 10, edge->number);
        em_word(e, 0xeb0a013fu); /* cmp x9, x10 */
    }
    em_jump_cond(e, 0, edge->label);
}

/* The selector stays in x9 until an edge is taken. Each leaf ends
 * with a jump, so neither arm falls through into the other. */
static void match_range(EmFn *e, const CaseEdge *edges, uint32_t count, int other) {
    if (!em_ok(e)) return;
    if (count <= 4) {
        for (uint32_t j = 0; j < count; ++j) match_case(e, &edges[j], false);
        em_jump(e, other);
        return;
    }
    uint32_t mid = count / 2;
    int lower = em_label(e);
    match_case(e, &edges[mid], true);
    em_jump_cond(e, 3, lower); /* b.lo */
    match_range(e, edges + mid + 1, count - mid - 1, other);
    em_place(e, lower);
    match_range(e, edges, mid, other);
}

bool em_op_switch_value(EmFn *e, const IrInst *i) {
    if (ir_own_operands(i) != 1 || !i->at.case_count || !i->at.cases || !i->at.succs ||
        i->at.case_count != i->at.succ_count)
        return branch_error(e, "incomplete integer switch");
    const IrValue *v = i->operands[0];
    if (v->is_addr || !ty_is(v->ty, TY_BUILTIN)) return branch_error(e, "invalid integer switch type");
    StrView name = v->ty->as.builtin;
    unsigned bits = sv_eq_cstr(name, "Int1") ? 1 : sv_eq_cstr(name, "Int8") ? 8 :
                    sv_eq_cstr(name, "Int16") ? 16 : sv_eq_cstr(name, "Int32") ? 32 :
                    sv_eq_cstr(name, "Int64") || sv_eq_cstr(name, "Word") ? 64 : 0;
    if (!bits)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_CONTROL, i, "unknown integer switch width");
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_CONTROL, i->loc)) return false;
    uint64_t mask = UINT64_MAX >> (64 - bits);
    CaseEdge *edges = ONE_NEW_N(e->cx->scratch, CaseEdge, i->at.case_count);
    uint32_t count = 0, other = UINT32_MAX;
    for (uint32_t j = 0; j < i->at.case_count; ++j) {
        const IrCase *c = &i->at.cases[j];
        const IrBlock *dest = i->at.succs[j].block;
        if (!dest || dest->id >= e->f->block_count || i->at.succs[j].count != dest->params.count || c->decl)
            return branch_error(e, "invalid integer switch edge");
        if (c->is_default) {
            if (other != UINT32_MAX) return branch_error(e, "multiple switch defaults");
            other = j;
            continue;
        }
        uint64_t n = c->number;
        if (n > mask && (n | (mask >> 1)) != UINT64_MAX)
            return branch_error(e, "integer case is out of range");
        bool direct = !in_pieces(e) && e->labels && !edge_has_copies(e, i, j);
        edges[count++] = (CaseEdge){n & mask, j, direct ? e->labels[dest->id] : em_label(e), direct};
    }
    if (other == UINT32_MAX) return branch_error(e, "missing switch default");
    if (!count) return emit_result_edge(e, i, other, NULL, (EmMem){0}, true);
    qsort(edges, count, sizeof(*edges), compare_case);
    for (uint32_t j = 1; j < count; ++j)
        if (edges[j - 1].number == edges[j].number) return branch_error(e, "duplicate integer case");
    em_get(e, 9, v);
    if (bits == 1) em_word(e, 0x92400129u); /* and x9, x9, #1 */
    const IrBlock *other_dest = i->at.succs[other].block;
    bool other_direct = !in_pieces(e) && e->labels && !edge_has_copies(e, i, other);
    int miss = other_direct ? e->labels[other_dest->id] : em_label(e);
    if (count == 1 && edges[0].direct && other_direct && !in_pieces(e) && !i->next &&
        i->at.succs[edges[0].index].block == next_block(e, i->block)) {
        if (edges[0].number == 0) {
            em_jump_zero(e, 9, true, false, miss);
        } else {
            if (edges[0].number < 4096)
                em_word(e, 0xf100013fu | (uint32_t)edges[0].number << 10);
            else {
                em_const(e, 10, edges[0].number);
                em_word(e, 0xeb0a013fu);
            }
            em_jump_cond(e, 1, miss); /* b.ne miss */
        }
        return em_ok(e);
    }
    if (try_emit_switch_lut(e, i, edges, count, other, bits))
        return em_ok(e);
    uint32_t last_stub = UINT32_MAX;
    for (uint32_t j = 0; j < count; ++j)
        if (!edges[j].direct) last_stub = j;
    if (!try_emit_switch_jump_table(e, edges, count, bits, miss))
        match_range(e, edges, count, miss);
    if (!other_direct) {
        em_place(e, miss);
        if (!emit_result_edge(e, i, other, NULL, (EmMem){0}, last_stub == UINT32_MAX)) return false;
    }
    for (uint32_t j = 0; j < count; ++j) {
        if (edges[j].direct) continue;
        em_place(e, edges[j].label);
        if (!emit_result_edge(e, i, edges[j].index, NULL, (EmMem){0}, j == last_stub)) return false;
    }
    return em_ok(e);
}

int em_cold_trap_label(EmFn *e) {
    struct EmBranches *b = e->state->branches;
    if (!b->has_cold_trap) {
        b->cold_trap_label = em_label(e);
        b->has_cold_trap = true;
    }
    return b->cold_trap_label;
}

bool em_op_cond_fail(EmFn *e, const IrInst *i) {
    if (!in_pieces(e) && e->labels && e->f && e->f->blocks.count > 0 &&
        e->em && !e->em->debug && !e->em->dbg &&
        e->cx && e->cx->options && e->cx->options->optimize != ONE_LEVEL_NONE) {
        int trap = em_cold_trap_label(e);
        uint32_t fcond = 0;
        uint8_t fcbz = 31u;
        if (try_fuse_last_cmp(e, i, &fcond, &fcbz)) {
            emit_fused_branch(e, fcond, fcbz, true, trap);
            return em_ok(e);
        }
        int cr = cond_reg(e, i->operands[0]);
        em_jump_bit(e, cr, 0, false, trap);
        return em_ok(e);
    }
    int cr = cond_reg(e, i->operands[0]);
    em_word(e, 0x36000040u | (uint32_t)cr); /* tbz w<cr>, #0, +8 */
    em_word(e, 0xd4200020u); /* brk #1 */
    return em_ok(e);
}

bool em_op_unreachable(EmFn *e, const IrInst *i) {
    (void)i;
    if (in_pieces(e)) af_unreachable(e->state->async);
    else em_word(e, 0xd4200020u);
    return em_ok(e);
}
