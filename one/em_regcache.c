/*
 * em_regcache.c: conservative per-basic-block ARM64 register and frame-slot cache.
 *
 * Invariants:
 *   1. Disabled for EM_ASYNC (async functions emit via af_* outside em_word).
 *   2. Every query and update compares em_pc(e) against last_pc. Any mismatch means
 *      bytes were emitted directly to the text section bypassing em_word, so the
 *      entire cache is cleared before proceeding.
 *   3. em_word() decodes every emitted 32-bit instruction word and invalidates
 *      affected registers/slots — or clears the entire cache for any branch, call,
 *      barrier, atomic, SP/FP write, or unrecognized opcode.
 *   4. Synchronous frame slots are canonicalized to byte offsets from x29,
 *      covering both [x29, off] and SP-relative [sp, off] (where
 *      x29-relative offset = off - sp_delta when !dynamic_sp).
 *      Any store outside canonical frame slots or any em_lea of a frame slot
 *      clears all cached slot facts.
 *   5. em_load() guarantees zero-extension to 64 bits; em_store() records zext=false
 *      for sub-64-bit stores unless the source register was already known zero-extended.
 */
#include "em_regcache.h"

#include <string.h>

enum { REGCACHE_REGS = 29, REGCACHE_SLOTS = 32 };

static inline bool rc_tracked(uint32_t reg) {
    return reg < REGCACHE_REGS && reg != 18;
}

typedef enum EmRegKind {
    EM_REG_NONE = 0,
    EM_REG_CONST,
    EM_REG_SLOT,
} EmRegKind;

typedef struct EmRegEntry {
    EmRegKind kind;
    uint64_t imm;       /* EM_REG_CONST */
    int64_t offset;     /* EM_REG_SLOT: byte offset from x29 */
    uint8_t size;       /* EM_REG_SLOT: 1, 2, 4, or 8 */
    bool zext;          /* EM_REG_SLOT: upper (64 - 8*size) bits known zero */
} EmRegEntry;

typedef struct EmSlotEntry {
    bool valid;
    bool virtual_only;  /* true: no store emitted yet; must materialize via em_const on load */
    int64_t offset;     /* byte offset from x29 */
    uint8_t size;       /* 1, 2, 4, or 8 */
    uint64_t imm;       /* known value masked to low 8*size bits */
} EmSlotEntry;

struct EmRegCache {
    uint32_t last_pc;
    size_t last_nrels;
    uint32_t slot_next;
    EmRegEntry regs[REGCACHE_REGS];
    EmSlotEntry slots[REGCACHE_SLOTS];
    bool in_word;
};

static MeSec *text_sec(const EmFn *e) {
    if (!e || !e->em || !e->em->me || !e->em->cg) return NULL;
    return me_section(e->em->me, e->em->cg->secs.text);
}

static size_t cur_nrels(const EmFn *e) {
    MeSec *s = text_sec(e);
    return s ? s->nrels : 0;
}

static struct EmRegCache *cache_get(EmFn *e, bool create) {
    if (!e || !e->state || e->frame == EM_ASYNC || !em_ok(e)) return NULL;
    struct EmRegCache *c = e->state->regcache;
    if (!c) {
        if (!create) return NULL;
        c = ONE_NEW(e->cx->scratch, struct EmRegCache);
        c->last_pc = em_pc(e);
        c->last_nrels = cur_nrels(e);
        e->state->regcache = c;
    }
    return c;
}

static void clear_all_n(struct EmRegCache *c, uint32_t pc, size_t nrels) {
    memset(c->regs, 0, sizeof c->regs);
    memset(c->slots, 0, sizeof c->slots);
    c->slot_next = 0;
    c->last_pc = pc;
    c->last_nrels = nrels;
}

static void clear_all(struct EmRegCache *c, uint32_t pc) {
    clear_all_n(c, pc, c->last_nrels);
}

static void clear_slots(struct EmRegCache *c) {
    memset(c->slots, 0, sizeof c->slots);
    c->slot_next = 0;
    for (uint32_t r = 0; r < REGCACHE_REGS; ++r)
        if (r != 18 && c->regs[r].kind == EM_REG_SLOT) c->regs[r].kind = EM_REG_NONE;
}

static void decode_word(EmFn *e, struct EmRegCache *c, uint32_t w, uint32_t pc);

static struct EmRegCache *cache_sync(EmFn *e, bool create) {
    struct EmRegCache *c = cache_get(e, create);
    if (!c) return NULL;
    uint32_t pc = em_pc(e);
    MeSec *s = text_sec(e);
    size_t nrels = s ? s->nrels : 0;
    if (pc != c->last_pc || nrels != c->last_nrels) {
        /* Replay straight-line, non-relocated words emitted via a_put() (me_emit_u32)
         * so ALU/bitfield/move instructions between em_load and em_store do not wipe
         * valid register/slot facts. Any branch, call, barrier, or unknown word clears. */
        if (s && s->data && nrels == c->last_nrels &&
            pc > c->last_pc && ((pc - c->last_pc) & 3u) == 0 && pc - c->last_pc <= 64u &&
            pc <= s->len) {
            uint32_t p = c->last_pc;
            while (p < pc) {
                uint32_t w = 0;
                memcpy(&w, s->data + p, sizeof w);
                p += 4;
                c->last_pc = p;
                decode_word(e, c, w, p);
            }
            c->last_nrels = nrels;
        } else {
            clear_all_n(c, pc, nrels);
        }
    }
    return c;
}

static bool ranges_overlap(int64_t off1, uint32_t sz1, int64_t off2, uint32_t sz2) {
    if (!sz1 || !sz2 || off1 > INT64_MAX - (int64_t)sz1 || off2 > INT64_MAX - (int64_t)sz2)
        return true;
    int64_t end1 = off1 + (int64_t)sz1;
    int64_t end2 = off2 + (int64_t)sz2;
    return off1 < end2 && off2 < end1;
}

static void invalidate_slots_overlap(struct EmRegCache *c, int64_t off, uint32_t size) {
    for (int i = 0; i < REGCACHE_SLOTS; ++i) {
        if (c->slots[i].valid && ranges_overlap(c->slots[i].offset, c->slots[i].size, off, size))
            c->slots[i].valid = false;
    }
    for (uint32_t r = 0; r < REGCACHE_REGS; ++r) {
        if (r != 18 && c->regs[r].kind == EM_REG_SLOT && ranges_overlap(c->regs[r].offset, c->regs[r].size, off, size))
            c->regs[r].kind = EM_REG_NONE;
    }
}

static uint64_t mask_for_size(uint64_t v, uint32_t size) {
    if (size >= 8) return v;
    return v & ((UINT64_C(1) << (size * 8)) - 1);
}

static unsigned const_insns(uint64_t value) {
    unsigned zeros = 0, ones = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint16_t part = (uint16_t)(value >> (16 * i));
        zeros += part == 0;
        ones += part == UINT16_MAX;
    }
    bool invert = ones > zeros, first = true;
    unsigned n = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint16_t part = (uint16_t)(value >> (16 * i));
        if (part == (invert ? UINT16_MAX : 0) && !(first && i == 3)) continue;
        ++n;
        first = false;
    }
    return n;
}

static unsigned transfer_insns(int64_t offset, uint32_t size) {
    if (offset >= 0 && offset < 4096 * (int64_t)size && !((uint32_t)offset & (size - 1)))
        return 1;
    if (offset >= -256 && offset <= 255)
        return 1;
    return 1 + const_insns((uint64_t)offset);
}

static void record_slot_const(struct EmRegCache *c, int64_t off, uint32_t size, uint64_t imm) {
    int slot = -1;
    for (int i = 0; i < REGCACHE_SLOTS; ++i) {
        if (c->slots[i].valid && c->slots[i].offset == off && c->slots[i].size == (uint8_t)size) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < REGCACHE_SLOTS; ++i) {
            if (!c->slots[i].valid) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        for (int i = 0; i < REGCACHE_SLOTS; ++i) {
            int cand = (int)((c->slot_next + (uint32_t)i) % REGCACHE_SLOTS);
            if (!c->slots[cand].virtual_only) {
                slot = cand;
                c->slot_next = (uint32_t)(cand + 1) % REGCACHE_SLOTS;
                break;
            }
        }
        if (slot < 0) return;
    }
    c->slots[slot] = (EmSlotEntry){
        .valid = true,
        .virtual_only = false,
        .offset = off,
        .size = (uint8_t)size,
        .imm = mask_for_size(imm, size),
    };
}

static int find_slot_const(const struct EmRegCache *c, int64_t off, uint32_t size) {
    for (int i = 0; i < REGCACHE_SLOTS; ++i) {
        if (c->slots[i].valid && c->slots[i].offset == off && c->slots[i].size == (uint8_t)size)
            return i;
    }
    return -1;
}

static void emit_raw_word(EmFn *e, struct EmRegCache *c, uint32_t word) {
    c->in_word = true;
    em_word(e, word);
    c->in_word = false;
    c->last_pc = em_pc(e);
    c->last_nrels = cur_nrels(e);
}

static void emit_mov_x(EmFn *e, struct EmRegCache *c, int dst, int src) {
    if (dst == src) return;
    emit_raw_word(e, c, 0xaa0003e0u | ((uint32_t)src << 16) | (uint32_t)dst);
}

static void emit_zext(EmFn *e, struct EmRegCache *c, int dst, int src, uint32_t size) {
    if (size == 8) emit_mov_x(e, c, dst, src);
    else if (size == 4) emit_raw_word(e, c, 0x2a0003e0u | ((uint32_t)src << 16) | (uint32_t)dst);
    else if (size == 2) emit_raw_word(e, c, 0x53003c00u | ((uint32_t)src << 5) | (uint32_t)dst);
    else if (size == 1) emit_raw_word(e, c, 0x53001c00u | ((uint32_t)src << 5) | (uint32_t)dst);
}

static void clobber_gp(struct EmRegCache *c, uint32_t reg) {
    if (reg == 29) clear_all(c, c->last_pc);
    else if (rc_tracked(reg)) c->regs[reg].kind = EM_REG_NONE;
}

static bool canon_slot(const EmFn *e, EmMem m, int64_t *out_off) {
    if (m.base == 29) {
        *out_off = m.offset;
        return true;
    }
    if (m.base == 31 && e && e->frame == EM_SYNC && e->plan && !e->plan->dynamic_sp &&
        e->plan->frame_bytes > 0 && e->state && e->state->sp_delta > 0) {
        int64_t delta = e->state->sp_delta;
        if (m.offset < INT64_MIN + delta) return false;
        *out_off = m.offset - delta;
        return true;
    }
    return false;
}

static int64_t sext7(uint32_t imm7) {
    return (int64_t)((int32_t)(imm7 << 25) >> 25);
}

static int64_t sext9(uint32_t imm9) {
    return (int64_t)((int32_t)(imm9 << 23) >> 23);
}

void em_regcache_clear(EmFn *e) {
    struct EmRegCache *c = cache_get(e, false);
    if (c) clear_all_n(c, em_pc(e), cur_nrels(e));
}

void em_regcache_clear_slots(EmFn *e) {
    struct EmRegCache *c = cache_sync(e, false);
    if (c) clear_slots(c);
}

void em_regcache_clobber_reg(EmFn *e, int reg) {
    struct EmRegCache *c = cache_sync(e, false);
    if (!c) return;
    if (reg < 0 || reg == 29 || reg == 31) clear_all(c, c->last_pc);
    else clobber_gp(c, (uint32_t)reg);
}

void em_regcache_on_symbol(EmFn *e, int reg) {
    struct EmRegCache *c = cache_get(e, false);
    if (!c) return;
    uint32_t pc = em_pc(e);
    size_t nrels = cur_nrels(e);
    if (reg == 29 || reg < 0 || reg > 30) clear_all_n(c, pc, nrels);
    else {
        clobber_gp(c, (uint32_t)reg);
        c->last_pc = pc;
        c->last_nrels = nrels;
    }
}

void em_regcache_on_lea(EmFn *e, int reg, EmMem m) {
    struct EmRegCache *c = cache_get(e, false);
    if (!c) return;
    uint32_t pc = em_pc(e);
    size_t nrels = cur_nrels(e);
    if ((m.base == 29 && reg != 29) || (m.base == 31 && reg != 31)) {
        /* Escaped address of a frame slot may be written indirectly later. */
        clear_slots(c);
    }
    if (reg == 29 || reg == 31) clear_all_n(c, pc, nrels);
    else {
        clobber_gp(c, (uint32_t)reg);
        c->last_pc = pc;
        c->last_nrels = nrels;
    }
}

void em_regcache_on_word(EmFn *e, uint32_t w) {
    struct EmRegCache *c = cache_get(e, false);
    if (!c || c->in_word) return;
    uint32_t pc = em_pc(e);
    size_t nrels = cur_nrels(e);
    /* Before this 4-byte word was emitted, text len should have been c->last_pc. */
    if (pc < 4 || pc - 4 != c->last_pc || nrels != c->last_nrels) {
        clear_all_n(c, pc, nrels);
        return;
    }
    c->last_pc = pc;
    c->last_nrels = nrels;
    decode_word(e, c, w, pc);
}

static void decode_word(EmFn *e, struct EmRegCache *c, uint32_t w, uint32_t pc) {

    /* Branches, calls, returns, exceptions, system. */
    if ((w & 0xfc000000u) == 0x14000000u || /* b */
        (w & 0xfc000000u) == 0x94000000u || /* bl */
        (w & 0xff000010u) == 0x54000000u || /* b.cond */
        (w & 0x7e000000u) == 0x34000000u || /* cbz/cbnz */
        (w & 0x7e000000u) == 0x36000000u || /* tbz/tbnz */
        (w & 0xfe000000u) == 0xd6000000u || /* br/blr/ret */
        (w & 0xff000000u) == 0xd4000000u) { /* svc/brk/hlt */
        clear_all(c, pc);
        return;
    }
    if (w == 0xd503201fu) return; /* nop */
    if ((w & 0xff000000u) == 0xd5000000u) {
        clear_all(c, pc);
        return;
    }

    uint32_t rd = w & 31u;

    /* PC-relative adr / adrp. */
    if ((w & 0x1f000000u) == 0x10000000u) {
        clobber_gp(c, rd);
        return;
    }

    /* Data processing — immediate. */
    if ((w & 0x1f000000u) == 0x11000000u) { /* add/adds/sub/subs imm */
        bool sets_flags = ((w >> 29) & 1u) != 0;
        if (rd == 31) {
            if (!sets_flags) clear_all(c, pc); /* SP modified */
            return;
        }
        clobber_gp(c, rd);
        return;
    }
    if ((w & 0x1f800000u) == 0x12000000u) { /* logical imm */
        uint32_t opc = (w >> 29) & 3u;
        if (rd == 31) {
            if (opc != 3u) clear_all(c, pc); /* SP modified */
            return;
        }
        clobber_gp(c, rd);
        return;
    }
    if ((w & 0x1f800000u) == 0x12800000u || /* movn/movz/movk */
        (w & 0x1f800000u) == 0x13000000u || /* bitfield */
        (w & 0x1f800000u) == 0x13800000u) { /* extract */
        clobber_gp(c, rd);
        return;
    }

    /* Data processing — register. */
    if ((w & 0xffe0ffe0u) == 0xaa0003e0u) { /* 64-bit mov xD, xM (orr xD, xzr, xM) */
        uint32_t rm = (w >> 16) & 31u;
        if (rd == 29) {
            clear_all(c, pc);
        } else if (rc_tracked(rd)) {
            if (rm == 31) {
                c->regs[rd] = (EmRegEntry){.kind = EM_REG_CONST, .imm = 0};
            } else if (rc_tracked(rm)) {
                c->regs[rd] = c->regs[rm];
            } else {
                c->regs[rd].kind = EM_REG_NONE;
            }
        }
        return;
    }
    if ((w & 0xffe0ffe0u) == 0x2a0003e0u) { /* 32-bit mov wD, wM (orr wD, wzr, wM) */
        uint32_t rm = (w >> 16) & 31u;
        if (rd == 29) {
            clear_all(c, pc);
        } else if (rc_tracked(rd)) {
            if (rm == 31) {
                c->regs[rd] = (EmRegEntry){.kind = EM_REG_CONST, .imm = 0};
            } else if (rc_tracked(rm) && c->regs[rm].kind == EM_REG_CONST) {
                c->regs[rd] = (EmRegEntry){.kind = EM_REG_CONST, .imm = c->regs[rm].imm & 0xffffffffu};
            } else if (rc_tracked(rm) && c->regs[rm].kind == EM_REG_SLOT &&
                       c->regs[rm].size <= 4 && c->regs[rm].zext) {
                c->regs[rd] = c->regs[rm];
            } else {
                c->regs[rd].kind = EM_REG_NONE;
            }
        }
        return;
    }
    if ((w & 0x1f000000u) == 0x0a000000u) { /* logical shifted reg */
        if (rd != 31) clobber_gp(c, rd);
        return;
    }
    if ((w & 0x1f200000u) == 0x0b000000u || /* add/sub shifted reg */
        (w & 0x1f200000u) == 0x0b200000u) { /* add/sub extended reg */
        bool sets_flags = ((w >> 29) & 1u) != 0;
        if (rd == 31) {
            if (!sets_flags) clear_all(c, pc);
            return;
        }
        clobber_gp(c, rd);
        return;
    }
    if ((w & 0x1fe00000u) == 0x1a400000u) return; /* ccmp/ccmn: flags only */
    if ((w & 0x1fe00000u) == 0x1a000000u || /* adc/sbc */
        (w & 0x1fe00000u) == 0x1a800000u || /* csel/csinc/csinv/csneg */
        (w & 0x1fe00000u) == 0x1ac00000u || /* dp2 */
        (w & 0x5fe00000u) == 0x5ac00000u || /* dp1 */
        (w & 0x1f000000u) == 0x1b000000u) { /* dp3 */
        clobber_gp(c, rd);
        return;
    }

    /* Loads and stores. */
    if ((w & 0x3f000000u) == 0x39000000u) { /* GP load/store unsigned imm */
        uint32_t size = w >> 30;
        uint32_t opc = (w >> 22) & 3u;
        uint32_t rn = (w >> 5) & 31u;
        uint32_t imm12 = (w >> 10) & 0xfffu;
        if (size == 3u && opc == 2u) return; /* prfm */
        if (opc == 0u) {
            uint32_t bytes = 1u << size;
            int64_t off = (int64_t)imm12 * (int64_t)bytes, coff;
            if (canon_slot(e, (EmMem){(uint8_t)rn, off}, &coff)) invalidate_slots_overlap(c, coff, bytes);
            else clear_slots(c);
        } else {
            clobber_gp(c, rd);
        }
        return;
    }
    if ((w & 0x3f200c00u) == 0x38000000u) { /* GP load/store unscaled imm */
        uint32_t size = w >> 30;
        uint32_t opc = (w >> 22) & 3u;
        uint32_t rn = (w >> 5) & 31u;
        int64_t off = sext9((w >> 12) & 0x1ffu), coff;
        if (size == 3u && opc == 2u) return; /* prfum */
        if (opc == 0u) {
            uint32_t bytes = 1u << size;
            if (canon_slot(e, (EmMem){(uint8_t)rn, off}, &coff)) invalidate_slots_overlap(c, coff, bytes);
            else clear_slots(c);
        } else {
            clobber_gp(c, rd);
        }
        return;
    }
    if ((w & 0x3f200c00u) == 0x38200800u) { /* GP load/store register offset */
        uint32_t opc = (w >> 22) & 3u;
        if (opc == 0u) clear_slots(c);
        else clobber_gp(c, rd);
        return;
    }
    if ((w & 0x3f000000u) == 0x3d000000u) { /* FP/SIMD load/store unsigned imm */
        uint32_t size = w >> 30;
        uint32_t opc = (w >> 22) & 3u;
        uint32_t rn = (w >> 5) & 31u;
        uint32_t imm12 = (w >> 10) & 0xfffu;
        bool is_load = (opc & 1u) != 0;
        if (!is_load) {
            uint32_t bytes = (size == 0u && (opc & 2u)) ? 16u : (1u << size);
            int64_t off = (int64_t)imm12 * (int64_t)bytes, coff;
            if (canon_slot(e, (EmMem){(uint8_t)rn, off}, &coff)) invalidate_slots_overlap(c, coff, bytes);
            else clear_slots(c);
        }
        return;
    }
    if ((w & 0x3f200c00u) == 0x3c000000u) { /* FP/SIMD load/store unscaled imm */
        uint32_t size = w >> 30;
        uint32_t opc = (w >> 22) & 3u;
        uint32_t rn = (w >> 5) & 31u;
        bool is_load = (opc & 1u) != 0;
        if (!is_load) {
            uint32_t bytes = (size == 0u && (opc & 2u)) ? 16u : (1u << size);
            int64_t off = sext9((w >> 12) & 0x1ffu), coff;
            if (canon_slot(e, (EmMem){(uint8_t)rn, off}, &coff)) invalidate_slots_overlap(c, coff, bytes);
            else clear_slots(c);
        }
        return;
    }
    if ((w & 0x3f200c00u) == 0x3c200800u) { /* FP/SIMD load/store register offset */
        bool is_load = ((w >> 22) & 1u) != 0;
        if (!is_load) clear_slots(c);
        return;
    }
    if ((w & 0x3a000000u) == 0x28000000u) { /* load/store pair (stp/ldp) */
        bool is_fp = ((w >> 26) & 1u) != 0;
        bool is_load = ((w >> 22) & 1u) != 0;
        uint32_t opc = (w >> 30) & 3u;
        uint32_t mode = (w >> 23) & 3u;
        uint32_t rn = (w >> 5) & 31u;
        uint32_t rt2 = (w >> 10) & 31u;
        if (opc == 3u) {
            clear_all(c, pc);
            return;
        }
        if (mode != 2u) { /* pre- or post-index writeback */
            if (rn == 29 || rn == 31) {
                clear_all(c, pc);
                return;
            }
            clobber_gp(c, rn);
        }
        if (!is_load) {
            uint32_t scale = is_fp ? (4u << opc) : (opc == 2u ? 8u : 4u);
            int64_t off = sext7((w >> 15) & 0x7fu) * (int64_t)scale, coff;
            if (mode == 2u && canon_slot(e, (EmMem){(uint8_t)rn, off}, &coff))
                invalidate_slots_overlap(c, coff, 2u * scale);
            else
                clear_slots(c);
        } else if (!is_fp) {
            clobber_gp(c, rd);
            clobber_gp(c, rt2);
        }
        return;
    }

    /* Pure scalar FP arithmetic/moves (fmov/fabs/fneg/fsqrt/fcvt/frint*, fmul/fdiv/fadd/fsub/
     * fmax/fmin/fnmul, fmadd/fmsub/fnmadd/fnmsub): never modify GPRs, NZCV, or memory. */
    if ((w & 0xFF207C00u) == 0x1E204000u ||
        (w & 0xFF200C00u) == 0x1E200800u ||
        (w & 0xFF000000u) == 0x1F000000u) {
        return;
    }

    /* Any other instruction (atomics, exclusives, FP-to-GP, unknown): clear all. */
    clear_all(c, pc);
}

bool em_regcache_const(EmFn *e, int reg, uint64_t value) {
    struct EmRegCache *c = cache_sync(e, true);
    if (!c || (unsigned)reg >= 31 || reg == 18) return false;
    if (rc_tracked((uint32_t)reg) && c->regs[reg].kind == EM_REG_CONST && c->regs[reg].imm == value)
        return true; /* 0 instructions */
    if (const_insns(value) > 1) {
        for (int src = 0; src < REGCACHE_REGS; ++src) {
            if (src == 18) continue;
            if (c->regs[src].kind == EM_REG_CONST && c->regs[src].imm == value) {
                emit_mov_x(e, c, reg, src);
                if (rc_tracked((uint32_t)reg))
                    c->regs[reg] = (EmRegEntry){.kind = EM_REG_CONST, .imm = value};
                return true; /* 1 insn instead of 2-4 */
            }
        }
    }
    return false;
}

void em_regcache_did_const(EmFn *e, int reg, uint64_t value) {
    struct EmRegCache *c = cache_sync(e, true);
    if (!c || reg < 0 || !rc_tracked((uint32_t)reg)) return;
    c->regs[reg] = (EmRegEntry){.kind = EM_REG_CONST, .imm = value};
}

bool em_regcache_load(EmFn *e, int reg, EmMem from, uint32_t size) {
    struct EmRegCache *c = cache_sync(e, true);
    int64_t coff;
    if (!c || !canon_slot(e, from, &coff) || (unsigned)reg >= 31 || reg == 18) return false;
    if (size != 1 && size != 2 && size != 4 && size != 8) return false;

    /* Exact match already in dst? 0 instructions. */
    if (rc_tracked((uint32_t)reg) && c->regs[reg].kind == EM_REG_SLOT &&
        c->regs[reg].offset == coff && c->regs[reg].size == (uint8_t)size &&
        (size == 8 || c->regs[reg].zext)) {
        return true;
    }

    /* Slot holds a known constant? */
    int sc = find_slot_const(c, coff, size);
    if (sc >= 0) {
        uint64_t imm = c->slots[sc].imm;
        if (rc_tracked((uint32_t)reg) && c->regs[reg].kind == EM_REG_CONST && c->regs[reg].imm == imm)
            return true; /* 0 instructions */
        for (int src = 0; src < REGCACHE_REGS; ++src) {
            if (src == 18) continue;
            if (c->regs[src].kind == EM_REG_CONST && c->regs[src].imm == imm) {
                emit_mov_x(e, c, reg, src);
                if (rc_tracked((uint32_t)reg))
                    c->regs[reg] = (EmRegEntry){.kind = EM_REG_CONST, .imm = imm};
                return true;
            }
        }
        unsigned ci = const_insns(imm);
        unsigned li = transfer_insns(from.offset, size);
        if (c->slots[sc].virtual_only || ci <= li) {
            /* Materialize the constant directly instead of loading from memory. */
            em_const(e, reg, imm);
            return true;
        }
    }

    /* Check if another register already holds this exact slot. */
    int best = -1;
    bool best_zext = false;
    for (int src = 0; src < REGCACHE_REGS; ++src) {
        if (src == 18) continue;
        if (c->regs[src].kind == EM_REG_SLOT &&
            c->regs[src].offset == coff && c->regs[src].size == (uint8_t)size) {
            bool z = (size == 8 || c->regs[src].zext);
            if (best < 0 || (z && !best_zext)) {
                best = src;
                best_zext = z;
                if (z) break;
            }
        }
    }
    if (best >= 0) {
        if (best_zext) emit_mov_x(e, c, reg, best);
        else emit_zext(e, c, reg, best, size);
        if (rc_tracked((uint32_t)reg)) {
            c->regs[reg] = (EmRegEntry){
                .kind = EM_REG_SLOT,
                .offset = coff,
                .size = (uint8_t)size,
                .zext = true,
            };
        }
        return true;
    }
    return false;
}

void em_regcache_did_load(EmFn *e, int reg, EmMem from, uint32_t size) {
    struct EmRegCache *c = cache_sync(e, true);
    int64_t coff;
    if (!c || !canon_slot(e, from, &coff) || reg < 0 || !rc_tracked((uint32_t)reg)) return;
    if (size != 1 && size != 2 && size != 4 && size != 8) return;
    c->regs[reg] = (EmRegEntry){
        .kind = EM_REG_SLOT,
        .offset = coff,
        .size = (uint8_t)size,
        .zext = true,
    };
}

bool em_regcache_before_store(EmFn *e, int *reg_io, EmMem to, uint32_t size) {
    struct EmRegCache *c = cache_sync(e, true);
    if (!c || !reg_io) return false;
    int reg = *reg_io;
    if (reg >= 0 && rc_tracked((uint32_t)reg) && c->regs[reg].kind == EM_REG_CONST &&
        mask_for_size(c->regs[reg].imm, size) == 0) {
        reg = 31;
        *reg_io = 31;
    }
    int64_t coff;
    if (canon_slot(e, to, &coff) && (size == 1 || size == 2 || size == 4 || size == 8)) {
        int sc = find_slot_const(c, coff, size);
        if (sc >= 0 && !c->slots[sc].virtual_only) {
            uint64_t dst_imm = c->slots[sc].imm;
            if (reg == 31 && dst_imm == 0) return true;
            if (reg >= 0 && rc_tracked((uint32_t)reg) && c->regs[reg].kind == EM_REG_CONST &&
                mask_for_size(c->regs[reg].imm, size) == dst_imm) {
                return true;
            }
        }
    }
    return false;
}

void em_regcache_emit_store_word(EmFn *e, EmMem to, uint32_t size, uint32_t word) {
    struct EmRegCache *c = cache_sync(e, false);
    int64_t coff;
    if (!c || !canon_slot(e, to, &coff) || (size != 1 && size != 2 && size != 4 && size != 8 && size != 16)) {
        em_word(e, word);
        return;
    }
    invalidate_slots_overlap(c, coff, size);
    emit_raw_word(e, c, word);
}

void em_regcache_did_store(EmFn *e, int reg, EmMem to, uint32_t size) {
    struct EmRegCache *c = cache_sync(e, true);
    int64_t coff;
    if (!c || !canon_slot(e, to, &coff)) return;
    if (size != 1 && size != 2 && size != 4 && size != 8) return;

    if (reg == 31) {
        record_slot_const(c, coff, size, 0);
        return;
    }
    if (reg < 0 || !rc_tracked((uint32_t)reg)) return;
    if (c->regs[reg].kind == EM_REG_CONST) {
        record_slot_const(c, coff, size, c->regs[reg].imm);
        return;
    }
    bool was_zext = (size == 8);
    if (!was_zext && c->regs[reg].kind == EM_REG_SLOT && c->regs[reg].zext &&
        c->regs[reg].size <= (uint8_t)size) {
        was_zext = true;
    }
    c->regs[reg] = (EmRegEntry){
        .kind = EM_REG_SLOT,
        .offset = coff,
        .size = (uint8_t)size,
        .zext = was_zext,
    };
}

bool em_regcache_virtual_const(EmFn *e, EmMem to, uint32_t size, uint64_t value) {
    struct EmRegCache *c = cache_sync(e, true);
    int64_t coff;
    if (!c || !canon_slot(e, to, &coff)) return false;
    if (size != 1 && size != 2 && size != 4 && size != 8) return false;
    int slot = -1, vcount = 0;
    for (int i = 0; i < REGCACHE_SLOTS; ++i) {
        if (c->slots[i].valid && c->slots[i].virtual_only) vcount++;
        if (c->slots[i].valid && c->slots[i].offset == coff && c->slots[i].size == (uint8_t)size) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (vcount >= 8) return false;
        for (int i = 0; i < REGCACHE_SLOTS; ++i) {
            if (!c->slots[i].valid) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            for (int i = 0; i < REGCACHE_SLOTS; ++i) {
                int cand = (int)((c->slot_next + (uint32_t)i) % REGCACHE_SLOTS);
                if (!c->slots[cand].virtual_only) {
                    slot = cand;
                    c->slot_next = (uint32_t)(cand + 1) % REGCACHE_SLOTS;
                    break;
                }
            }
        }
        if (slot < 0) return false;
    }
    invalidate_slots_overlap(c, coff, size);
    c->slots[slot] = (EmSlotEntry){
        .valid = true,
        .virtual_only = true,
        .offset = coff,
        .size = (uint8_t)size,
        .imm = mask_for_size(value, size),
    };
    return true;
}

void em_regcache_materialize_range(EmFn *e, EmMem at, uint32_t size) {
    struct EmRegCache *c = cache_sync(e, false);
    int64_t coff;
    if (!c || !size || !canon_slot(e, at, &coff)) return;
    struct {
        int64_t offset;
        uint8_t size;
        uint64_t imm;
    } pending[8];
    int n = 0;
    for (int i = 0; i < REGCACHE_SLOTS && n < 8; ++i) {
        if (c->slots[i].valid && c->slots[i].virtual_only &&
            ranges_overlap(c->slots[i].offset, c->slots[i].size, coff, size)) {
            pending[n].offset = c->slots[i].offset;
            pending[n].size = c->slots[i].size;
            pending[n].imm = c->slots[i].imm;
            n++;
        }
    }
    int64_t delta = (at.base == 31 && e && e->state) ? e->state->sp_delta : 0;
    for (int i = 0; i < n; ++i) {
        if (at.base == 31 && pending[i].offset > INT64_MAX - delta) continue;
        EmMem m = {at.base, at.base == 31 ? pending[i].offset + delta : pending[i].offset};
        int reg = 31;
        if (pending[i].imm) {
            em_const(e, 17, pending[i].imm);
            reg = 17;
        }
        em_store(e, reg, m, pending[i].size);
    }
}

int em_regcache_find_store_reg(EmFn *e, EmMem from, uint32_t size) {
    struct EmRegCache *c = cache_sync(e, false);
    int64_t coff;
    if (!c || !canon_slot(e, from, &coff)) return -1;
    if (size != 1 && size != 2 && size != 4 && size != 8) return -1;
    int sc = find_slot_const(c, coff, size);
    if (sc >= 0) {
        if (c->slots[sc].imm == 0) return 31;
        for (int r = 0; r < REGCACHE_REGS; ++r) {
            if (r == 18) continue;
            if (c->regs[r].kind == EM_REG_CONST &&
                mask_for_size(c->regs[r].imm, size) == c->slots[sc].imm) {
                return r;
            }
        }
    }
    for (int r = 0; r < REGCACHE_REGS; ++r) {
        if (r == 18) continue;
        if (c->regs[r].kind == EM_REG_SLOT &&
            c->regs[r].offset == coff && c->regs[r].size == (uint8_t)size) {
            return r;
        }
    }
    return -1;
}
