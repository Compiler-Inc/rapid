#include "em_internal.h"
#include "em_regalloc.h"
#include "em_regcache.h"

static void bad_memory(EmFn *e, const char *reason) {
    SrcLoc loc = e->state && e->state->inst ? e->state->inst->loc : one_no_loc();
    one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, loc, "%s", reason);
}

static bool general(int r) {
    return r >= 0 && r <= 31 && r != 18;
}

void em_lea(EmFn *e, int reg, EmMem m) {
    if (!general(reg) || !general(m.base)) {
        bad_memory(e, "invalid address register");
        return;
    }
    uint32_t rd = (uint32_t)reg, rn = m.base;
    bool sub = m.offset < 0;
    uint64_t n = sub ? 0 - (uint64_t)m.offset : (uint64_t)m.offset;
    if (n <= 0xffffff) {
        uint32_t op = sub ? 0xd1000000u : 0x91000000u;
        if (n >> 12) {
            em_word(e, op | (1u << 22) | ((uint32_t)(n >> 12) << 10) | rn << 5 | rd);
            rn = rd;
        }
        if ((n & 4095) || rn != rd)
            em_word(e, op | ((uint32_t)(n & 4095) << 10) | rn << 5 | rd);
        em_regcache_on_lea(e, reg, m);
        return;
    }
    uint32_t tmp = rd != rn && rd != 31 ? rd : rn == 16 ? 17u : 16u;
    em_const(e, (int)tmp, (uint64_t)m.offset);
    /* The extended-register form treats register 31 as sp on either side. */
    em_word(e, 0x8b206000u | tmp << 16 | rn << 5 | rd);
    em_regcache_on_lea(e, reg, m);
}

static void transfer(EmFn *e, int reg, EmMem m, uint32_t size, bool load, bool fp) {
    if (!general(m.base) || (fp ? (unsigned)reg > 31 : !general(reg)) ||
        !size || (size & (size - 1)) || size > (fp ? 16u : 8u)) {
        bad_memory(e, "invalid memory transfer");
        return;
    }
    uint32_t op = fp ? 0x3c000000u : 0x38000000u;
    if (size == 16) op |= 1u << 23;
    else if (size == 8) op |= 3u << 30;
    else if (size == 4) op |= 2u << 30;
    else if (size == 2) op |= 1u << 30;
    if (load) op |= 1u << 22;
    uint32_t bits = (uint32_t)m.offset;
    if (m.offset >= 0 && m.offset < 4096 * (int64_t)size && !(bits & (size - 1))) {
        op |= 1u << 24 | (bits / size) << 10;
    } else if (m.offset >= -256 && m.offset <= 255) {
        op |= (bits & 511) << 12;
    } else {
        int keep = fp || load ? -1 : reg;
        int tmp = m.base == 16 || keep == 16 ? 17 : 16;
        if (tmp == m.base || tmp == keep) {
            bad_memory(e, "both address scratch registers in use");
            return;
        }
        em_const(e, tmp, (uint64_t)m.offset);
        op |= 0x206800u | (uint32_t)tmp << 16;
    }
    uint32_t word = op | (uint32_t)m.base << 5 | (uint32_t)reg;
    if (!load && (m.base == 29 || m.base == 31)) em_regcache_emit_store_word(e, m, size, word);
    else em_word(e, word);
}

void em_load(EmFn *e, int reg, EmMem from, uint32_t size) {
    if (em_regcache_load(e, reg, from, size)) return;
    transfer(e, reg, from, size, true, false);
    em_regcache_did_load(e, reg, from, size);
}
void em_store(EmFn *e, int reg, EmMem to, uint32_t size) {
    if (em_regcache_before_store(e, &reg, to, size)) return;
    transfer(e, reg, to, size, false, false);
    em_regcache_did_store(e, reg, to, size);
}
void em_load_fp(EmFn *e, int reg, EmMem from, uint32_t size) {
    transfer(e, reg, from, size, true, true);
}
void em_store_fp(EmFn *e, int reg, EmMem to, uint32_t size) {
    transfer(e, reg, to, size, false, true);
}

static const EmHome *value_home(EmFn *e, int reg, const IrValue *v) {
    if (!v || !e->f || !e->homes || v->id >= e->f->value_count || !general(reg) || reg == 31) {
        bad_memory(e, "invalid value or register");
        return NULL;
    }
    return &e->homes[v->id];
}

void em_get_addr(EmFn *e, int reg, const IrValue *addr) {
    const EmHome *h = value_home(e, reg, addr);
    if (!h) return;
    if (!addr->is_addr || (h->kind != EM_HOME_FRAME_ADDR && h->kind != EM_HOME_SLOT)) {
        bad_memory(e, "address has no storage");
        return;
    }
    if (h->kind == EM_HOME_FRAME_ADDR) em_lea(e, reg, em_home(e, addr));
    else if (h->size == 8) {
        int source = em_reg_of(e, addr);
        if (source) em_regalloc_mov(e, reg, source);
        else em_load(e, reg, em_home(e, addr), 8);
    }
    else bad_memory(e, "address slot must hold one pointer");
}

void em_get(EmFn *e, int reg, const IrValue *v) {
    if (v && v->is_addr) {
        em_get_addr(e, reg, v);
        return;
    }
    const EmHome *h = value_home(e, reg, v);
    if (!h) return;
    uint32_t n = h->size;
    if (h->kind == EM_HOME_NONE || !n) {
        em_const(e, reg, 0);
        return;
    }
    int rh = em_reg_of(e, v);
    if (rh) {
        em_regalloc_mov(e, reg, rh);
        return;
    }
    if (h->kind != EM_HOME_SLOT || n > 8) {
        bad_memory(e, "value does not fit in one register");
        return;
    }
    EmMem m = em_home(e, v);
    if (!(n & (n - 1))) {
        em_load(e, reg, m, n);
        return;
    }
    /* Two overlapping loads stay inside even a three-byte home. */
    uint32_t part = n == 3 ? 2 : 4, shift = 8 * (n - part);
    int tmp = reg == 16 ? 17 : 16;
    em_lea(e, tmp, m);
    em_load(e, reg, (EmMem){(uint8_t)tmp, 0}, part);
    em_load(e, tmp, (EmMem){(uint8_t)tmp, n - part}, part);
    em_word(e, 0xaa000000u | (uint32_t)tmp << 16 | shift << 10 |
               (uint32_t)reg << 5 | (uint32_t)reg);
}

void em_put(EmFn *e, int reg, const IrValue *v) {
    if (e && e->state && e->state->inst &&
        e->state->inst->op == IR_POINTER_TO_ADDRESS_OP &&
        e->state->inst->result_count == 1 &&
        e->state->inst->results[0] == v &&
        em_addr_is_dead_after_fold(e, v))
        return;
    const EmHome *h = value_home(e, reg, v);
    if (!h || h->kind == EM_HOME_NONE) return;
    uint32_t n = h->size;
    if (h->kind != EM_HOME_SLOT || n > 8 || (v->is_addr && n != 8)) {
        bad_memory(e, "invalid single-register destination");
        return;
    }
    if (!n) return;
    int rh = em_reg_of(e, v);
    if (rh) {
        em_regalloc_zext(e, rh, reg, v, n);
        return;
    }
    EmMem m = em_home(e, v);
    if (!(n & (n - 1))) {
        em_store(e, reg, m, n);
        return;
    }
    uint32_t part = n == 3 ? 2 : 4, shift = 8 * (n - part);
    int tmp = reg == 16 ? 17 : 16;
    em_store(e, reg, m, part);
    em_word(e, 0xd340fc00u | shift << 16 | (uint32_t)reg << 5 | (uint32_t)tmp);
    em_store(e, tmp, em_at(m, n - part), part);
}

bool em_pair_ok(EmMem m) {
    return m.base != 16 && m.base != 17 &&
           m.offset >= -512 && m.offset <= 504 && !(m.offset & 7);
}

uint32_t em_pair_word(uint32_t op, int rt, int rt2, EmMem m) {
    uint32_t imm7 = (uint32_t)(m.offset / 8) & 0x7fu;
    return op | imm7 << 15 | (uint32_t)rt2 << 10 | (uint32_t)m.base << 5 | (uint32_t)rt;
}

/* Compute address into internal scratch reg (x14/x15) without calling
 * em_regcache_on_lea, because the pointer never escapes copy_small. */
static void lea_scratch(EmFn *e, int reg, EmMem m) {
    uint32_t rd = (uint32_t)reg, rn = m.base;
    bool sub = m.offset < 0;
    uint64_t n = sub ? 0 - (uint64_t)m.offset : (uint64_t)m.offset;
    uint32_t op = sub ? 0xd1000000u : 0x91000000u;
    if (n >> 12) {
        em_word(e, op | (1u << 22) | ((uint32_t)(n >> 12) << 10) | rn << 5 | rd);
        rn = rd;
    }
    if ((n & 4095) || rn != rd)
        em_word(e, op | ((uint32_t)(n & 4095) << 10) | rn << 5 | rd);
}

static unsigned lea_scratch_cost(EmMem m) {
    uint64_t n = m.offset < 0 ? 0 - (uint64_t)m.offset : (uint64_t)m.offset;
    if (n > 0xffffff) return UINT32_MAX;
    if (!n) return 0;
    return (n >> 12 ? 1u : 0u) + ((n & 4095) ? 1u : 0u);
}

static unsigned single_mem_cost(EmMem m, uint32_t size) {
    if (m.offset >= 0 && m.offset < 4096 * (int64_t)size && !((uint32_t)m.offset & (size - 1)))
        return 1;
    if (m.offset >= -256 && m.offset <= 255)
        return 1;
    return 2; /* conservative lower bound for mov + reg-offset ldr/str */
}

static void copy_small(EmFn *e, EmMem to, EmMem from, uint32_t size, bool reverse) {
    bool can_rebase = from.base != 14 && from.base != 15 && to.base != 14 && to.base != 15;
    int src_reg = -1, dst_reg = -1;
    for (uint32_t left = size; left;) {
        if (left >= 16) {
            uint32_t offset = reverse ? left - 16 : size - left;
            EmMem src_m = em_at(from, offset);
            EmMem dst_m = em_at(to, offset);
            int c0 = em_regcache_find_store_reg(e, src_m, 8);
            int c1 = em_regcache_find_store_reg(e, em_at(src_m, 8), 8);
            bool cached = (c0 >= 0 && c1 >= 0);

            EmMem src_a = src_reg >= 0 ? (EmMem){(uint8_t)src_reg, (int64_t)offset} : src_m;
            EmMem dst_a = dst_reg >= 0 ? (EmMem){(uint8_t)dst_reg, (int64_t)offset} : dst_m;

            if (can_rebase && !cached && src_reg < 0 && !em_pair_ok(src_a)) {
                unsigned save = 0, cost = lea_scratch_cost(from);
                if (cost < UINT32_MAX) {
                    for (uint32_t rem = left; rem >= 16; rem -= 16) {
                        uint32_t o = reverse ? rem - 16 : size - rem;
                        EmMem sm = em_at(from, o);
                        if (!em_pair_ok(sm))
                            save += single_mem_cost(sm, 8) + single_mem_cost(em_at(sm, 8), 8) - 1u;
                    }
                    if (save > cost) {
                        lea_scratch(e, 14, from);
                        src_reg = 14;
                        src_a = (EmMem){14, (int64_t)offset};
                    }
                }
            }
            if (can_rebase && dst_reg < 0 && !em_pair_ok(dst_a) &&
                (!cached || (c0 != 15 && c1 != 15))) {
                unsigned save = 0, cost = lea_scratch_cost(to);
                if (cost < UINT32_MAX) {
                    for (uint32_t rem = left; rem >= 16; rem -= 16) {
                        uint32_t o = reverse ? rem - 16 : size - rem;
                        EmMem dm = em_at(to, o);
                        if (!em_pair_ok(dm))
                            save += single_mem_cost(dm, 8) + single_mem_cost(em_at(dm, 8), 8) - 1u;
                    }
                    if (save > cost) {
                        lea_scratch(e, 15, to);
                        dst_reg = 15;
                        dst_a = (EmMem){15, (int64_t)offset};
                    }
                }
            }
            if ((cached || em_pair_ok(src_a)) && em_pair_ok(dst_a)) {
                if (cached) {
                    em_regcache_emit_store_word(e, dst_m, 16, em_pair_word(0xa9000000u, c0, c1, dst_a));
                    em_regcache_did_store(e, c0, dst_m, 8);
                    em_regcache_did_store(e, c1, em_at(dst_m, 8), 8);
                } else {
                    em_regcache_materialize_range(e, src_m, 16);
                    em_word(e, em_pair_word(0xa9400000u, 16, 17, src_a));
                    em_regcache_did_load(e, 16, src_m, 8);
                    em_regcache_did_load(e, 17, em_at(src_m, 8), 8);
                    em_regcache_emit_store_word(e, dst_m, 16, em_pair_word(0xa9000000u, 16, 17, dst_a));
                    em_regcache_did_store(e, 16, dst_m, 8);
                    em_regcache_did_store(e, 17, em_at(dst_m, 8), 8);
                }
                left -= 16;
                continue;
            }
        }
        uint32_t n = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        uint32_t offset = reverse ? left - n : size - left;
        EmMem src_m = em_at(from, offset);
        EmMem dst_m = em_at(to, offset);
        int cached = em_regcache_find_store_reg(e, src_m, n);
        if (cached >= 0) {
            em_store(e, cached, dst_m, n);
        } else {
            em_load(e, 17, src_m, n);
            em_store(e, 17, dst_m, n);
        }
        left -= n;
    }
}

void em_copy_bytes(EmFn *e, EmMem to, EmMem from, uint32_t size) {
    if (size == 8 && e && e->state && e->state->inst &&
        e->state->inst->op == IR_POINTER_TO_ADDRESS_OP &&
        e->state->inst->result_count == 1 &&
        em_addr_is_dead_after_fold(e, e->state->inst->results[0]))
        return;
    if (!size) return;
    if (to.base == from.base && to.offset == from.offset) {
        em_regcache_materialize_range(e, to, size);
        return;
    }
    if (!general(to.base) || !general(from.base) ||
        to.offset > INT64_MAX - size || from.offset > INT64_MAX - size) {
        bad_memory(e, "invalid memory copy range");
        return;
    }
    bool reverse = to.base == from.base && to.offset > from.offset && to.offset < from.offset + size;
    if (size <= 64 && from.base != 16 && from.base != 17 && to.base != 16 && to.base != 17) {
        copy_small(e, to, from, size, reverse);
        return;
    }
    /* Keep the loop bounded for large homes. Save and restore two pointer
     * registers independent of both input bases, including x16 and x17. */
    uint8_t a = 9;
    while (a == to.base || a == from.base) ++a;
    uint8_t b = a + 1;
    while (b == to.base || b == from.base) ++b;
    if ((from.base == 31 && from.offset > INT64_MAX - 16) ||
        (to.base == 31 && to.offset > INT64_MAX - 16)) {
        bad_memory(e, "stack copy displacement overflow");
        return;
    }
    uint32_t pair = (uint32_t)b << 10 | 31u << 5 | a;
    em_word(e, 0xa9bf0000u | pair); /* stp [sp, #-16]! */
    em_lea(e, a, em_at(from, from.base == 31 ? 16 : 0));
    em_lea(e, b, em_at(to, to.base == 31 ? 16 : 0));
    EmMem src = {a, 0}, dst = {b, 0};
    uint32_t whole = size & ~7u;
    if (reverse) {
        copy_small(e, em_at(dst, whole), em_at(src, whole), size - whole, true);
        em_lea(e, a, em_at(src, whole));
        em_lea(e, b, em_at(dst, whole));
    }
    if (whole) {
        em_const(e, 16, whole / 8);
        uint32_t move = reverse ? 0xf81f8c00u : 0xf8008400u;
        em_word(e, move | 1u << 22 | (uint32_t)a << 5 | 17);
        em_word(e, move | (uint32_t)b << 5 | 17);
        em_word(e, 0xd1000610u); /* sub x16, x16, #1 */
        em_word(e, 0xb5ffffb0u); /* cbnz x16, -12 */
    }
    if (!reverse) copy_small(e, dst, src, size - whole, false);
    em_word(e, 0xa8c10000u | pair); /* ldp [sp], #16 */
}
