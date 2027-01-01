/*
 * em_builtin_atomic.c: atomic memory access and fences, with the instructions that every arm64 simulator host and the
 * stock compiler for it use: one instruction for up to 64 bits, compare and swap of a pair for 128.
 *
 * The address is in x11. All orders stronger than asked for are correct; none here is weaker.
 * x2 through x8 may hold live values across an atomic operation. For compare and swap use x0:x1 for the
 * expected and observed values, x9:x10 for the saved comparison, x12:x13 for an operand and x14:x15 for the update.
 */
#include "em_builtin.h"

typedef struct Order { bool acquire, release, total, one_thread; } Order;

/* Takes one order off the name and adds it to what is there. */
static bool eat_order(StrView *rest, Order *o) {
    StrView w = bi_word(rest);
    if (sv_eq_cstr(w, "monotonic") || sv_eq_cstr(w, "unordered")) return true;
    if (sv_eq_cstr(w, "acquire")) o->acquire = true;
    else if (sv_eq_cstr(w, "release")) o->release = true;
    else if (sv_eq_cstr(w, "acqrel")) o->acquire = o->release = true;
    else if (sv_eq_cstr(w, "seqcst")) o->acquire = o->release = o->total = true;
    else return false;
    return true;
}

/* What may stand between the order and the type. A volatile access is done exactly as written anyway. */
static bool eat_modes(StrView *rest, Order *o) {
    while (sv_starts_with_cstr(*rest, "weak") || sv_starts_with_cstr(*rest, "volatile") ||
           sv_starts_with_cstr(*rest, "singlethread")) {
        StrView w = bi_word(rest);
        if (sv_eq_cstr(w, "singlethread")) o->one_thread = true;
        else if (!sv_eq_cstr(w, "weak") && !sv_eq_cstr(w, "volatile")) return false;
    }
    return true;
}

static uint32_t size_bits(BiType t) {
    return (t.lane_size == 1 ? 0u : t.lane_size == 2 ? 1u : t.lane_size == 4 ? 2u : 3u) << 30;
}
static bool usable(const Bi *b, BiType t) {
    if (t.literal || t.lanes != 1 || t.bits != t.lane_size * 8) return bi_unsupported(b);
    return true;
}
static bool open_address(const Bi *b) {
    BiType p;
    if (!bi_operand(b, 0, &p)) return false;
    if (!p.pointer) return bi_wrong(b);
    em_load(b->e, 11, bi_at(b, b->i->operands[0], 0), 8);
    return true;
}

static void fence(const Bi *b) { a_put(b, 0xD5033BBFu); }                /* dmb ish */
static void fence_loads(const Bi *b) { a_put(b, 0xD50339BFu); }          /* dmb ishld */

/* If x[expect] is in memory, puts x[next] there; what was there goes to x[expect]. Pairs are (n, n + 1), n even. */
static void compare_swap(const Bi *b, BiType t, Order o, int expect, int next) {
    uint32_t op = t.bits == 128 ? 0x48207C00u : 0x08A07C00u | size_bits(t);
    a_rrr(b, op | (o.acquire ? 1u << 22 : 0) | (o.release ? 1u << 15 : 0), next, 11, expect);
}

bool em_builtin_CMPXCHG(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, next, r, flag;
    Order o = {0};
    StrView rest = bi_rest(&b, "cmpxchg_");
    if (!bi_operand(&b, 1, &t) || !bi_operand(&b, 2, &next) || !bi_result(&b, 0, &r) || !bi_result(&b, 1, &flag))
        return false;
    if (!eat_order(&rest, &o) || !eat_order(&rest, &o) || !eat_modes(&rest, &o)) return bi_wrong(&b);
    if (!bi_same(t, next) || !bi_same(t, r) || flag.bits != 1 || flag.lanes != 1) return bi_wrong(&b);
    if (!usable(&b, t) || !open_address(&b)) return false;
    if (t.bits == 128) {
        bi_get_pair(&b, 0, 1, 1);
        bi_get_pair(&b, 14, 15, 2);
        a_mov(&b, 9, 0);
        a_mov(&b, 10, 1);
        compare_swap(&b, t, o, 0, 14);
        a_cmp(&b, 0, 9);
        a_ccmp(&b, 1, 10, 0, A_EQ);
        bi_set_pair(&b, 0, 1);
    } else {
        em_load(e, 0, bi_at(&b, i->operands[1], 0), t.size);
        em_load(e, 14, bi_at(&b, i->operands[2], 0), t.size);
        a_mov(&b, 9, 0);
        compare_swap(&b, t, o, 0, 14);
        a_cmp(&b, 0, 9);
        em_store(e, 0, bi_at(&b, i->results[0], 0), t.size);
    }
    a_cset(&b, 9, A_EQ);
    bi_set(&b, 9, flag, 0, t.size);
    return bi_done(&b);
}

/* ---- Read, modify, write ---- */

typedef enum Rmw {
    RMW_ADD = 0, RMW_CLEAR, RMW_XOR, RMW_OR, RMW_MAX, RMW_MIN, RMW_UMAX, RMW_UMIN,   /* as the instructions number them */
    RMW_SUB, RMW_AND, RMW_NAND, RMW_XCHG, RMW_NONE
} Rmw;

static Rmw find_rmw(StrView name) {
    static const struct { const char *name; Rmw op; } ops[] = {
        {"add", RMW_ADD}, {"sub", RMW_SUB}, {"and", RMW_AND}, {"nand", RMW_NAND}, {"or", RMW_OR}, {"xor", RMW_XOR},
        {"xchg", RMW_XCHG}, {"max", RMW_MAX}, {"min", RMW_MIN}, {"umax", RMW_UMAX}, {"umin", RMW_UMIN},
    };
    for (size_t k = 0; k < sizeof ops / sizeof *ops; k++)
        if (sv_eq_cstr(name, ops[k].name)) return ops[k].op;
    return RMW_NONE;
}

static void modify_nand_word(const Bi *b, BiType t, Order o) {
    em_load(b->e, 12, bi_at(b, b->i->operands[1], 0), t.size);
    em_load(b->e, 9, (EmMem){.base = 11, .offset = 0}, t.size);
    int again = em_label(b->e);
    em_place(b->e, again);
    a_mov(b, 0, 9);
    a_rrr(b, A_AND, 14, 9, 12);
    a_rrr(b, A_ORN, 14, 31, 14);
    if (t.bits < 64) a_ubfx(b, 14, 14, 0, t.bits);
    compare_swap(b, t, o, 0, 14);
    a_cmp(b, 0, 9);
    a_mov(b, 9, 0);
    em_jump_cond(b->e, A_NE, again);
    em_store(b->e, 9, bi_at(b, b->i->results[0], 0), t.size);
}

static void modify_word(const Bi *b, BiType t, Order o, Rmw op) {
    if (op == RMW_NAND) { modify_nand_word(b, t, o); return; }
    em_load(b->e, 9, bi_at(b, b->i->operands[1], 0), t.size);
    if (op == RMW_SUB) { a_rrr(b, A_SUB, 9, 31, 9); op = RMW_ADD; }
    if (op == RMW_AND) { a_rrr(b, A_ORN, 9, 31, 9); op = RMW_CLEAR; }
    uint32_t word = op == RMW_XCHG ? 0x38208000u : 0x38200000u | (uint32_t)op << 12;
    a_rrr(b, word | size_bits(t) | (o.acquire ? 1u << 23 : 0) | (o.release ? 1u << 22 : 0), 9, 11, 9);
    em_store(b->e, 9, bi_at(b, b->i->results[0], 0), t.size);
}

/* x14:x15 = x9:x10 op x12:x13 */
static void next_pair(const Bi *b, Rmw op) {
    uint32_t one = op == RMW_AND ? A_AND : op == RMW_OR ? A_ORR : A_EOR;
    switch (op) {
    case RMW_ADD: a_rrr(b, A_ADDS, 14, 9, 12); a_rrr(b, A_ADC, 15, 10, 13); return;
    case RMW_SUB: a_rrr(b, A_SUBS, 14, 9, 12); a_rrr(b, A_SBC, 15, 10, 13); return;
    case RMW_AND: case RMW_OR: case RMW_XOR:
        a_rrr(b, one, 14, 9, 12);
        a_rrr(b, one, 15, 10, 13);
        return;
    case RMW_NAND:
        a_rrr(b, A_AND, 14, 9, 12);
        a_rrr(b, A_ORN, 14, 31, 14);
        a_rrr(b, A_AND, 15, 10, 13);
        a_rrr(b, A_ORN, 15, 31, 15);
        return;
    case RMW_MAX: case RMW_MIN: case RMW_UMAX: case RMW_UMIN: {
        static const uint32_t keep[] = {A_GE, A_LT, A_HS, A_LO};
        a_cmp(b, 9, 12);
        a_rrr(b, A_SBCS, 31, 10, 13);
        a_csel(b, 14, 9, 12, keep[op - RMW_MAX]);
        a_csel(b, 15, 10, 13, keep[op - RMW_MAX]);
        return;
    }
    default: a_mov(b, 14, 12); a_mov(b, 15, 13); return;
    }
}

/* Tries until nobody else has written in between. The first look need not be atomic: the swap checks it. */
static void modify_pair(const Bi *b, BiType t, Order o, Rmw op) {
    bi_get_pair(b, 12, 13, 1);
    a_put(b, 0xA9400000u | 10u << 10 | a_rd(9, 11));                      /* ldp x9, x10, [x11] */
    int again = em_label(b->e);
    em_place(b->e, again);
    a_mov(b, 0, 9);
    a_mov(b, 1, 10);
    next_pair(b, op);
    compare_swap(b, t, o, 0, 14);
    a_cmp(b, 0, 9);
    a_ccmp(b, 1, 10, 0, A_EQ);
    a_mov(b, 9, 0);
    a_mov(b, 10, 1);
    em_jump_cond(b->e, A_NE, again);
    bi_set_pair(b, 9, 10);
}

bool em_builtin_ATOMIC_RMW(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, r;
    Order o = {0};
    StrView rest = bi_rest(&b, "atomicrmw_");
    if (!bi_operand(&b, 1, &t) || !bi_result(&b, 0, &r)) return false;
    Rmw op = find_rmw(bi_word(&rest));
    if (!eat_order(&rest, &o) || !eat_modes(&rest, &o) || !bi_same(t, r) || (t.fp && op != RMW_XCHG)) return bi_wrong(&b);
    if (op == RMW_NONE) return bi_unsupported(&b);
    if (!usable(&b, t) || !open_address(&b)) return false;
    if (t.bits == 128) modify_pair(&b, t, o, op);
    else modify_word(&b, t, o, op);
    return bi_done(&b);
}

/* ---- Load, store, fence ---- */

bool em_builtin_ATOMIC_LOAD(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t;
    Order o = {0};
    StrView rest = bi_rest(&b, "atomicload_");
    if (!bi_result(&b, 0, &t)) return false;
    if (!eat_order(&rest, &o) || !eat_modes(&rest, &o)) return bi_wrong(&b);
    if (!usable(&b, t) || !open_address(&b)) return false;
    if (t.bits == 128) {
        if (o.total) fence(&b);
        a_put(&b, 0xA9400000u | 10u << 10 | a_rd(9, 11));                /* ldp x9, x10, [x11] */
        if (o.total) fence(&b);
        else if (o.acquire) fence_loads(&b);
        bi_set_pair(&b, 9, 10);
        return bi_done(&b);
    }
    if (o.acquire) a_put(&b, 0x08DFFC00u | size_bits(t) | a_rd(9, 11));  /* ldar */
    else em_load(e, 9, (EmMem){.base = 11, .offset = 0}, t.size);
    em_store(e, 9, bi_at(&b, i->results[0], 0), t.size);
    return bi_done(&b);
}

bool em_builtin_ATOMIC_STORE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t;
    Order o = {0};
    StrView rest = bi_rest(&b, "atomicstore_");
    if (!bi_operand(&b, 1, &t)) return false;
    if (!eat_order(&rest, &o) || !eat_modes(&rest, &o)) return bi_wrong(&b);
    if (!usable(&b, t) || !open_address(&b)) return false;
    if (t.bits == 128) {
        bi_get_pair(&b, 9, 10, 1);
        if (o.release) fence(&b);
        a_put(&b, 0xA9000000u | 10u << 10 | a_rd(9, 11));                /* stp x9, x10, [x11] */
        if (o.total) fence(&b);
        return bi_done(&b);
    }
    em_load(e, 9, bi_at(&b, i->operands[1], 0), t.size);
    if (o.release) a_put(&b, 0x089FFC00u | size_bits(t) | a_rd(9, 11));  /* stlr */
    else em_store(e, 9, (EmMem){.base = 11, .offset = 0}, t.size);
    return bi_done(&b);
}

bool em_builtin_FENCE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    Order o = {0};
    StrView rest = bi_rest(&b, "fence_");
    if (!eat_order(&rest, &o) || !eat_modes(&rest, &o) || rest.len) return bi_wrong(&b);
    if (o.one_thread) return bi_done(&b);
    if (o.release) fence(&b);
    else if (o.acquire) fence_loads(&b);
    return bi_done(&b);
}
