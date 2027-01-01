#include "../compiler/sil_opt.h"
#include "../compiler/macho_emit.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static unsigned count_op(const SilFunction *f, SilOp op) {
    unsigned n = 0;
    for (uint32_t i = 0; i < f->count; ++i) n += f->insts[i].op == op;
    return n;
}

static SilOptStats optimize(SilFunction *f) {
    SilOptStats stats = {0};
    assert(sil_verify(f));
    assert(sil_optimize(f, &stats));
    assert(sil_verify(f));
    return stats;
}

/* Interpreter. */
/* A deliberately literal implementation provides a second execution
 * model. Every incoming PHI reads the state before any PHI is written. */
static uint64_t eval(const SilFunction *f, uint64_t a, uint64_t b) {
    assert(sil_verify(f));
    uint64_t *values = calloc(f->count, sizeof(*values));
    uint64_t *phis = calloc(f->count, sizeof(*phis));
    assert(values && phis);
    uint64_t slots[SIL_SLOT_COUNT] = {0};
    uint32_t block = 0, pred = UINT32_MAX;
    for (unsigned visits = 0; visits < 1000000; ++visits) {
        SilBlock bb = f->blocks[block];
        uint32_t end = bb.first + bb.count;
        for (uint32_t i = bb.first; i < end; ++i) {
            const SilInst *v = &f->insts[i];
            if (v->op == SIL_PHI) phis[i] = values[(uint32_t)v->imm == pred ? v->a : v->b];
        }
        pred = block;
        for (uint32_t i = bb.first; i < end; ++i) {
            const SilInst *v = &f->insts[i];
            uint64_t x = v->a < f->count ? values[v->a] : 0;
            uint64_t y = v->b < f->count ? values[v->b] : 0;
            uint64_t r = 0;
            switch (v->op) {
                case SIL_ARG: r = v->imm ? b : a; break;
                case SIL_CONST: r = v->imm; break;
                case SIL_PHI: r = phis[i]; break;
                case SIL_COPY: r = x; break;
                case SIL_ADD: r = x + y; break;
                case SIL_SUB: r = x - y; break;
                case SIL_MUL: r = x * y; break;
                case SIL_AND: r = x & y; break;
                case SIL_OR: r = x | y; break;
                case SIL_XOR: r = x ^ y; break;
                case SIL_EQ: r = x == y; break;
                case SIL_SLT:
                    r = f->insts[v->a].type == SIL_I32 ? (int32_t)x < (int32_t)y
                                                        : (int64_t)x < (int64_t)y;
                    break;
                case SIL_LOAD: r = slots[v->imm]; break;
                case SIL_ELEMENT: {
                    size_t width = v->type == SIL_I64 ? 8 : 4;
                    memcpy(&r, (const uint8_t *)(uintptr_t)x + y * width, width);
                    break;
                }
                case SIL_STORE: slots[v->imm] = x; break;
                case SIL_VCALL: case SIL_CALL: {
                    uint32_t id = (uint32_t)v->imm;
                    if (v->op == SIL_VCALL) {
                        const SilDispatch *s = &f->dispatch[id];
                        id = s->kind == SIL_OPEN ? s->fallback : s->target;
                    }
                    r = eval(f->callees[id], x, y);
                    break;
                }
                case SIL_NOP: case SIL_RETAIN: case SIL_RELEASE: break;
                case SIL_JUMP: block = (uint32_t)v->imm; break;
                case SIL_BRANCH: block = x ? v->b : (uint32_t)v->imm; break;
                case SIL_RETURN:
                    free(values);
                    free(phis);
                    return f->result == SIL_VOID ? 0 : x;
            }
            values[i] = v->type == SIL_I32 ? (uint32_t)r : v->type == SIL_BOOL ? r & 1u : r;
        }
    }
    abort();
}

/* Loop tests. */
static unsigned loop_ops(const SilFunction *f, uint32_t b, SilOp op) {
    unsigned n = 0;
    SilBlock bb = f->blocks[b];
    for (uint32_t i = bb.first; i < bb.first + bb.count; ++i) n += f->insts[i].op == op;
    return n;
}

static void loop_compare(const SilFunction *original, const SilFunction *optimized) {
    static const uint64_t values[] = {
        0, 1, 19, UINT32_MAX, UINT64_MAX, UINT64_C(0x7fffffff7ffffffe),
        UINT64_C(0x8000000080000001), UINT64_C(0xbeef0000abcdefff)
    };
    for (uint64_t n = 0; n <= 11; ++n) {
        for (size_t i = 0; i < LENGTH(values); ++i) {
            uint64_t x = values[i];
            assert(eval(original, n, x) == eval(optimized, n, x));
        }
    }
}

static void loop_affine(SilType type, SilOp op, unsigned room) {
    /* The induction variable may wrap independently of the trip counter.
     * The backedge and preheader operands of its PHI are reversed. */
    SilInst code[24] = {
        {SIL_ARG, type, 0, 0, 0}, {SIL_ARG, type, 0, 0, 1},
        {SIL_CONST, type, 0, 0, 0}, {SIL_CONST, type, 0, 0, 1},
        {SIL_CONST, type, 0, 0, UINT64_MAX - 2}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, type, 2, 14, SIL_PREDS(0, 2)},
        {SIL_PHI, type, 15, 1, SIL_PREDS(2, 0)},
        {SIL_PHI, type, 2, 13, SIL_PREDS(0, 2)},
        {SIL_SLT, SIL_BOOL, 6, 0, 0}, {SIL_BRANCH, SIL_VOID, 9, 2, 3},
        {SIL_CONST, type, 0, 0, UINT64_C(0x80000000fffffffb)},
        {SIL_MUL, type, 11, 7, 0}, {SIL_XOR, type, 8, 12, 0},
        {SIL_ADD, type, 6, 3, 0}, {op, type, 7, 4, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 1}, {SIL_RETURN, SIL_VOID, 8, 0, 0}
    };
    SilBlock blocks[] = {{0, 6}, {6, 5}, {11, 6}, {17, 1}};
    SilFunction f = {
        .insts = code, .count = 18, .capacity = 18 + room, .blocks = blocks,
        .block_count = LENGTH(blocks), .result = type, .params = {type, type}, .param_count = 2
    };
    SilInst before[LENGTH(code)];
    SilBlock layout[LENGTH(blocks)];
    SilFunction original = f;
    original.insts = memcpy(before, code, sizeof(code));
    original.blocks = memcpy(layout, blocks, sizeof(blocks));
    SilOptStats s = optimize(&f);
    bool reduce = room >= 3 && (op == SIL_ADD || op == SIL_SUB);
    assert(s.hoisted && s.reduced == (unsigned)reduce);
    assert(loop_ops(&f, 2, SIL_MUL) == !reduce);
    /* The original induction variable becomes dead after reduction. */
    assert(count_op(&f, SIL_PHI) == 3);
    assert(f.count <= f.capacity);
    loop_compare(&original, &f);
    s = optimize(&f);
    assert(!s.hoisted && !s.reduced);
    loop_compare(&original, &f);
}

static void loop_self(void) {
    /* Header and latch are the same block. Both products in the preheader
     * simplify to existing values, so one spare instruction suffices. */
    SilInst code[12] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 2, 7, SIL_PREDS(0, 1)},
        {SIL_MUL, SIL_I64, 1, 5, 0}, {SIL_ADD, SIL_I64, 3, 5, 0},
        {SIL_SLT, SIL_BOOL, 7, 0, 0}, {SIL_BRANCH, SIL_VOID, 8, 1, 2},
        {SIL_RETURN, SIL_VOID, 6, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 5}, {10, 1}};
    SilFunction f = {
        .insts = code, .count = 11, .capacity = LENGTH(code), .blocks = blocks,
        .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    SilOptStats s = optimize(&f);
    assert(s.reduced == 1 && !count_op(&f, SIL_MUL) && count_op(&f, SIL_PHI) == 2);
    for (uint64_t i = 0; i < 32; ++i)
        assert(eval(&f, i, UINT64_MAX - 2) == (i ? i - 1 : 0) * (UINT64_MAX - 2));
}

static void loop_nested(void) {
    /* Blocks 4 and 5 execute in reverse layout order. The inner invariant
     * depends on the outer PHI, while its inputs can move to block zero. */
    SilInst code[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 2, 21, SIL_PREDS(0, 6)},
        {SIL_PHI, SIL_I64, 2, 11, SIL_PREDS(0, 6)},
        {SIL_SLT, SIL_BOOL, 5, 0, 0}, {SIL_BRANCH, SIL_VOID, 7, 2, 7},
        {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_PHI, SIL_I64, 2, 16, SIL_PREDS(2, 4)},
        {SIL_PHI, SIL_I64, 6, 15, SIL_PREDS(2, 4)},
        {SIL_SLT, SIL_BOOL, 10, 0, 0}, {SIL_BRANCH, SIL_VOID, 12, 5, 6},
        {SIL_ADD, SIL_I64, 5, 19, 0}, {SIL_ADD, SIL_I64, 11, 14, 0},
        {SIL_ADD, SIL_I64, 10, 3, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_CONST, SIL_I64, 0, 0, 77}, {SIL_XOR, SIL_I64, 1, 18, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 4},
        {SIL_ADD, SIL_I64, 5, 3, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_RETURN, SIL_VOID, 6, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 4}, {9, 1}, {10, 4}, {14, 4}, {18, 3}, {21, 2}, {23, 1}};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    SilInst before[LENGTH(code)];
    SilBlock layout[LENGTH(blocks)];
    SilFunction original = f;
    original.insts = memcpy(before, code, sizeof(code));
    original.blocks = memcpy(layout, blocks, sizeof(blocks));
    SilOptStats s = optimize(&f);
    assert(s.hoisted >= 3 && loop_ops(&f, 0, SIL_XOR) == 1 && loop_ops(&f, 2, SIL_ADD) == 1);
    loop_compare(&original, &f);
    assert(!optimize(&f).hoisted);
}

static void loop_effects(void) {
    /* A load observes the preceding iteration's store. Calls receive the
     * same argument on every iteration but are still observable. */
    SilInst body[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 0},
        {SIL_SLT, SIL_BOOL, 0, 1, 0}, {SIL_BRANCH, SIL_VOID, 2, 1, 2},
        {SIL_RETURN, SIL_VOID, 1, 0, 0}, {SIL_RETURN, SIL_VOID, 0, 0, 0}
    };
    SilBlock bb[] = {{0, 4}, {4, 1}, {5, 1}};
    SilFunction callee = {
        .insts = body, .count = LENGTH(body), .capacity = LENGTH(body), .blocks = bb,
        .block_count = LENGTH(bb), .result = SIL_I64, .params = {SIL_I64}, .param_count = 1
    };
    const SilFunction *targets[] = {&callee};
    SilDispatch site = {0, 0, SIL_OPEN};
    SilInst code[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 2, 13, SIL_PREDS(0, 2)},
        {SIL_SLT, SIL_BOOL, 5, 0, 0}, {SIL_BRANCH, SIL_VOID, 6, 2, 3},
        {SIL_LOAD, SIL_I64, 0, 0, 7}, {SIL_XOR, SIL_I64, 1, 3, 0},
        {SIL_VCALL, SIL_I64, 9, 0, 0}, {SIL_ADD, SIL_I64, 8, 10, 0},
        {SIL_STORE, SIL_VOID, 11, 0, 7}, {SIL_ADD, SIL_I64, 5, 3, 0},
        {SIL_CALL, SIL_I64, 1, 0, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_LOAD, SIL_I64, 0, 0, 7}, {SIL_RETURN, SIL_VOID, 16, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 3}, {8, 8}, {16, 2}};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code), .blocks = blocks,
        .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2, .callees = targets,
        .callee_count = 1, .dispatch = &site, .dispatch_count = 1
    };
    SilOptStats s = optimize(&f);
    assert(s.hoisted && loop_ops(&f, 0, SIL_XOR) == 1);
    assert(loop_ops(&f, 2, SIL_LOAD) == 1 && loop_ops(&f, 2, SIL_STORE) == 1);
    assert(loop_ops(&f, 2, SIL_VCALL) == 1 && loop_ops(&f, 2, SIL_CALL) == 1);
    for (uint64_t i = 0; i < 18; ++i)
        assert(eval(&f, i, i * i) == i * ((i * i) ^ 1));
}

static void loop_multiple_latches(bool shared_entry) {
    /* Two latches increment the same private slot by different amounts.
     * The entry is usable as a preheader only in the unguarded form. */
    SilInst code[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 1}, {SIL_CONST, SIL_I64, 0, 0, 0},
        {SIL_SLT, SIL_BOOL, 3, 0, 0}, {SIL_BRANCH, SIL_VOID, 4, 1, 5},
        {SIL_LOAD, SIL_I64, 0, 0, 2}, {SIL_SLT, SIL_BOOL, 6, 0, 0},
        {SIL_BRANCH, SIL_VOID, 7, 2, 5},
        {SIL_XOR, SIL_I64, 1, 2, 0}, {SIL_SLT, SIL_BOOL, 6, 9, 0},
        {SIL_BRANCH, SIL_VOID, 10, 3, 4},
        {SIL_ADD, SIL_I64, 6, 2, 0}, {SIL_STORE, SIL_VOID, 12, 0, 2},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_ADD, SIL_I64, 6, 2, 0}, {SIL_ADD, SIL_I64, 15, 2, 0},
        {SIL_STORE, SIL_VOID, 16, 0, 2}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_LOAD, SIL_I64, 0, 0, 2}, {SIL_RETURN, SIL_VOID, 19, 0, 0}
    };
    if (!shared_entry) code[5] = (SilInst){SIL_JUMP, SIL_VOID, 0, 0, 1};
    SilBlock blocks[] = {{0, 6}, {6, 3}, {9, 3}, {12, 3}, {15, 4}, {19, 2}};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code), .blocks = blocks,
        .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    SilInst before[LENGTH(code)];
    SilBlock layout[LENGTH(blocks)];
    SilFunction original = f;
    original.insts = memcpy(before, code, sizeof(code));
    original.blocks = memcpy(layout, blocks, sizeof(blocks));
    SilOptStats s = optimize(&f);
    assert(s.hoisted == (size_t)!shared_entry && !s.reduced);
    assert(loop_ops(&f, shared_entry ? 2 : 0, SIL_XOR) == 1);
    loop_compare(&original, &f);
}

static void test_loops(void) {
    for (unsigned t = 0; t < 2; ++t) {
        SilType type = t ? SIL_I32 : SIL_I64;
        loop_affine(type, SIL_ADD, 3);
        loop_affine(type, SIL_SUB, 3);
        loop_affine(type, SIL_ADD, 0);
        loop_affine(type, SIL_SUB, 2);
        loop_affine(type, SIL_XOR, 3);
    }
    loop_self();
    loop_nested();
    loop_effects();
    loop_multiple_latches(false);
    loop_multiple_latches(true);
}

/* Ownership tests. */
static void ownership_diamonds(void) {
    const SilFunction opaque = {.result=SIL_VOID};
    const SilFunction *targets[] = {&opaque};
    const SilDispatch dispatch[] = {{0, 0, SIL_OPEN}};
    enum { SPLIT, MERGE, MISSING, EXTRA, DIRECT, VIRTUAL, ESCAPING };
    for (unsigned test = SPLIT; test <= ESCAPING; ++test) {
        SilInst code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_ARG, SIL_BOOL, 0, 0, 1},
            {SIL_RETAIN, SIL_VOID, 0, 0, 0}, {SIL_BRANCH, SIL_VOID, 1, 1, 2},
            {SIL_NOP, SIL_VOID, 0, 0, 0}, {SIL_RELEASE, SIL_VOID, 0, 0, 0},
            {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_RELEASE, SIL_VOID, 0, 0, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_NOP, SIL_VOID, 0, 0, 0}, {SIL_RETURN, SIL_VOID, 0, 0, 0}
        };
        SilBlock blocks[] = {{0,4}, {4,3}, {7,2}, {9,2}};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_VOID,
            .params={SIL_PTR, SIL_BOOL}, .param_count=2, .nonescaping=test != ESCAPING,
            .callees=targets, .callee_count=1, .dispatch=dispatch, .dispatch_count=1
        };
        if (test == MERGE || test == EXTRA) {
            code[2].op = SIL_NOP;
            code[5].op = SIL_RETAIN;
            code[7].op = test == MERGE ? SIL_RETAIN : SIL_NOP;
            code[9].op = SIL_RELEASE;
        }
        if (test == MISSING) code[7].op = SIL_NOP;
        if (test == DIRECT || test == VIRTUAL) code[4].op = test == DIRECT ? SIL_CALL : SIL_VCALL;
        unsigned retains = count_op(&f, SIL_RETAIN), releases = count_op(&f, SIL_RELEASE);
        SilOptStats stats = optimize(&f);
        bool safe = test == SPLIT || test == MERGE;
        assert(stats.arc_pairs == (safe ? retains : 0));
        assert(count_op(&f, SIL_RETAIN) == (safe ? 0 : retains));
        assert(count_op(&f, SIL_RELEASE) == (safe ? 0 : releases));
    }
}

static void ownership_nested(void) {
    /* Two independent guarantees can overlap. A mixed PHI cannot be
     * used as proof that a release matches one specific argument. */
    for (unsigned mixed = 0; mixed < 2; ++mixed) {
        SilInst code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_ARG, SIL_PTR, 0, 0, 1},
            {SIL_EQ, SIL_BOOL, 0, 1, 0}, {SIL_RETAIN, SIL_VOID, 0, 0, 0},
            {SIL_RETAIN, SIL_VOID, 1, 0, 0}, {SIL_BRANCH, SIL_VOID, 2, 1, 2},
            {SIL_JUMP, SIL_VOID, 0, 0, 3}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_PHI, SIL_PTR, 0, mixed, SIL_PREDS(1, 2)},
            {SIL_RELEASE, SIL_VOID, 8, 0, 0}, {SIL_RELEASE, SIL_VOID, 1, 0, 0},
            {SIL_RETURN, SIL_VOID, 0, 0, 0}
        };
        SilBlock blocks[] = {{0,6}, {6,1}, {7,1}, {8,4}};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_VOID,
            .params={SIL_PTR, SIL_PTR}, .param_count=2, .nonescaping=3
        };
        SilOptStats stats = optimize(&f);
        assert(stats.arc_pairs == (mixed ? 0 : 2));
    }
    enum { DEPTH = 256 };
    SilInst code[2 * DEPTH + 3] = {{SIL_ARG, SIL_PTR, 0, 0, 0}};
    for (unsigned i = 0; i < DEPTH; ++i) {
        code[i + 1] = (SilInst){SIL_RETAIN, SIL_VOID, 0, 0, 0};
        code[i + DEPTH + 2] = (SilInst){SIL_RELEASE, SIL_VOID, 0, 0, 0};
    }
    code[DEPTH + 1] = (SilInst){SIL_JUMP, SIL_VOID, 0, 0, 1};
    code[2 * DEPTH + 2] = (SilInst){SIL_RETURN, SIL_VOID, 0, 0, 0};
    SilBlock blocks[] = {{0,DEPTH + 2}, {DEPTH + 2, DEPTH + 1}};
    SilFunction f = {
        .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
        .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_VOID,
        .params={SIL_PTR}, .param_count=1, .nonescaping=1
    };
    assert(optimize(&f).arc_pairs == DEPTH);
    assert(!count_op(&f, SIL_RETAIN) && !count_op(&f, SIL_RELEASE));
}

static void ownership_backedges(void) {
    for (unsigned repeated = 0; repeated < 2; ++repeated) {
        SilInst code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_ARG, SIL_BOOL, 0, 0, 1},
            {SIL_RETAIN, SIL_VOID, 0, 0, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
            {SIL_PHI, SIL_PTR, 0, 4, SIL_PREDS(0,2)},
            {SIL_NOP, SIL_VOID, 0, 0, 0}, {SIL_BRANCH, SIL_VOID, 1, 2, 3},
            {SIL_JUMP, SIL_VOID, 0, 0, 1},
            {SIL_RELEASE, SIL_VOID, 4, 0, 0}, {SIL_RETURN, SIL_VOID, 0, 0, 0}
        };
        if (repeated) {
            code[5] = code[8];
            code[8].op = SIL_NOP;
        }
        SilBlock blocks[] = {{0,4},{4,3},{7,1},{8,2}};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_VOID,
            .params={SIL_PTR, SIL_BOOL}, .param_count=2, .nonescaping=1
        };
        assert(optimize(&f).arc_pairs == !repeated);
        assert(count_op(&f, SIL_RELEASE) == repeated);
    }
}

static void ownership_slots(void) {
    SilInst code[] = {
        {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_STORE, SIL_VOID, 0, 0, 63},
        {SIL_LOAD, SIL_PTR, 0, 0, 63}, {SIL_RETAIN, SIL_VOID, 2, 0, 0},
        {SIL_RELEASE, SIL_VOID, 0, 0, 0}, {SIL_LOAD, SIL_I64, 0, 0, 0},
        {SIL_CONST, SIL_I64, 0, 0, 9}, {SIL_STORE, SIL_VOID, 6, 0, 0},
        {SIL_RETURN, SIL_VOID, 5, 0, 0}
    };
    SilBlock block = {0, LENGTH(code)};
    SilFunction f = {
        .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
        .blocks=&block, .block_count=1, .result=SIL_I64,
        .params={SIL_PTR}, .param_count=1, .nonescaping=1
    };
    code[2].imm = SIL_SLOT_COUNT;
    assert(!sil_verify(&f));
    code[2].imm = 63;
    code[5].imm = 63;
    assert(!sil_verify(&f));
    code[5].imm = 0;
    assert(eval(&f, 32, 0) == 0);
    SilOptStats stats = optimize(&f);
    assert(stats.forwarded == 2 && stats.dead_stores == 2 && stats.arc_pairs == 1);
    assert(!count_op(&f, SIL_STORE) && !count_op(&f, SIL_LOAD));
    assert(eval(&f, 32, 0) == 0);
    assert(!optimize(&f).forwarded);
}

static void ownership_slot_paths(void) {
    /* Only one incoming definition can be forwarded at a join. Equal
     * sibling constants can instead be materialized in the join itself. */
    enum { DIFFERENT, SAME, PARTIAL, DOMINATING };
    for (unsigned test = DIFFERENT; test <= DOMINATING; ++test) {
        SilInst code[] = {
            {SIL_ARG, SIL_BOOL, 0, 0, 0}, {SIL_ARG, SIL_I32, 0, 0, 1},
            {SIL_STORE, SIL_VOID, 1, 0, 19}, {SIL_BRANCH, SIL_VOID, 0, 1, 2},
            {SIL_CONST, SIL_I32, 0, 0, 3}, {SIL_STORE, SIL_VOID, 4, 0, 19},
            {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_CONST, SIL_I32, 0, 0, 5}, {SIL_STORE, SIL_VOID, 7, 0, 19},
            {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_LOAD, SIL_I32, 0, 0, 19}, {SIL_LOAD, SIL_I32, 0, 0, 19},
            {SIL_ADD, SIL_I32, 10, 11, 0}, {SIL_RETURN, SIL_VOID, 12, 0, 0}
        };
        if (test == SAME) code[7].imm = 3;
        if (test == PARTIAL) code[8].op = SIL_NOP;
        if (test == DOMINATING) code[5].a = code[8].a = 1;
        SilBlock blocks[] = {{0,4},{4,3},{7,3},{10,4}};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I32,
            .params={SIL_BOOL, SIL_I32}, .param_count=2
        };
        uint64_t a = eval(&f, 0, UINT32_MAX), b = eval(&f, 1, UINT32_MAX);
        SilOptStats stats = optimize(&f);
        assert(eval(&f, 0, UINT32_MAX) == a && eval(&f, 1, UINT32_MAX) == b);
        bool same = test == SAME || test == DOMINATING;
        assert(stats.forwarded == (same ? 2u : 1u));
        assert(count_op(&f, SIL_LOAD) == !same);
        assert(count_op(&f, SIL_STORE) == (same ? 0u : 2u));
        assert(stats.dead_stores == (same ? 3u : test == PARTIAL ? 0u : 1u));
    }
}

static void ownership_slot_loop(void) {
    SilInst code[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_LOAD, SIL_I64, 0, 0, 63}, {SIL_SLT, SIL_BOOL, 3, 0, 0},
        {SIL_BRANCH, SIL_VOID, 4, 2, 3},
        {SIL_ADD, SIL_I64, 3, 1, 0}, {SIL_STORE, SIL_VOID, 6, 0, 63},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_LOAD, SIL_I64, 0, 0, 63}, {SIL_RETURN, SIL_VOID, 9, 0, 0}
    };
    SilBlock blocks[] = {{0,3},{3,3},{6,3},{9,2}};
    SilFunction f = {
        .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
        .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I64,
        .params={SIL_I64}, .param_count=1
    };
    assert(eval(&f, 11, 0) == 11);
    SilOptStats stats = optimize(&f);
    assert(stats.forwarded == 1 && !stats.dead_stores);
    assert(count_op(&f, SIL_LOAD) == 1 && count_op(&f, SIL_STORE) == 1);
    for (unsigned n = 0; n <= 32; ++n) assert(eval(&f, n, 0) == n);
}

static void ownership_slot_barriers(void) {
    const SilFunction opaque = {.result=SIL_VOID};
    const SilFunction *targets[] = {&opaque};
    const SilDispatch dispatch[] = {{0, 0, SIL_OPEN}};
    for (unsigned direct = 0; direct < 2; ++direct) {
        SilInst code[] = {
            {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_STORE, SIL_VOID, 0, 0, 6},
            {SIL_CALL, SIL_VOID, 0, 0, 0}, {SIL_LOAD, SIL_I64, 0, 0, 6},
            {SIL_RETURN, SIL_VOID, 3, 0, 0}
        };
        if (!direct) code[2].op = SIL_VCALL;
        SilBlock block = {0,LENGTH(code)};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=&block, .block_count=1, .result=SIL_I64,
            .params={SIL_I64}, .param_count=1, .callees=targets, .callee_count=1,
            .dispatch=dispatch, .dispatch_count=1
        };
        SilOptStats stats = optimize(&f);
        assert(!stats.forwarded && !stats.dead_stores);
        assert(count_op(&f, SIL_LOAD) && count_op(&f, SIL_STORE));
    }
}

/* Two backedges can make the chosen slot representative alternate
 * between the entry zero and an equivalent explicit store. A distinct
 * value on the same graph must keep the load at the join. */
static void ownership_slot_cycle(void) {
    for (unsigned value = 0; value <= 1; ++value) {
        SilInst code[] = {
            {SIL_ARG, SIL_BOOL, 0, 0, 0}, {SIL_ARG, SIL_BOOL, 0, 0, 1},
            {SIL_JUMP, SIL_VOID, 0, 0, 1},
            {SIL_BRANCH, SIL_VOID, 0, 5, 2},
            {SIL_CONST, SIL_I64, 0, 0, value}, {SIL_STORE, SIL_VOID, 4, 0, 0},
            {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_BRANCH, SIL_VOID, 1, 6, 4},
            {SIL_BRANCH, SIL_VOID, 0, 5, 1},
            {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_LOAD, SIL_I64, 0, 0, 0}, {SIL_RETURN, SIL_VOID, 10, 0, 0}
        };
        SilBlock blocks[] = {{0,3},{3,1},{4,3},{7,1},{8,1},{9,1},{10,2}};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I64,
            .params={SIL_BOOL, SIL_BOOL}, .param_count=2
        };
        assert(eval(&f, 0, 1) == value && eval(&f, 1, 1) == 0);
        SilOptStats stats = optimize(&f);
        assert(stats.forwarded == !value && stats.dead_stores == !value);
        assert(count_op(&f, SIL_LOAD) == value && count_op(&f, SIL_STORE) == value);
        assert(eval(&f, 0, 1) == value && eval(&f, 1, 1) == 0);
        assert(!optimize(&f).forwarded);
    }
}

static void test_ownership(void) {
    ownership_diamonds();
    ownership_nested();
    ownership_backedges();
    ownership_slots();
    ownership_slot_paths();
    ownership_slot_loop();
    ownership_slot_barriers();
    ownership_slot_cycle();
}

/* Call tests. */
/* A constant from the caller selects a path and the corresponding input
 * of a reversed PHI. The open thunk deliberately computes another value. */
static void test_call_dispatch(void) {
    SilInst leaf[] = {
        {SIL_ARG, SIL_I32, 0, 0, 0}, {SIL_ARG, SIL_I32, 0, 0, 1},
        {SIL_CONST, SIL_I32, 0, 0, 0}, {SIL_SLT, SIL_BOOL, 1, 2, 0},
        {SIL_BRANCH, SIL_VOID, 3, 2, 1},
        {SIL_CONST, SIL_I32, 0, 0, 7}, {SIL_SUB, SIL_I32, 0, 5, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_CONST, SIL_I32, 0, 0, 7}, {SIL_ADD, SIL_I32, 0, 8, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_PHI, SIL_I32, 9, 6, SIL_PREDS(2, 1)}, {SIL_RETURN, SIL_VOID, 11, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 3}, {8, 3}, {11, 2}};
    SilFunction target = {
        .insts = leaf, .count = LENGTH(leaf), .capacity = LENGTH(leaf),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I32,
        .params = {SIL_I32, SIL_I32}, .param_count = 2
    };
    SilInst identity[] = {{SIL_ARG, SIL_I32, 0, 0, 0}, {SIL_RETURN, SIL_VOID, 0, 0, 0}};
    SilBlock ib = {0, LENGTH(identity)};
    SilFunction fallback = target;
    fallback.insts = identity;
    fallback.count = fallback.capacity = ib.count;
    fallback.blocks = &ib;
    fallback.block_count = 1;
    const SilFunction *callees[] = {&fallback, &target};
    for (unsigned kind = SIL_OPEN; kind <= SIL_MONOMORPHIC; ++kind) {
        SilDispatch site = {0, 1, (SilDispatchKind)kind};
        for (unsigned scenario = 0; scenario < 4; ++scenario) {
            bool dynamic = scenario == 2, tight = scenario == 3;
            SilInst code[10] = {
                {SIL_ARG, SIL_I32, 0, 0, 0},
                {dynamic ? SIL_ARG : SIL_CONST, SIL_I32, 0, 0, dynamic ? 1u : scenario * 2u},
                {SIL_CONST, SIL_I32, 0, 0, 1}, {SIL_SUB, SIL_I32, 1, 2, 0},
                {SIL_VCALL, SIL_I32, 0, 3, 0}, {SIL_RETURN, SIL_VOID, 4, 0, 0}
            };
            SilBlock block = {0, 6};
            SilFunction f = {
                .insts = code, .count = 6, .capacity = tight ? 6 : LENGTH(code),
                .blocks = &block, .block_count = 1, .result = SIL_I32,
                .params = {SIL_I32, SIL_I32}, .param_count = 2,
                .callees = callees, .callee_count = LENGTH(callees),
                .dispatch = &site, .dispatch_count = 1
            };
            uint64_t before[9];
            for (unsigned i = 0; i < LENGTH(before); ++i)
                before[i] = eval(&f, UINT32_MAX - i, i);
            SilOptStats s = optimize(&f);
            bool closed = kind != SIL_OPEN;
            assert(s.devirtualized == (size_t)closed);
            assert(s.inlined == (size_t)(closed && !dynamic && !tight));
            assert(count_op(&f, SIL_VCALL) == (unsigned)!closed);
            assert(count_op(&f, SIL_CALL) == (unsigned)(closed && (dynamic || tight)));
            for (unsigned i = 0; i < LENGTH(before); ++i)
                assert(eval(&f, UINT32_MAX - i, i) == before[i]);
        }
    }
    assert(target.count == LENGTH(leaf) && leaf[4].op == SIL_BRANCH && leaf[11].op == SIL_PHI);
}

static void test_call_slots(void) {
    SilInst leaf[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_LOAD, SIL_I64, 0, 0, 3},
        {SIL_STORE, SIL_VOID, 0, 0, 3}, {SIL_LOAD, SIL_I64, 0, 0, 3},
        {SIL_ADD, SIL_I64, 1, 3, 0}, {SIL_RETURN, SIL_VOID, 4, 0, 0}
    };
    SilBlock lb = {0, LENGTH(leaf)};
    SilFunction callee = {
        .insts = leaf, .count = LENGTH(leaf), .capacity = LENGTH(leaf),
        .blocks = &lb, .block_count = 1, .result = SIL_I64,
        .params = {SIL_I64}, .param_count = 1
    };
    const SilFunction *callees[] = {&callee};
    /* The caller's slot 3 stays live across both invocations. The result
     * block precedes the calls in storage, so it needs a forward ID fixup. */
    SilInst code[16] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 39},
        {SIL_STORE, SIL_VOID, 1, 0, 3}, {SIL_JUMP, SIL_VOID, 0, 0, 2},
        {SIL_LOAD, SIL_I64, 0, 0, 3}, {SIL_ADD, SIL_I64, 8, 4, 0},
        {SIL_RETURN, SIL_VOID, 5, 0, 0},
        {SIL_CALL, SIL_I64, 0, 0, 0}, {SIL_CALL, SIL_I64, 7, 0, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 1}
    };
    SilBlock blocks[] = {{0, 4}, {4, 3}, {7, 3}};
    SilFunction f = {
        .insts = code, .count = 10, .capacity = LENGTH(code),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64}, .param_count = 1, .callees = callees, .callee_count = 1
    };
    assert(eval(&f, 11, 0) == 50);
    SilOptStats s = optimize(&f);
    assert(s.inlined == 2 && count_op(&f, SIL_CALL) == 0);
    assert(eval(&f, 11, 0) == 50 && eval(&f, UINT64_MAX, 0) == 38);
}

static void test_call_effects(void) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        SilType result = mode == 2 ? SIL_PTR : SIL_VOID;
        SilInst leaf[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_COPY, SIL_PTR, 0, 0, 0},
            {SIL_RETAIN, SIL_VOID, 1, 0, 0}, {SIL_RELEASE, SIL_VOID, 1, 0, 0},
            {SIL_RETURN, SIL_VOID, 1, 0, 0}
        };
        if (!mode) leaf[2] = leaf[3] = (SilInst){0};
        SilBlock lb = {0, LENGTH(leaf)};
        SilFunction callee = {
            .insts = leaf, .count = LENGTH(leaf), .capacity = LENGTH(leaf),
            .blocks = &lb, .block_count = 1, .result = result,
            .params = {SIL_PTR}, .param_count = 1
        };
        const SilFunction *targets[] = {&callee};
        SilInst code[8] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_CALL, result, 0, 0, 0},
            {SIL_RETURN, SIL_VOID, 1, 0, 0}
        };
        SilBlock bb = {0, 3};
        SilFunction f = {
            .insts = code, .count = 3, .capacity = LENGTH(code),
            .blocks = &bb, .block_count = 1, .result = result,
            .params = {SIL_PTR}, .param_count = 1, .callees = targets, .callee_count = 1
        };
        SilOptStats s = optimize(&f);
        assert(s.inlined == 1 && !count_op(&f, SIL_CALL));
        assert(count_op(&f, SIL_RETAIN) == (unsigned)(mode != 0));
        assert(count_op(&f, SIL_RELEASE) == (unsigned)(mode != 0));
        if (mode) {
            assert(code[1].op == SIL_RETAIN && code[2].op == SIL_RELEASE);
            assert(code[1].a == 0 && code[2].a == 0);
        }
        assert(eval(&f, 321, 0) == (mode == 2 ? 321 : 0));
    }
}

static void test_call_barriers(void) {
    /* A reachable backedge without a proven exit must remain a call. */
    SilInst loop[] = {{SIL_JUMP, SIL_VOID, 0, 0, 1}, {SIL_JUMP, SIL_VOID, 0, 0, 1}};
    SilBlock blocks[] = {{0, 1}, {1, 1}};
    SilFunction callee = {
        .insts = loop, .count = LENGTH(loop), .capacity = LENGTH(loop),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_VOID
    };
    const SilFunction *targets[] = {&callee};
    SilInst code[] = {{SIL_CALL, SIL_VOID, 0, 0, 0}, {SIL_RETURN, SIL_VOID, 0, 0, 0}};
    SilBlock bb = {0, LENGTH(code)};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code),
        .blocks = &bb, .block_count = 1, .result = SIL_VOID,
        .callees = targets, .callee_count = 1
    };
    assert(sil_verify(&callee));
    assert(!optimize(&f).inlined && count_op(&f, SIL_CALL) == 1);
    targets[0] = &f;
    assert(!optimize(&f).inlined && count_op(&f, SIL_CALL) == 1);
    targets[0] = &callee;
    loop[0].imm = 99;
    assert(!sil_verify(&callee));
    assert(!optimize(&f).inlined && count_op(&f, SIL_CALL) == 1);
}

static void test_call_limits(void) {
    /* A trace of 24 additions just fits the cost budget. Copies in longer
     * bodies cost nothing after alias resolution. */
    const unsigned steps[] = {24, 25, 46, 47};
    for (unsigned i = 0; i < LENGTH(steps); ++i) {
        SilInst body[49] = {{SIL_ARG, SIL_I64, 0, 0, 0}};
        SilOp op = i < 2 ? SIL_ADD : SIL_COPY;
        for (unsigned j = 1; j <= steps[i]; ++j)
            body[j] = (SilInst){op, SIL_I64, j - 1, 0, 0};
        body[steps[i] + 1] = (SilInst){SIL_RETURN, SIL_VOID, steps[i], 0, 0};
        SilBlock lb = {0, steps[i] + 2};
        SilFunction callee = {
            .insts = body, .count = lb.count, .capacity = LENGTH(body),
            .blocks = &lb, .block_count = 1, .result = SIL_I64,
            .params = {SIL_I64}, .param_count = 1
        };
        const SilFunction *targets[] = {&callee};
        SilInst code[32] = {
            {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_CALL, SIL_I64, 0, 0, 0},
            {SIL_RETURN, SIL_VOID, 1, 0, 0}
        };
        SilBlock bb = {0, 3};
        SilFunction f = {
            .insts = code, .count = bb.count, .capacity = LENGTH(code),
            .blocks = &bb, .block_count = 1, .result = SIL_I64,
            .params = {SIL_I64}, .param_count = 1, .callees = targets, .callee_count = 1
        };
        uint64_t before = eval(&f, UINT64_MAX, 0);
        assert(optimize(&f).inlined == (i % 2 == 0));
        assert(eval(&f, UINT64_MAX, 0) == before);
    }
}

/* A call on a dead edge needs no target import. Keep the outer call if
 * the nested call is on the selected path: its index is callee-local. */
static void test_call_nested(void) {
    SilInst inner[] = {{SIL_CONST, SIL_I64, 0, 0, 37}, {SIL_RETURN, SIL_VOID, 0, 0, 0}};
    SilBlock ib = {0, LENGTH(inner)};
    SilFunction value = {
        .insts = inner, .count = ib.count, .capacity = ib.count, .blocks = &ib,
        .block_count = 1, .result = SIL_I64
    };
    const SilFunction *nested[] = {&value};
    SilInst body[] = {
        {SIL_ARG, SIL_BOOL, 0, 0, 0}, {SIL_BRANCH, SIL_VOID, 0, 2, 1},
        {SIL_CONST, SIL_I64, 0, 0, 16}, {SIL_RETURN, SIL_VOID, 2, 0, 0},
        {SIL_CALL, SIL_I64, 0, 0, 0}, {SIL_RETURN, SIL_VOID, 4, 0, 0}
    };
    SilBlock blocks[] = {{0, 2}, {2, 2}, {4, 2}};
    SilFunction callee = {
        .insts = body, .count = LENGTH(body), .capacity = LENGTH(body),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_BOOL}, .param_count = 1, .callees = nested, .callee_count = 1
    };
    const SilFunction *targets[] = {&callee};
    for (unsigned flag = 0; flag < 2; ++flag) {
        SilInst code[] = {
            {SIL_CONST, SIL_BOOL, 0, 0, flag}, {SIL_CALL, SIL_I64, 0, 0, 0},
            {SIL_RETURN, SIL_VOID, 1, 0, 0}
        };
        SilBlock bb = {0, LENGTH(code)};
        SilFunction f = {
            .insts = code, .count = bb.count, .capacity = bb.count,
            .blocks = &bb, .block_count = 1, .result = SIL_I64,
            .callees = targets, .callee_count = 1
        };
        assert(optimize(&f).inlined == !flag);
        assert(eval(&f, 0, 0) == (flag ? 37 : 16));
    }
}

static void test_calls(void) {
    test_call_nested();
    test_call_limits();
    test_call_dispatch();
    test_call_slots();
    test_call_effects();
    test_call_barriers();
}

static size_t emit_native(MeBuilder *m, int text, const char *symbol, const SilFunction *f,
                          const char *const *targets, size_t target_count) {
    uint32_t words[2048];
    SilRelocation calls[64];
    size_t count = LENGTH(calls);
    size_t n = sil_lower_arm64(f, words, LENGTH(words), calls, &count);
    assert(n && count <= LENGTH(calls));
    if (!count) n = sil_optimize_arm64(words, n, NULL);
    me_align(m, text, 4);
    me_def_here(m, symbol, text, true, false, false);
    size_t next = 0;
    for (size_t i = 0; i < n; ++i) {
        if (next == count || calls[next].word != i) {
            me_emit_u32(m, text, words[i]);
            continue;
        }
        SilRelocation r = calls[next++];
        if (r.kind == SIL_CALL) assert(r.target < target_count && targets && targets[r.target]);
        me_emit_bl(m, text, r.kind == SIL_RETAIN ? "_swift_retain" :
                            r.kind == SIL_RELEASE ? "_swift_release" : targets[r.target]);
    }
    assert(next == count);
    return n;
}

/* Native ownership tests. */
static void ownership_relocations(const SilFunction *f, bool elided, uint32_t callee) {
    const SilOp pattern[] = {SIL_RETAIN, SIL_RELEASE, SIL_RELEASE, SIL_RETAIN, SIL_CALL, SIL_RELEASE};
    uint32_t words[256];
    SilRelocation calls[LENGTH(pattern)];
    size_t count = LENGTH(calls);
    size_t n = sil_lower_arm64(f, words, LENGTH(words), calls, &count);
    size_t start = elided ? 3 : 0;
    assert(n && count == LENGTH(pattern) - start);
    for (size_t i = 0; i < count; ++i) {
        assert(calls[i].kind == pattern[start + i] && calls[i].word < n);
        assert(words[calls[i].word] == 0x94000000u);
        assert(!i || calls[i - 1].word < calls[i].word);
        if (calls[i].kind == SIL_CALL) assert(calls[i].target == callee);
    }
}

static void emit_ownership(MeBuilder *m, int text, FILE *swift) {
    static const char *const targets[] = {
        "_v2_ownership_fallback", "_v2_ownership_impl", "_v2_ownership_consume"
    };
    static const char *const symbols[][2] = {
        {"_ownOpenBase", "_ownOpenFast"},
        {"_ownKnownBase", "_ownKnownFast"},
        {"_ownConsumeBase", "_ownConsumeFast"}
    };
    const SilFunction method = {.result=SIL_I64, .params={SIL_PTR, SIL_I64}, .param_count=2};
    const SilFunction *callees[] = {&method, &method, &method};
    enum { OPEN_SITE, KNOWN_SITE, CONSUME_SITE };
    for (unsigned site = OPEN_SITE; site <= CONSUME_SITE; ++site) {
        /* The first retain splits to two releases. The second spans an
         * opaque callback. A fresh slot controls the branch on each call,
         * and a different value from each arm must survive the callback. */
        SilInst code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
            {SIL_STORE, SIL_VOID, 0, 0, 63}, {SIL_LOAD, SIL_PTR, 0, 0, 63},
            {SIL_RETAIN, SIL_VOID, 3, 0, 0}, {SIL_LOAD, SIL_I64, 0, 0, 0},
            {SIL_STORE, SIL_VOID, 1, 0, 0}, {SIL_SLT, SIL_BOOL, 1, 5, 0},
            {SIL_BRANCH, SIL_VOID, 7, 1, 2},
            {SIL_CONST, SIL_I64, 0, 0, 91}, {SIL_STORE, SIL_VOID, 9, 0, 0},
            {SIL_RELEASE, SIL_VOID, 3, 0, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_CONST, SIL_I64, 0, 0, 37}, {SIL_STORE, SIL_VOID, 13, 0, 0},
            {SIL_RELEASE, SIL_VOID, 3, 0, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_RETAIN, SIL_VOID, 3, 0, 0}, {SIL_VCALL, SIL_I64, 3, 1, 0},
            {SIL_RELEASE, SIL_VOID, 3, 0, 0}, {SIL_LOAD, SIL_I64, 0, 0, 0},
            {SIL_XOR, SIL_I64, 18, 20, 0}, {SIL_RETURN, SIL_VOID, 21, 0, 0}
        };
        SilBlock blocks[] = {{0,9}, {9,4}, {13,4}, {17,6}};
        SilDispatch dispatch = {0, 1, site == KNOWN_SITE ? SIL_MONOMORPHIC : SIL_OPEN};
        bool borrowed = site != CONSUME_SITE;
        if (!borrowed) code[18] = (SilInst){SIL_CALL, SIL_I64, 3, 1, 2};
        SilFunction f = {
            .insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
            .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I64,
            .params={SIL_PTR, SIL_I64}, .param_count=2, .nonescaping=borrowed,
            .callees=callees, .callee_count=LENGTH(callees), .dispatch=&dispatch, .dispatch_count=1
        };
        for (unsigned fast = 0; fast <= 1; ++fast) {
            if (fast) {
                SilOptStats stats = optimize(&f);
                assert(stats.devirtualized == (site == KNOWN_SITE) && stats.arc_pairs == borrowed);
                assert(stats.forwarded == 2 && stats.dead_stores >= 1 && count_op(&f, SIL_LOAD) == 1);
            }
            ownership_relocations(&f, fast && borrowed, !borrowed ? 2 : fast && site == KNOWN_SITE);
            const char *symbol = symbols[site][fast];
            emit_native(m, text, symbol, &f, targets, LENGTH(targets));
            fprintf(swift, "@_silgen_name(\"%s\") func %s(_ p: UnsafeRawPointer, _ x: UInt64) -> UInt64\n",
                    symbol + 1, symbol + 1);
        }
    }
    fputs(
        "private final class OwnershipRecord {\n"
        "    weak var live: OwnershipValue?\n"
        "    var indirect = 0\n"
        "    var direct = 0\n"
        "    var consumed = 0\n"
        "    var destroyed = 0\n"
        "}\n"
        "private class OwnershipValue {\n"
        "    let record: OwnershipRecord\n"
        "    init(_ r: OwnershipRecord) { record = r; r.live = self }\n"
        "    func transform(_ x: UInt64) -> UInt64 { x &* 17 &+ 3 }\n"
        "    deinit { record.destroyed += 1 }\n"
        "}\n"
        "private final class OwnershipOverride: OwnershipValue {\n"
        "    override func transform(_ x: UInt64) -> UInt64 { x &* 11 &- 5 }\n"
        "}\n"
        "\n"
        "@_cdecl(\"v2_ownership_fallback\")\n"
        "public func ownershipFallback(_ p: UnsafeRawPointer, _ x: UInt64) -> UInt64 {\n"
        "    let object = Unmanaged<OwnershipValue>.fromOpaque(p).takeUnretainedValue()\n"
        "    precondition(object.record.live === object)\n"
        "    object.record.indirect += 1\n"
        "    return object.transform(x)\n"
        "}\n"
        "@_cdecl(\"v2_ownership_impl\")\n"
        "public func ownershipImpl(_ p: UnsafeRawPointer, _ x: UInt64) -> UInt64 {\n"
        "    let object = Unmanaged<OwnershipValue>.fromOpaque(p).takeUnretainedValue()\n"
        "    precondition(type(of: object) == OwnershipValue.self && object.record.live === object)\n"
        "    object.record.direct += 1\n"
        "    return x &* 17 &+ 3\n"
        "}\n"
        "\n"
        "// Transfer the caller's reference out of Swift. The native retain must\n"
        "// keep the object alive after the callback consumes the original reference.\n"
        "@inline(never) private func newOwnedValue(_ record: OwnershipRecord) -> UnsafeRawPointer {\n"
        "    UnsafeRawPointer(Unmanaged.passRetained(OwnershipValue(record)).toOpaque())\n"
        "}\n"
        "@inline(never) private func consumeOwnedValue(_ p: UnsafeRawPointer) -> OwnershipRecord {\n"
        "    Unmanaged<OwnershipValue>.fromOpaque(p).takeRetainedValue().record\n"
        "}\n"
        "@_cdecl(\"v2_ownership_consume\")\n"
        "public func ownershipConsume(_ p: UnsafeRawPointer, _ x: UInt64) -> UInt64 {\n"
        "    let record = consumeOwnedValue(p)\n"
        "    precondition(record.live != nil && record.destroyed == 0)\n"
        "    record.consumed += 1\n"
        "    return x &+ 13\n"
        "}\n", swift);
    fputs(
        "private func ownershipMask(_ x: UInt64) -> UInt64 { x >> 63 == 0 ? 37 : 91 }\n"
        "\n"
        "@inline(never) private func exerciseBorrow(_ record: OwnershipRecord, _ derived: Bool) {\n"
        "    let object: OwnershipValue = derived ? OwnershipOverride(record) : OwnershipValue(record)\n"
        "    let p = UnsafeRawPointer(Unmanaged.passUnretained(object).toOpaque())\n"
        "    defer { withExtendedLifetime(object) {} }\n"
        "    let inputs: [UInt64] = [0, 1, .max, 1 << 63, (1 << 63) - 1, 0xABCD1234567890EF]\n"
        "    for x in inputs {\n"
        "        let expected = object.transform(x) ^ ownershipMask(x)\n"
        "        precondition(ownOpenBase(p, x) == expected && ownOpenFast(p, x) == expected)\n"
        "        if !derived {\n"
        "            precondition(ownKnownBase(p, x) == expected && ownKnownFast(p, x) == expected)\n"
        "        }\n"
        "    }\n"
        "    precondition(record.indirect == inputs.count * (derived ? 2 : 3))\n"
        "    precondition(record.direct == (derived ? 0 : inputs.count))\n"
        "    precondition(record.live === object && record.destroyed == 0)\n"
        "}\n"
        "\n"
        "func testOwnership() {\n"
        "    for derived in [false, true] {\n"
        "        let record = OwnershipRecord()\n"
        "        exerciseBorrow(record, derived)\n"
        "        precondition(record.live == nil && record.destroyed == 1)\n"
        "    }\n"
        "    for i in 0..<512 {\n"
        "        let record = OwnershipRecord()\n"
        "        let p = newOwnedValue(record)\n"
        "        let x = UInt64(i) &* 0x9E3779B97F4A7C15\n"
        "        let result = i.isMultiple(of: 2) ? ownConsumeBase(p, x) : ownConsumeFast(p, x)\n"
        "        precondition(result == ((x &+ 13) ^ ownershipMask(x)))\n"
        "        precondition(record.consumed == 1 && record.live == nil && record.destroyed == 1)\n"
        "    }\n"
        "    print(\"ARC, dispatch and private slot parity passed\")\n"
        "}\n", swift);
}

/* Scalar loop tests. */
static void scalar_words(const SilFunction *f, bool paired, bool countdown) {
    uint32_t words[128];
    size_t calls = 0;
    size_t n = sil_lower_arm64(f, words, LENGTH(words), NULL, &calls);
    assert(n && !calls && words[n-1] == 0xd65f03c0u);
    unsigned pairs = 0, decrements = 0, exits = 0;
    for (size_t i = 0; i < n; ++i) {
        if ((words[i] & 0xfff80000u) == 0x36000000u) {
            ++pairs;
            assert(i + ((words[i] >> 5) & 0x3fffu) < n);
        }
        if ((words[i] & 0x7fffffffu) == 0x71000a10u) ++decrements;
        if ((words[i] & 0xff00001fu) == 0x5400000du) {
            ++exits;
            assert(i + ((words[i] >> 5) & 0x7ffffu) < n);
        }
    }
    assert(pairs == (unsigned)paired && decrements == (unsigned)countdown);
    if (paired) assert(exits == 1);
    for (size_t cap = 1; cap < n; ++cap) {
        words[cap] = 0xbadbad00u;
        assert(!sil_lower_arm64(f, words, cap, NULL, &calls));
        assert(words[cap] == 0xbadbad00u && !calls);
    }
}

static void scalar_stamp(SilType t) {
    SilInst code[24] = {
        {SIL_ARG, t, 0, 0, 0}, {SIL_ARG, t, 0, 0, 1},
        {SIL_CONST, t, 0, 0, 0}, {SIL_CONST, t, 0, 0, 1},
        {SIL_CONST, t, 0, 0, 33}, {SIL_CONST, t, 0, 0, 7},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, t, 15, 2, SIL_PREDS(2, 0)}, {SIL_PHI, t, 1, 14, SIL_PREDS(0, 2)},
        {SIL_SLT, SIL_BOOL, 7, 0, 0}, {SIL_BRANCH, SIL_VOID, 9, 2, 3},
        {SIL_MUL, t, 8, 4, 0}, {SIL_MUL, t, 7, 5, 0}, {SIL_ADD, t, 12, 1, 0},
        {SIL_XOR, t, 11, 13, 0}, {SIL_ADD, t, 3, 7, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 1}, {SIL_RETURN, SIL_VOID, 8, 0, 0}
    };
    SilBlock blocks[] = {{0, 7}, {7, 4}, {11, 6}, {17, 1}};
    SilFunction f = {
        .insts = code, .count = 18, .capacity = LENGTH(code), .blocks = blocks,
        .block_count = LENGTH(blocks), .result = t, .params = {t, t}, .param_count = 2
    };
    /* A later read of the old stamp prohibits overwriting it in place.
     * A nonunit stride must also keep the generic signed trip test. */
    code[15].a = 8;
    scalar_words(&f, false, false);
    code[15].a = 5;
    scalar_words(&f, false, false);
    code[15].a = 3;
    scalar_words(&f, true, false);
    SilOptStats stats = optimize(&f);
    assert(stats.reduced == 1);
    scalar_words(&f, true, true);
    for (int n = -2; n <= 19; ++n) {
        uint64_t seed = UINT64_MAX - 11, stamp = seed;
        for (int i = 0; i < n; ++i) stamp = stamp * 33 ^ (seed + (uint64_t)i * 7);
        assert(eval(&f, (uint64_t)n, seed) == (t == SIL_I32 ? (uint32_t)stamp : stamp));
    }
}

static void scalar_four_states(void) {
    SilInst code[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 2, 16, SIL_PREDS(0, 2)},
        {SIL_PHI, SIL_I64, 1, 13, SIL_PREDS(0, 2)},
        {SIL_PHI, SIL_I64, 2, 14, SIL_PREDS(0, 2)},
        {SIL_PHI, SIL_I64, 15, 1, SIL_PREDS(2, 0)},
        {SIL_SLT, SIL_BOOL, 5, 0, 0}, {SIL_BRANCH, SIL_VOID, 9, 2, 3},
        {SIL_OR, SIL_I64, 7, 8, 0}, {SIL_AND, SIL_I64, 6, 1, 0},
        {SIL_XOR, SIL_I64, 12, 11, 0}, {SIL_ADD, SIL_I64, 7, 13, 0},
        {SIL_SUB, SIL_I64, 8, 14, 0}, {SIL_ADD, SIL_I64, 3, 5, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 1}, {SIL_RETURN, SIL_VOID, 6, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 6}, {11, 7}, {18, 1}};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code), .blocks = blocks,
        .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    scalar_words(&f, true, true);
    code[14].b = 6; /* Old state is still live at the next assignment. */
    scalar_words(&f, false, false);
    code[14].b = 13;
    code[11] = (SilInst){SIL_LOAD, SIL_I64, 0, 0, 3};
    scalar_words(&f, false, false);
}

typedef struct {
    SilOp fold, term;
    const char *combine, *expression;
} StreamCase;

static const StreamCase stream_cases[] = {
    {SIL_XOR, SIL_OR,  "^=",  "y | z"},
    {SIL_ADD, SIL_XOR, "&+=", "y ^ z"},
    {SIL_AND, SIL_SUB, "&=",  "y &- z"},
    {SIL_OR,  SIL_AND, "|=",  "y & z"},
    {SIL_XOR, SIL_ADD, "^=",  "y &+ z"}
};

/* The last kernel uses the trip index itself as the first progression. */
static void stream_fixture(MeBuilder *obj, int text, FILE *swift, SilType t, unsigned k) {
    const StreamCase *c = &stream_cases[k];
    bool use_index = k + 1 == LENGTH(stream_cases);
    SilInst code[] = {
        {SIL_ARG, t, 0, 0, 0}, {SIL_ARG, t, 0, 0, 1},
        {SIL_CONST, t, 0, 0, 0}, {SIL_CONST, t, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, t, 2, 15, SIL_PREDS(0, 2)}, {SIL_PHI, t, 1, 12, SIL_PREDS(0, 2)},
        {SIL_PHI, t, 2, 13, SIL_PREDS(0, 2)}, {SIL_PHI, t, 14, 1, SIL_PREDS(2, 0)},
        {SIL_SLT, SIL_BOOL, 5, 0, 0}, {SIL_BRANCH, SIL_VOID, 9, 2, 3},
        {c->term, t, use_index ? 5u : 7u, 8, 0}, {c->fold, t, 6, 11, 0},
        {k == 1 ? SIL_SUB : SIL_ADD, t, 7, 1, 0}, {SIL_SUB, t, 8, 3, 0},
        {SIL_ADD, t, 5, 3, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_RETURN, SIL_VOID, 6, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 6}, {11, 6}, {17, 1}};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = t,
        .params = {t, t}, .param_count = 2
    };
    if (!obj && !k) {
        /* Consuming the other progression as a stride breaks independence. */
        code[13].b = 8;
        scalar_words(&f, true, true);
        code[13].b = 1;
    }
    optimize(&f);
    if (!obj) {
        uint32_t words[128];
        size_t n = sil_lower_arm64(&f, words, LENGTH(words), NULL, NULL);
        assert(n && n < LENGTH(words) && words[n-1] == 0xd65f03c0u);
        bool vector = false, scalar = false;
        for (size_t i = 0; i < n; ++i)
            if (words[i] == (t == SIL_I64 ? 0x4e080e24u : 0x4e040e24u)) vector = true;
        for (size_t cap = 1; cap < n; ++cap) {
            words[cap] = 0xdecafbad;
            size_t m = sil_lower_arm64(&f, words, cap, NULL, NULL);
            assert(m <= cap && words[cap] == 0xdecafbad);
            if (m) {
                assert(words[m-1] == 0xd65f03c0u);
                scalar = true;
            }
        }
        assert(vector && scalar);
        return;
    }
    char symbol[48];
    unsigned bits = t == SIL_I64 ? 64 : 32;
    snprintf(symbol, sizeof(symbol), "_streams_%u_%u", bits, k);
    emit_native(obj, text, symbol, &f, NULL, 0);
    fprintf(swift,
        "@_silgen_name(\"%s\") func %s(_ n: %s, _ seed: UInt%u) -> UInt%u\n"
        "@inline(never) func ref_%s(_ n: Int, _ seed: UInt%u) -> UInt%u {\n"
        "    var x = seed, y: UInt%u = 0, z = seed\n"
        "    if n > 0 {\n"
        "        for _ in 0..<n {\n"
        "            x %s %s\n"
        "            y %s\n"
        "            z &-= 1\n"
        "        }\n"
        "    }\n"
        "    return x\n"
        "}\n",
        symbol + 1, symbol + 1, bits == 64 ? "Int" : "Int32", bits, bits,
        symbol + 1, bits, bits, bits, c->combine, c->expression,
        use_index ? "&+= 1" : k == 1 ? "&-= seed" : "&+= seed");
}

/* Exercise signed trip counts independently of the accumulator width.
 * The second variant observes both p and p + 7 before the backedge. A
 * biased recurrence starting at seed would change that second value. */
static void stream_edges(MeBuilder *obj, int text, FILE *swift, SilType t, bool updated) {
    SilType count = t == SIL_I64 ? SIL_I32 : SIL_I64;
    SilInst code[] = {
        {SIL_ARG, count, 0, 0, 0}, {SIL_ARG, t, 0, 0, 1},
        {SIL_CONST, count, 0, 0, 0}, {SIL_CONST, count, 0, 0, 1},
        {SIL_CONST, t, 0, 0, 0}, {SIL_CONST, t, 0, 0, 1},
        {SIL_CONST, t, 0, 0, 7}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, count, 2, 18, SIL_PREDS(0, 2)},
        {SIL_PHI, t, 1, updated ? 19u : 15u, SIL_PREDS(0, 2)},
        {SIL_PHI, t, 4, 16, SIL_PREDS(0, 2)}, {SIL_PHI, t, 17, 1, SIL_PREDS(2, 0)},
        {SIL_SLT, SIL_BOOL, 8, 0, 0}, {SIL_BRANCH, SIL_VOID, 12, 2, 3},
        {updated ? SIL_ADD : SIL_OR, t, 10, updated ? 1u : 11u, 0},
        {SIL_XOR, t, 9, 14, 0}, {SIL_ADD, t, 10, updated ? 6u : 1u, 0},
        {SIL_SUB, t, 11, 5, 0}, {SIL_ADD, count, 8, 3, 0},
        {SIL_ADD, t, 15, 16, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_RETURN, SIL_VOID, 9, 0, 0}
    };
    SilBlock blocks[] = {{0, 8}, {8, 6}, {14, 7}, {21, 1}};
    SilFunction f = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = t,
        .params = {count, t}, .param_count = 2
    };
    optimize(&f);
    if (!obj) {
        if (updated) scalar_words(&f, true, true);
        else {
            uint32_t words[128];
            size_t n = sil_lower_arm64(&f, words, LENGTH(words), NULL, NULL);
            bool vector = false;
            for (size_t i = 0; i < n; ++i)
                if (words[i] == (t == SIL_I64 ? 0x4e080e24u : 0x4e040e24u)) vector = true;
            assert(vector);
        }
        return;
    }
    char symbol[48];
    unsigned bits = t == SIL_I64 ? 64 : 32;
    snprintf(symbol, sizeof(symbol), "_stream_%s_%u", updated ? "updated" : "mixed", bits);
    emit_native(obj, text, symbol, &f, NULL, 0);
    fprintf(swift,
        "@_silgen_name(\"%s\") func %s(_ n: %s, _ seed: UInt%u) -> UInt%u\n",
        symbol + 1, symbol + 1, count == SIL_I32 ? "Int32" : "Int", bits, bits);
    if (updated) fprintf(swift,
        "func ref_%s(_ n: Int, _ seed: UInt%u) -> UInt%u {\n"
        "    var x = seed\n"
        "    if n > 0 {\n"
        "        for i in 0..<n {\n"
        "            let p = UInt%u(i) &* 7\n"
        "            x = (x ^ (seed &+ p)) &+ (p &+ 7)\n"
        "        }\n"
        "    }\n"
        "    return x\n"
        "}\n", symbol + 1, bits, bits, bits);
}

static void emit_streams(MeBuilder *obj, int text, FILE *swift) {
    for (unsigned i = 0; i < 2; ++i) {
        stream_edges(obj, text, swift, SIL_I64, i != 0);
        stream_edges(obj, text, swift, SIL_I32, i != 0);
    }
    for (unsigned i = 0; i < LENGTH(stream_cases); ++i) {
        stream_fixture(obj, text, swift, SIL_I64, i);
        stream_fixture(obj, text, swift, SIL_I32, i);
    }
    fputs(
        "func checkStream<T: UnsignedInteger & FixedWidthInteger>(\n"
        "    _ ref: (Int,T) -> T, _ opt: (Int,T) -> T) {\n"
        "    let counts = Array(-4...48) + [Int(Int32.min), 63, 64, 65, 255, 257, 4099, 65537]\n"
        "    var seed: UInt64 = 0x1234567890abcdef\n"
        "    for n in counts {\n"
        "        for x in [T.zero, 1, T.max, T.max >> 1, T(truncatingIfNeeded: seed)] {\n"
        "            precondition(ref(n, x) == opt(n, x))\n"
        "        }\n"
        "        seed = seed &* 1664525 &+ 1013904223\n"
        "    }\n"
        "}\n"
        "typealias StreamFn = (Int,UInt64) -> UInt64\n"
        "@inline(never) func timeStream(_ f: StreamFn, _ seed: UInt64) -> (UInt64,UInt64) {\n"
        "    var value = seed\n"
        "    let start = DispatchTime.now().uptimeNanoseconds\n"
        "    for i in 1...60 { value = f(150000 + i, value) }\n"
        "    return ((DispatchTime.now().uptimeNanoseconds - start) / 60, value)\n"
        "}\n"
        "func testStreams() {\n"
        "    checkStream(ref_streams_64_0) { stream_mixed_64(Int32($0), $1) }\n"
        "    checkStream(ref_streams_32_0, stream_mixed_32)\n"
        "    checkStream(ref_stream_updated_64) { stream_updated_64(Int32($0), $1) }\n"
        "    checkStream(ref_stream_updated_32, stream_updated_32)\n"
        "    precondition(stream_mixed_32(Int.min + 17, 123) == 123)\n"
        "    precondition(stream_updated_32(Int.min + 17, 123) == 123)\n", swift);
    for (unsigned i = 0; i < LENGTH(stream_cases); ++i) {
        fprintf(swift,
            "    checkStream(ref_streams_64_%u, streams_64_%u)\n"
            "    checkStream(ref_streams_32_%u) { streams_32_%u(Int32($0), $1) }\n",
            i, i, i, i);
    }
    fputs(
        "    guard CommandLine.arguments.contains(\"--bench\") else { return }\n"
        "    let ref: StreamFn = ref_streams_64_0, opt: StreamFn = streams_64_0\n"
        "    var r = [UInt64](), g = [UInt64]()\n"
        "    for j in 0..<15 {\n"
        "        let first = j.isMultiple(of: 2), seed = 0x1234567890abcdef &+ UInt64(j)\n"
        "        let a = timeStream(first ? ref : opt, seed)\n"
        "        let b = timeStream(first ? opt : ref, seed)\n"
        "        precondition(a.1 == b.1)\n"
        "        if j >= 4 {\n"
        "            r.append(first ? a.0 : b.0)\n"
        "            g.append(first ? b.0 : a.0)\n"
        "        }\n"
        "    }\n"
        "    print(\"streams median ns, swiftc -O\", r.sorted()[5], \"generated\", g.sorted()[5])\n"
        "}\n", swift);
}

static void test_scalar_loop(void) {
    scalar_stamp(SIL_I32);
    scalar_stamp(SIL_I64);
    scalar_four_states();
    for (unsigned i = 0; i < 2; ++i) {
        stream_edges(NULL, 0, NULL, SIL_I64, i != 0);
        stream_edges(NULL, 0, NULL, SIL_I32, i != 0);
    }
    for (unsigned i = 0; i < LENGTH(stream_cases); ++i) {
        stream_fixture(NULL, 0, NULL, SIL_I64, i);
        stream_fixture(NULL, 0, NULL, SIL_I32, i);
    }
}

/* Buffer tests. */
enum {
    BUFFER_SUM, BUFFER_XOR, BUFFER_SQUARES, BUFFER_AND, BUFFER_OR,
    BUFFER_OFFSET, BUFFER_SCALE, BUFFER_CALIBRATE, BUFFER_MIX, BUFFER_KINDS
};

static SilFunction buffer_example(SilInst code[24], SilBlock blocks[4], SilType t,
                                  unsigned kind, uint64_t seed, bool reverse) {
    SilOp op = kind == BUFFER_XOR ? SIL_XOR : kind == BUFFER_AND ? SIL_AND :
               kind == BUFFER_OR ? SIL_OR : SIL_ADD;
    SilInst values[24] = {
        {SIL_ARG, SIL_PTR, 0, 0, reverse}, {SIL_ARG, SIL_I64, 0, 0, !reverse},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_CONST, t, 0, 0, seed}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 0, 2, SIL_PREDS(2, 0)}, {SIL_PHI, t, 4, 0, SIL_PREDS(0, 2)},
        {SIL_SLT, SIL_BOOL, 6, 1, 0}, {SIL_BRANCH, SIL_VOID, 8, 2, 3},
        {SIL_ELEMENT, t, 0, 6, 0}
    };
    unsigned n = 11;
    if (kind == BUFFER_SQUARES) values[n++] = (SilInst){SIL_MUL, t, 10, 10, 0};
    if (kind == BUFFER_OFFSET || kind == BUFFER_CALIBRATE) {
        values[n++] = (SilInst){SIL_CONST, t, 0, 0, 257};
        values[n++] = (SilInst){SIL_SUB, t, 10, 11, 0};
    }
    if (kind >= BUFFER_SCALE) {
        unsigned input = n - 1;
        values[n++] = (SilInst){SIL_CONST, t, 0, 0, 37};
        values[n++] = (SilInst){SIL_MUL, t, input + 1, input, 0};
        values[n++] = (SilInst){SIL_CONST, t, 0, 0, 19};
        values[n++] = (SilInst){kind == BUFFER_CALIBRATE ? SIL_SUB : SIL_ADD,
                                t, input + 3, input + 2, 0};
        if (kind == BUFFER_MIX) values[n++] = (SilInst){SIL_SUB, t, input + 4, 10, 0};
    }
    values[7].b = n;
    values[n] = (SilInst){op, t, n - 1, 7, 0};
    ++n;
    values[6].a = n;
    values[n++] = (SilInst){SIL_ADD, SIL_I64, 3, 6, 0};
    values[n++] = (SilInst){SIL_JUMP, SIL_VOID, 0, 0, 1};
    values[n++] = (SilInst){SIL_RETURN, SIL_VOID, 7, 0, 0};
    const SilBlock layout[] = {{0, 6}, {6, 4}, {10, n - 11}, {n - 1, 1}};
    memcpy(code, values, sizeof(values));
    memcpy(blocks, layout, sizeof(layout));
    return (SilFunction){
        .insts = code, .count = n, .capacity = LENGTH(values),
        .blocks = blocks, .block_count = LENGTH(layout), .result = t,
        .params = {reverse ? SIL_I64 : SIL_PTR, reverse ? SIL_PTR : SIL_I64}, .param_count = 2
    };
}

static bool buffer_vectorized(const SilFunction *f, size_t room) {
    uint32_t words[128];
    assert(room <= LENGTH(words));
    size_t n = sil_lower_arm64(f, words, room, NULL, NULL);
    assert(n && n <= room);
    for (size_t i = 0; i < n; ++i)
        if ((words[i] & 0xffc00000u) == 0xad400000u) return true; /* ldp qN, qM */
    return false;
}

static void test_buffer_inline(void) {
    /* A null base is admissible only when the read is skipped. */
    SilInst leaf[] = {
        {SIL_ARG, SIL_PTR, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_SLT, SIL_BOOL, 2, 1, 0},
        {SIL_BRANCH, SIL_VOID, 3, 1, 2}, {SIL_ELEMENT, SIL_I64, 0, 2, 0},
        {SIL_RETURN, SIL_VOID, 5, 0, 0}, {SIL_RETURN, SIL_VOID, 2, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 2}, {7, 1}};
    SilFunction callee = {
        .insts = leaf, .count = LENGTH(leaf), .capacity = LENGTH(leaf),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_PTR, SIL_I64}, .param_count = 2
    };
    const SilFunction *targets[] = {&callee};
    for (unsigned n = 0; n <= 2; ++n) {
        SilInst code[8] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0}, {n == 2 ? SIL_ARG : SIL_CONST, SIL_I64, 0, 0, !!n},
            {SIL_CALL, SIL_I64, 0, 1, 0}, {SIL_RETURN, SIL_VOID, 2, 0, 0}
        };
        SilBlock bb = {0, 4};
        SilFunction f = {
            .insts = code, .count = bb.count, .capacity = LENGTH(code),
            .blocks = &bb, .block_count = 1, .result = SIL_I64,
            .params = {SIL_PTR, SIL_I64}, .param_count = 2,
            .callees = targets, .callee_count = 1
        };
        uint64_t value = UINT64_C(0x1234567801234567);
        assert(optimize(&f).inlined == (n != 2));
        assert(count_op(&f, SIL_ELEMENT) == (n == 1));
        if (n != 1) assert(eval(&f, 0, 0) == 0);
        if (n) assert(eval(&f, (uintptr_t)&value, 1) == value);
    }
}

static void test_buffer(void) {
    test_buffer_inline();
    uint64_t values[96];
    for (unsigned i = 0; i < LENGTH(values); ++i)
        values[i] = (i + 1) * UINT64_C(0xfedcb3571829c44f);
    for (unsigned test = 0; test < 4 * BUFFER_KINDS; ++test) {
        unsigned kind = test % BUFFER_KINDS;
        bool reverse = test >= 2 * BUFFER_KINDS;
        SilType t = test & 1 ? SIL_I64 : SIL_I32;
        SilInst code[24];
        SilBlock blocks[4];
        SilFunction f = buffer_example(code, blocks, t, kind, values[15], reverse);
        uintptr_t base = (uintptr_t)values;
        uint64_t before[LENGTH(values)];
        for (unsigned i = 0; i < LENGTH(values); ++i)
            before[i] = eval(&f, reverse ? i : base, reverse ? base : i);
        assert(buffer_vectorized(&f, 128));
        if (kind < BUFFER_OFFSET) assert(!buffer_vectorized(&f, 26)); /* scalar fallback */
        optimize(&f);
        assert(buffer_vectorized(&f, 128));
        for (unsigned i = 0; i < LENGTH(values); ++i)
            assert(before[i] == eval(&f, reverse ? i : base, reverse ? base : i));
        f = buffer_example(code, blocks, t, kind, 0, reverse);
        code[3].imm = 2; /* stride two */
        assert(!buffer_vectorized(&f, 128));
        code[3].imm = 1;
        code[10].b = 1; /* invariant index */
        assert(!buffer_vectorized(&f, 128));
        code[10].b = 6;
        code[8].b = 6; /* unrelated condition */
        assert(!buffer_vectorized(&f, 128));
        code[8].b = 1;
        code[10].a = 1; /* invalid pointer */
        assert(!sil_verify(&f));
        if (kind == BUFFER_SCALE) {
            code[10].a = 0;
            code[12].a = 7; /* accumulator-dependent term */
            assert(!buffer_vectorized(&f, 128));
            if (t == SIL_I64) {
                code[12].a = 6; /* index-dependent coefficient */
                assert(!buffer_vectorized(&f, 128));
            }
            code[12].a = 11;
            code[14].op = SIL_XOR; /* unsupported transform */
            assert(!buffer_vectorized(&f, 128));
            code[14].op = SIL_ADD;
            code[11] = (SilInst){SIL_ELEMENT, t, 0, 6, 0}; /* second load */
            assert(!buffer_vectorized(&f, 128));
            code[11] = (SilInst){SIL_ADD, t, 10, 4, 0}; /* nonlinear product */
            assert(!buffer_vectorized(&f, 128));
        }
    }
}

static void emit_buffers(MeBuilder *m, int text, FILE *swift) {
    static const char *const names[] = {
        "sum", "xor", "squares", "and", "or", "offset", "scale", "calibrate", "mix"
    };
    static const char *const operations[] = {
        "&+= x", "^= x", "&+= x &* x", "&= x", "|= x", "&+= x &- 257",
        "&+= 19 &+ 37 &* x", "&+= 19 &- 37 &* (x &- 257)", "&+= (19 &+ 37 &* x) &- x"
    };
    fputs(
        "func bufferMilliseconds(_ ns: UInt64) -> String {\n"
        "    \"\\(ns / 1_000_000).\\(String(1_000_000 + ns % 1_000_000).dropFirst())\"\n"
        "}\n"
        "\n"
        "@inline(never)\n"
        "func timeBuffer<T: FixedWidthInteger>(_ p: UnsafePointer<T>, _ n: Int,\n"
        "                                    _ f: (UnsafePointer<T>, Int) -> T) -> (UInt64, T) {\n"
        "    var total = T.zero\n"
        "    let start = DispatchTime.now().uptimeNanoseconds\n"
        "    for j in 0..<63 { total &+= f(p, n - j) }\n"
        "    return (DispatchTime.now().uptimeNanoseconds - start, total)\n"
        "}\n"
        "\n"
        "func checkBuffer<T: FixedWidthInteger>(_ name: String, _ p: UnsafePointer<T>, _ n: Int,\n"
        "                                       _ native: (UnsafePointer<T>, Int) -> T,\n"
        "                                       _ reference: (UnsafePointer<T>, Int) -> T,\n"
        "                                       _ benchmark: Bool) {\n"
        "    for offset in 0...3 {\n"
        "        let base = p + offset\n"
        "        precondition(native(base, Int.min) == reference(base, Int.min), name)\n"
        "        for count in -2...99 {\n"
        "            precondition(native(base, count) == reference(base, count), name)\n"
        "        }\n"
        "        precondition(native(base, n - offset) == reference(base, n - offset), name)\n"
        "    }\n"
        "    guard benchmark, CommandLine.arguments.contains(\"--bench\") else { return }\n"
        "    var times: [UInt64] = [], comparison: [UInt64] = []\n"
        "    for round in 0..<11 {\n"
        "        let a: (UInt64, T), b: (UInt64, T)\n"
        "        if round & 1 == 0 {\n"
        "            a = timeBuffer(p, n, native)\n"
        "            b = timeBuffer(p, n, reference)\n"
        "        } else {\n"
        "            b = timeBuffer(p, n, reference)\n"
        "            a = timeBuffer(p, n, native)\n"
        "        }\n"
        "        precondition(a.1 == b.1, name)\n"
        "        if round >= 2 { times.append(a.0); comparison.append(b.0) }\n"
        "    }\n"
        "    let lhs = times.sorted()[4], rhs = comparison.sorted()[4]\n"
        "    print(name, \"median ms\", bufferMilliseconds(lhs), \"swiftc -O\", bufferMilliseconds(rhs))\n"
        "}\n", swift);
    for (unsigned w = 32; w <= 64; w += 32) {
        for (unsigned kind = 0; kind < BUFFER_KINDS; ++kind) {
            bool reversed = kind == BUFFER_OR || kind == BUFFER_CALIBRATE;
            uint64_t seed = kind == BUFFER_AND ? UINT64_MAX : reversed ? 41u : 0u;
            SilInst code[24];
            SilBlock blocks[4];
            SilFunction f = buffer_example(code, blocks, w == 64 ? SIL_I64 : SIL_I32,
                                           kind, seed, reversed);
            optimize(&f);
            assert(buffer_vectorized(&f, 128));
            char symbol[64];
            snprintf(symbol, sizeof(symbol), "_buffer_%s%u", names[kind], w);
            emit_native(m, text, symbol, &f, NULL, 0);
            fprintf(swift, "@_silgen_name(\"%s\") func %s(%s_ p: UnsafePointer<UInt%u>%s) -> UInt%u\n"
                           "@inline(never) func ref_%s(_ p: UnsafePointer<UInt%u>, _ n: Int) -> UInt%u {\n"
                           "    var a: UInt%u = %s, i = 0\n"
                           "    while i < n { let x = p[i]; a %s; i &+= 1 }\n"
                           "    return a\n}\n",
                    symbol + 1, symbol + 1, reversed ? "_ n: Int, " : "", w,
                    reversed ? "" : ", _ n: Int", w, symbol + 1, w, w, w,
                    kind == BUFFER_AND ? ".max" : reversed ? "41" : "0", operations[kind]);
        }
    }
    fputs("func testBuffers() {\n", swift);
    for (unsigned w = 32; w <= 64; w += 32) {
        fprintf(swift, "    var input%u = [UInt%u](repeating: 0, count: 98321)\n"
                       "    for i in input%u.indices {\n"
                       "        input%u[i] = UInt%u(truncatingIfNeeded: UInt64(i + 1) &* 0xfedcb3571829c44f)\n"
                       "    }\n"
                       "    input%u.withUnsafeBufferPointer { values in\n"
                       "        let p = values.baseAddress!, n = values.count\n",
                w, w, w, w, w, w);
        for (unsigned kind = 0; kind < BUFFER_KINDS; ++kind) {
            bool reversed = kind == BUFFER_OR || kind == BUFFER_CALIBRATE;
            const char *args = reversed ? "$1, $0" : "$0, $1";
            fprintf(swift, "        checkBuffer(\"%s%u\", p, n, { buffer_%s%u(%s) }, ref_buffer_%s%u, %s)\n",
                    names[kind], w, names[kind], w, args, names[kind], w,
                    kind <= BUFFER_SQUARES || (kind >= BUFFER_OFFSET && kind <= BUFFER_CALIBRATE)
                        ? "true" : "false");
        }
        fputs("    }\n", swift);
    }
    fputs("}\n", swift);
}

/* Periodic tests. */
static void emit_periodic(MeBuilder *obj, int text, FILE *swift) {
    static const struct {
        SilType type;
        unsigned mask, tag;
        bool down, inverse, dependent;
    } cases[] = {
        {SIL_I32, 1, 0, false, false, false}, {SIL_I64, 1, 1, false, true, false},
        {SIL_I32, 1, 1, true, true, false},   {SIL_I64, 1, 0, true, false, false},
        {SIL_I64, 7, 5, false, false, false}, {SIL_I32, 7, 7, false, true, false},
        {SIL_I64, 7, 3, true, true, false},   {SIL_I32, 7, 0, true, false, false},
        /* A changing accumulator cannot be classified by the trip count. */
        {SIL_I32, 1, 0, false, true, true},   {SIL_I64, 7, 2, true, false, true}
    };
    for (unsigned j = 0; j < LENGTH(cases); ++j) {
        SilType t = cases[j].type;
        bool down = cases[j].down, flip = cases[j].inverse;
        uint32_t iv = j % 2 ? 9 : 8, state = j % 2 ? 8 : 9;
        uint32_t key = cases[j].dependent ? state : iv;
        SilInst code[] = {
            {SIL_ARG, t, 0, 0, 0}, {SIL_ARG, t, 0, 0, 1},
            {SIL_CONST, t, 0, 0, 0}, {SIL_CONST, t, 0, 0, 1}, {SIL_CONST, t, 0, 0, 33},
            {SIL_CONST, t, 0, 0, cases[j].mask}, {SIL_CONST, t, 0, 0, cases[j].tag},
            {SIL_JUMP, SIL_VOID, 0, 0, 1},
            {0}, {0}, {SIL_SLT, SIL_BOOL, down ? 2 : iv, down ? iv : 0, 0},
            {SIL_BRANCH, SIL_VOID, 10, 2, 6},
            {SIL_AND, t, flip ? 5 : key, flip ? key : 5, 0},
            {SIL_EQ, SIL_BOOL, down ? 6 : 12, down ? 12 : 6, 0},
            {SIL_BRANCH, SIL_VOID, 13, flip ? 4 : 3, flip ? 3 : 4},
            {SIL_MUL, t, state, 4, 0}, {SIL_XOR, t, 15, iv, 0},
            {SIL_JUMP, SIL_VOID, 0, 0, 5},
            {SIL_SUB, t, state, iv, 0}, {SIL_ADD, t, 18, 3, 0},
            {SIL_JUMP, SIL_VOID, 0, 0, 5},
            {SIL_PHI, t, 19, 16, SIL_PREDS(4, 3)},
            {down ? SIL_SUB : SIL_ADD, t, iv, 3, 0},
            {SIL_JUMP, SIL_VOID, 0, 0, 1}, {SIL_RETURN, SIL_VOID, state, 0, 0}
        };
        code[iv] = (SilInst){SIL_PHI, t, 22, down ? 0 : 2, SIL_PREDS(5, 0)};
        code[state] = (SilInst){SIL_PHI, t, 1, 21, SIL_PREDS(0, 5)};
        SilBlock blocks[] = {{0,8}, {8,4}, {12,3}, {15,3}, {18,3}, {21,3}, {24,1}};
        SilFunction f = {.insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
                         .blocks=blocks, .block_count=LENGTH(blocks), .result=t,
                         .params={t,t}, .param_count=2};
        for (unsigned fast = 0; fast < 2; ++fast) {
            if (fast) (void)optimize(&f);
            if (fast && !cases[j].dependent) {
                uint32_t words[512];
                size_t calls = 0;
                assert(sil_lower_arm64(&f, words, LENGTH(words), NULL, &calls));
                assert(!calls && words[0] != 0xa9bf7bfdu);
            }
            char symbol[40];
            snprintf(symbol, sizeof(symbol), "_periodic_%u_%u", j, fast);
            emit_native(obj, text, symbol, &f, NULL, 0);
            const char *type = t == SIL_I32 ? "Int32" : "Int64";
            fprintf(swift, "@_silgen_name(\"%s\") func %s(_ n: %s, _ seed: %s) -> %s\n",
                    symbol + 1, symbol + 1, type, type, type);
        }
    }
    fputs(
        "private func checkPeriodic<T: FixedWidthInteger & SignedInteger>(\n"
        "    _ original: (T, T) -> T, _ optimized: (T, T) -> T, _ mask: T, _ tag: T,\n"
        "    _ down: Bool, _ inverse: Bool, _ dependent: Bool\n"
        ") {\n"
        "    let seeds: [T] = [.min, .max, 0, 1, -1, 7, T(truncatingIfNeeded: UInt64(0xBADC0FFEE1234567))]\n"
        "    let counts: [T] = [.min, -9, -1, 31, 32, 33, 255, 1025]\n"
        "    for n in counts + (0...18).map({ T($0) }) {\n"
        "        for seed in seeds {\n"
        "            var i: T = down ? n : 0\n"
        "            var x = seed\n"
        "            while (down ? i > 0 : i < n) {\n"
        "                let match = ((dependent ? x : i) & mask) == tag\n"
        "                x = match != inverse ? (x &* 33) ^ i : (x &- i) &+ 1\n"
        "                i = down ? i &- 1 : i &+ 1\n"
        "            }\n"
        "            precondition(original(n, seed) == x && optimized(n, seed) == x,\n"
        "                         \"periodic mismatch for mask \\(mask), tag \\(tag), n \\(n), seed \\(seed)\")\n"
        "        }\n"
        "    }\n"
        "}\n"
        "func testPeriodic() {\n", swift);
    for (unsigned j = 0; j < LENGTH(cases); ++j)
        fprintf(swift, "    checkPeriodic(periodic_%u_0, periodic_%u_1, %u, %u, %s, %s, %s)\n",
                j, j, cases[j].mask, cases[j].tag, cases[j].down ? "true" : "false",
                cases[j].inverse ? "true" : "false", cases[j].dependent ? "true" : "false");
    fputs("}\n", swift);
}

/* Flow tests. */
static void test_dominance(void) {
    /* The product dominates both paths. Neither subtraction does. */
    SilInst code[] = {
        {SIL_ARG, SIL_BOOL, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 17}, {SIL_MUL, SIL_I64, 1, 2, 0},
        {SIL_BRANCH, SIL_VOID, 0, 1, 2},
        {SIL_MUL, SIL_I64, 2, 1, 0}, {SIL_SUB, SIL_I64, 5, 2, 0},
        {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_MUL, SIL_I64, 1, 2, 0}, {SIL_SUB, SIL_I64, 8, 2, 0},
        {SIL_XOR, SIL_I64, 9, 1, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_PHI, SIL_I64, 6, 10, SIL_PREDS(1,2)}, {SIL_RETURN, SIL_VOID, 12, 0, 0}
    };
    SilBlock blocks[] = {{0,5},{5,3},{8,4},{12,2}};
    SilFunction f = {.insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
        .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I64,
        .params={SIL_BOOL, SIL_I64}, .param_count=2};
    SilOptStats s = optimize(&f);
    assert(s.commoned >= 2 && count_op(&f, SIL_MUL) == 1 && count_op(&f, SIL_SUB) == 2);
    for (uint64_t x = 0; x < 1024; ++x) {
        uint64_t v = x * UINT64_C(0x9e3779b97f4a7c15);
        assert(eval(&f, 1, v) == v * 17 - 17);
        assert(eval(&f, 0, v) == ((v * 17 - 17) ^ v));
    }
}

static void test_phi_pack(void) {
    /* The first and third PHIs fold. The others must remain parallel. */
    SilInst code[] = {
        {SIL_ARG, SIL_BOOL, 0, 0, 0}, {SIL_BRANCH, SIL_VOID, 0, 1, 2},
        {SIL_CONST, SIL_I32, 0, 0, UINT64_MAX}, {SIL_CONST, SIL_I32, 0, 0, 7},
        {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_CONST, SIL_I32, 0, 0, UINT32_MAX}, {SIL_CONST, SIL_I32, 0, 0, 12},
        {SIL_JUMP, SIL_VOID, 0, 0, 3},
        {SIL_PHI, SIL_I32, 2, 5, SIL_PREDS(1,2)}, {SIL_PHI, SIL_I32, 3, 6, SIL_PREDS(1,2)},
        {SIL_PHI, SIL_I32, 5, 2, SIL_PREDS(2,1)}, {SIL_PHI, SIL_I32, 3, 5, SIL_PREDS(1,2)},
        {SIL_ADD, SIL_I32, 8, 9, 0}, {SIL_XOR, SIL_I32, 10, 11, 0},
        {SIL_SUB, SIL_I32, 12, 13, 0}, {SIL_RETURN, SIL_VOID, 14, 0, 0}
    };
    SilBlock blocks[] = {{0,2},{2,3},{5,3},{8,8}};
    SilFunction f = {.insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
        .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I32,
        .params={SIL_BOOL}, .param_count=1};
    uint64_t left = eval(&f, 1, 0), right = eval(&f, 0, 0);
    SilOptStats s = optimize(&f);
    assert(s.folded >= 2 && count_op(&f, SIL_PHI) == 2);
    assert(eval(&f, 1, 0) == left && eval(&f, 0, 0) == right);
}

static void test_repeated_branch(void) {
    /* The two inner tests have opposite known results. */
    SilInst code[] = {
        {SIL_ARG, SIL_BOOL, 0, 0, 0}, {SIL_BRANCH, SIL_VOID, 0, 4, 3},
        {SIL_CONST, SIL_I64, 0, 0, 31}, {SIL_RETURN, SIL_VOID, 2, 0, 0},
        {SIL_CONST, SIL_I64, 0, 0, 42}, {SIL_RETURN, SIL_VOID, 4, 0, 0},
        {SIL_COPY, SIL_BOOL, 0, 0, 0}, {SIL_BRANCH, SIL_VOID, 6, 5, 2},
        {SIL_BRANCH, SIL_VOID, 0, 1, 5},
        {SIL_CONST, SIL_I64, 0, 0, 9}, {SIL_RETURN, SIL_VOID, 9, 0, 0}
    };
    SilBlock blocks[] = {{0,2},{2,2},{4,2},{6,2},{8,1},{9,2}};
    SilFunction f = {.insts=code, .count=LENGTH(code), .capacity=LENGTH(code),
        .blocks=blocks, .block_count=LENGTH(blocks), .result=SIL_I64,
        .params={SIL_BOOL}, .param_count=1};
    SilOptStats s = optimize(&f);
    assert(s.copies && s.branches == 2 && f.block_count == 5);
    assert(count_op(&f, SIL_BRANCH) == 1);
    assert(eval(&f, 1, 0) == 31 && eval(&f, 0, 0) == 42);
}

static void test_retry_inline(void) {
    /* The caller stores one predicate to a private slot. Its value
     * becomes visible to the leaf only after forwarding. */
    SilInst body[] = {
        {SIL_ARG,SIL_BOOL,0,0,0}, {SIL_BRANCH,SIL_VOID,0,1,2},
        {SIL_CONST,SIL_I64,0,0,19}, {SIL_RETURN,SIL_VOID,2,0,0},
        {SIL_CONST,SIL_I64,0,0,27}, {SIL_RETURN,SIL_VOID,4,0,0}
    };
    SilBlock bb[] = {{0,2},{2,2},{4,2}};
    const SilFunction choice = {.insts=body,.count=LENGTH(body),.capacity=LENGTH(body),
        .blocks=bb,.block_count=LENGTH(bb),.result=SIL_I64,.params={SIL_BOOL},.param_count=1};
    const SilFunction *targets[] = {&choice};
    for (unsigned pred = 0; pred < 2; ++pred) {
        SilInst code[] = {
            {SIL_CONST,SIL_BOOL,0,0,pred}, {SIL_STORE,SIL_VOID,0,0,7},
            {SIL_LOAD,SIL_BOOL,0,0,7}, {SIL_CALL,SIL_I64,2,0,0},
            {SIL_RETURN,SIL_VOID,3,0,0}
        };
        SilBlock block = {0,LENGTH(code)};
        SilFunction f = {.insts=code,.count=LENGTH(code),.capacity=LENGTH(code),
            .blocks=&block,.block_count=1,.result=SIL_I64,.callees=targets,.callee_count=1};
        SilOptStats s = optimize(&f);
        assert(s.forwarded && s.inlined == 1 && !count_op(&f, SIL_CALL));
        assert(eval(&f, 0, 0) == (pred ? 19 : 27));
    }
}

static void test_long_chain(void) {
    /* Every block reads the argument from the root. Dominance queries
     * should be independent of distance, even in a very deep CFG. */
    enum { N = 16384 };
    SilInst *code = calloc(N * 2, sizeof(*code));
    SilBlock *blocks = calloc(N, sizeof(*blocks));
    assert(code && blocks);
    for (unsigned b = 0; b < N; ++b) {
        blocks[b] = (SilBlock){2*b, 2};
        code[2*b] = (SilInst){b ? SIL_ADD : SIL_ARG, SIL_I64, 0, 0, 0};
        code[2*b+1] = (SilInst){SIL_JUMP, SIL_VOID, 0, 0, b+1};
    }
    code[2*N-1] = (SilInst){SIL_RETURN, SIL_VOID, 2*N-2, 0, 0};
    SilFunction f = {.insts=code, .count=2*N, .capacity=2*N, .blocks=blocks,
        .block_count=N, .result=SIL_I64, .params={SIL_I64}, .param_count=1};
    SilOptStats s = optimize(&f);
    assert(s.commoned == N-2 && count_op(&f, SIL_ADD) == 1);
    assert(eval(&f, 19, 0) == 38);
    free(blocks);
    free(code);
}

static uint64_t flow_random(uint64_t *x) {
    *x ^= *x << 13;
    *x ^= *x >> 7;
    *x ^= *x << 17;
    return *x;
}

static void test_flow_random(void) {
    /* Alternate matching and conflicting definitions at a diamond.
     * Randomize both incoming PHI order and predecessor storage order. */
    uint64_t seed = UINT64_C(0x57081f727002);
    for (unsigned trial = 0; trial < 1024; ++trial) {
        SilType t = trial & 1 ? SIL_I32 : SIL_I64;
        uint32_t p = trial & 2 ? 2 : 1, q = 3 - p;
        uint32_t x = trial & 4 ? 5 : 9, y = 14 - x;
        SilInst code[] = {
            {SIL_ARG,SIL_BOOL,0,0,0}, {SIL_ARG,t,0,0,1},
            {SIL_CONST,t,0,0,flow_random(&seed)}, {SIL_XOR,t,1,2,0},
            {SIL_BRANCH,SIL_VOID,0,p,q},
            {SIL_XOR,t,2,1,0}, {SIL_ADD,t,5,2,0}, {SIL_STORE,SIL_VOID,6,0,3},
            {SIL_JUMP,SIL_VOID,0,0,3},
            {SIL_XOR,t,1,2,0}, {SIL_ADD,t,9,2,0}, {SIL_STORE,SIL_VOID,10,0,3},
            {SIL_JUMP,SIL_VOID,0,0,3},
            {SIL_PHI,t,x,y,SIL_PREDS(x==5 ? 1 : 2,y==5 ? 1 : 2)},
            {SIL_LOAD,t,0,0,3}, {SIL_ADD,t,13,14,0}, {SIL_RETURN,SIL_VOID,15,0,0}
        };
        for (unsigned k = 0; k < 2; ++k) {
            uint32_t i = 5 + 4*k;
            if (flow_random(&seed) & 1) code[i].op = (SilOp)(SIL_ADD + flow_random(&seed)%6);
            code[i+1].op = (SilOp)(SIL_ADD + flow_random(&seed)%6);
            if (flow_random(&seed) & 1) code[i+2].a = (uint32_t)flow_random(&seed)%3 + 1;
        }
        code[15].op = (SilOp)(SIL_ADD + flow_random(&seed)%6);
        SilBlock blocks[] = {{0,5},{5,4},{9,4},{13,4}};
        SilFunction f = {.insts=code,.count=LENGTH(code),.capacity=LENGTH(code),
            .blocks=blocks,.block_count=LENGTH(blocks),.result=t,.params={SIL_BOOL,t},.param_count=2};
        uint64_t input = flow_random(&seed);
        uint64_t left = eval(&f, 1, input), right = eval(&f, 0, input);
        optimize(&f);
        assert(eval(&f, 1, input) == left && eval(&f, 0, input) == right);
    }
}

static void test_flow(void) {
    test_long_chain();
    test_flow_random();
    test_retry_inline();
    test_dominance();
    test_phi_pack();
    test_repeated_branch();
}

/* Native benchmarks. */
typedef struct Kernel {
    const char *name;
    SilType type;
    uint64_t factor, stride, bias;
    SilOp combine;
    bool add_seed;
} Kernel;

static const Kernel kernels[] = {
    {"advance", SIL_I64, UINT64_C(6364136223846793005), 0, 1442695040888963407, SIL_ADD, false},
    {"digest", SIL_I64, 31, 7, 0, SIL_ADD, true},
    {"stamp", SIL_I64, 33, 7, 0, SIL_XOR, true},
    {"advance32", SIL_I32, 1664525, 0, 1013904223, SIL_ADD, false},
    {"digest32", SIL_I32, 74, UINT32_MAX, 11, SIL_ADD, true},
    {"stamp32", SIL_I32, 33, 7, 0, SIL_XOR, true},
    {"prefix", SIL_I64, 1, 9, 8, SIL_ADD, true},
    {"prefix32", SIL_I32, 1, 13, 0, SIL_ADD, false},
    {"replace", SIL_I64, 0, 19, 0, SIL_ADD, true},
    {"even", SIL_I64, 42, UINT64_MAX, 37, SIL_ADD, true},
    {"reverse", SIL_I64, UINT64_MAX, 15, UINT64_MAX, SIL_ADD, false}
};

static void emit_kernel(MeBuilder *obj, int text, const Kernel *k) {
    SilType t = k->type;
    SilInst code[32] = {
        {SIL_ARG,t,0,0,0}, {SIL_ARG,t,0,0,1}, {SIL_CONST,t,0,0,0}, {SIL_CONST,t,0,0,1},
        {SIL_CONST,t,0,0,k->factor}, {SIL_CONST,t,0,0,k->stride}, {SIL_CONST,t,0,0,k->bias},
        {SIL_JUMP,SIL_VOID,0,0,1},
        {SIL_PHI,t,17,2,SIL_PREDS(2,0)}, {SIL_PHI,t,1,16,SIL_PREDS(0,2)},
        {SIL_SLT,SIL_BOOL,8,0,0}, {SIL_BRANCH,SIL_VOID,10,2,3},
        {SIL_MUL,t,9,4,0}, {SIL_MUL,t,8,5,0}, {SIL_ADD,t,13,6,0},
        {k->add_seed ? SIL_ADD : SIL_COPY,t,14,1,0}, {k->combine,t,12,15,0},
        {SIL_ADD,t,8,3,0}, {SIL_JUMP,SIL_VOID,0,0,1}, {SIL_RETURN,SIL_VOID,9,0,0}
    };
    SilBlock blocks[] = {{0,8},{8,4},{12,7},{19,1}};
    SilFunction f = {.insts=code,.count=20,.capacity=LENGTH(code),
        .blocks=blocks,.block_count=LENGTH(blocks),.result=t,.params={t,t},.param_count=2};
    uint64_t expected[64];
    for (uint64_t i = 0; i < LENGTH(expected); ++i)
        expected[i] = eval(&f, i, UINT64_MAX - i);
    SilOptStats s = optimize(&f);
    if (k->stride > 1) assert(s.reduced == 1);
    for (uint64_t i = 0; i < LENGTH(expected); ++i)
        assert(eval(&f, i, UINT64_MAX - i) == expected[i]);
    char symbol[48];
    snprintf(symbol, sizeof(symbol), "_opt_%s", k->name);
    size_t n = emit_native(obj, text, symbol, &f, NULL, 0);
    for (size_t cap = 1; cap < n; ++cap) {
        uint32_t words[256];
        assert(cap < LENGTH(words));
        words[cap] = 0x12345678;
        assert(!sil_lower_arm64(&f, words, cap, NULL, NULL));
        assert(words[cap] == 0x12345678);
    }
}

/* Exercise the ordinary indexed-load instruction under a guard. A null
 * base is valid on the arm where the element is never inspected. */
static void emit_guarded_loads(MeBuilder *obj, int text, FILE *swift) {
    for (unsigned width = 32; width <= 64; width += 32) {
        SilType t = width == 32 ? SIL_I32 : SIL_I64;
        SilInst code[] = {
            {SIL_ARG,SIL_PTR,0,0,0}, {SIL_ARG,SIL_I64,0,0,1},
            {SIL_CONST,SIL_I64,0,0,0}, {SIL_SLT,SIL_BOOL,1,2,0},
            {SIL_BRANCH,SIL_VOID,3,1,2},
            {SIL_CONST,t,0,0,17}, {SIL_RETURN,SIL_VOID,5,0,0},
            {SIL_ELEMENT,t,0,1,0}, {SIL_RETURN,SIL_VOID,7,0,0}
        };
        SilBlock blocks[] = {{0,5},{5,2},{7,2}};
        SilFunction f = {.insts=code,.count=LENGTH(code),.capacity=LENGTH(code),
            .blocks=blocks,.block_count=LENGTH(blocks),.result=t,
            .params={SIL_PTR,SIL_I64},.param_count=2};
        optimize(&f);
        char symbol[48];
        snprintf(symbol, sizeof(symbol), "_read_guarded%u", width);
        emit_native(obj, text, symbol, &f, NULL, 0);
        fprintf(swift, "@_silgen_name(\"%s\") func guarded%u(_ p: UnsafePointer<UInt%u>?, "
                       "_ i: Int) -> UInt%u\n", symbol + 1, width, width, width);
    }
    fputs("func testGuarded() {\n"
          "    precondition(guarded32(nil, -1) == 17 && guarded64(nil, Int.min) == 17)\n"
          "    let a: [UInt32] = [55, 7, 0, .max, 1]\n"
          "    let b: [UInt64] = [27, .max, 91, 7, 0]\n"
          "    for i in a.indices {\n"
          "        precondition(guarded32(a, i) == a[i])\n"
          "        precondition(guarded64(b, i) == b[i])\n"
          "    }\n"
          "}\n", swift);
}

static void emit_kernels(MeBuilder *obj, int text, FILE *swift) {
    fputs(
        "typealias KernelFn = (Int, Int) -> Int\n"
        "\n"
        "@inline(never) func benchSample(_ f: KernelFn, _ n: Int, _ salt: Int) -> (UInt64, Int) {\n"
        "    var checksum = salt\n"
        "    let start = DispatchTime.now().uptimeNanoseconds\n"
        "    for j in 0..<512 {\n"
        "        checksum = checksum &+ f(n &+ (j & 31), checksum ^ (j &* 779))\n"
        "    }\n"
        "    let elapsed = DispatchTime.now().uptimeNanoseconds - start\n"
        "    return (elapsed, checksum)\n"
        "}\n"
        "\n"
        "func benchPair(_ label: String, _ reference: KernelFn, _ generated: KernelFn) {\n"
        "    precondition(benchSample(reference, 513, 1).1 == benchSample(generated, 513, 1).1)\n"
        "    var refs = [UInt64](), opts = [UInt64]()\n"
        "    for j in 0..<11 {\n"
        "        let n = 8192 + j * 13\n"
        "        let a = benchSample(j.isMultiple(of: 2) ? reference : generated, n, j)\n"
        "        let b = benchSample(j.isMultiple(of: 2) ? generated : reference, n, j)\n"
        "        precondition(a.1 == b.1)\n"
        "        refs.append(j.isMultiple(of: 2) ? a.0 : b.0)\n"
        "        opts.append(j.isMultiple(of: 2) ? b.0 : a.0)\n"
        "    }\n"
        "    let ref = refs.sorted()[5], opt = opts.sorted()[5]\n"
        "    print(label, \"median ms\", \"swiftc -O\", Double(ref) / 1e6, \"generated\", Double(opt) / 1e6,\n"
        "          \"speedup\", Double(ref) / Double(max(opt, 1)))\n"
        "}\n"
        "\n"
        "func checkKernel<T: FixedWidthInteger & SignedInteger>(_ ref: (T,T) -> T, _ generated: (T,T) -> T) {\n"
        "    let counts: [T] = [.min, -301, -1, 0, 1, 2, 3, 7, 8, 31, 32, 127, 257, 4095, 65536]\n"
        "    let seeds: [T] = [.min, .max, -9, -1, 0, 1, 17, 339]\n"
        "    for n in counts {\n"
        "        for x in seeds {\n"
        "            precondition(ref(n, x) == generated(n, x))\n"
        "        }\n"
        "    }\n"
        "}\n", swift);
    fputs(
        "\n"
        "// Independent transition matrix for trip counts too large to iterate.\n"
        "func largeReference(_ count: UInt64, _ seed: UInt64, _ a: UInt64, _ b: UInt64, _ c: UInt64) -> UInt64 {\n"
        "    func product(_ lhs: [UInt64], _ rhs: [UInt64]) -> [UInt64] {\n"
        "        var out = [UInt64](repeating: 0, count: 9)\n"
        "        for row in 0..<3 {\n"
        "            for col in 0..<3 {\n"
        "                for k in 0..<3 {\n"
        "                    out[row*3+col] &+= lhs[row*3+k] &* rhs[k*3+col]\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "        return out\n"
        "    }\n"
        "    var n = count\n"
        "    var m = [a, b, c, 0, 1, 1, 0, 0, 1]\n"
        "    var p: [UInt64] = [1, 0, 0, 0, 1, 0, 0, 0, 1]\n"
        "    while n != 0 {\n"
        "        if n & 1 != 0 { p = product(p, m) }\n"
        "        m = product(m, m)\n"
        "        n >>= 1\n"
        "    }\n"
        "    return p[0] &* seed &+ p[2]\n"
        "}\n"
        "func checkLarge<T: FixedWidthInteger & SignedInteger>(_ f: (T,T) -> T, _ a: UInt64,\n"
        "                                                       _ b: UInt64, _ bias: UInt64, _ mix: Bool) {\n"
        "    for n: T in [.max, .max - 1, .max / 2, .max / 2 + 1] {\n"
        "        for seed: T in [.min, -7, 0, .max] {\n"
        "            let x = UInt64(truncatingIfNeeded: seed)\n"
        "            let expected = largeReference(UInt64(n), x, a, b, bias &+ (mix ? x : 0))\n"
        "            precondition(f(n, seed) == T(truncatingIfNeeded: expected))\n"
        "        }\n"
        "    }\n"
        "}\n", swift);
    for (size_t j = 0; j < LENGTH(kernels); ++j) {
        const Kernel *k = &kernels[j];
        emit_kernel(obj, text, k);
        const char *t = k->type == SIL_I32 ? "Int32" : "Int";
        fprintf(swift,
            "@_silgen_name(\"opt_%s\") func opt_%s(_ n: %s, _ x: %s) -> %s\n"
            "@inline(never) func ref_%s(_ n: %s, _ seed: %s) -> %s {\n"
            "    let factor = %s(truncatingIfNeeded: UInt64(%llu))\n"
            "    let stride = %s(truncatingIfNeeded: UInt64(%llu))\n"
            "    let bias = %s(truncatingIfNeeded: UInt64(%llu))\n"
            "    var value = seed, i: %s = 0\n"
            "    while i < n {\n"
            "        value = (value &* factor) %s ((i &* stride) &+ bias%s)\n"
            "        i &+= 1\n"
            "    }\n"
            "    return value\n"
            "}\n",
            k->name, k->name, t, t, t, k->name, t, t, t,
            t, (unsigned long long)k->factor, t, (unsigned long long)k->stride,
            t, (unsigned long long)k->bias, t, k->combine == SIL_ADD ? "&+" : "^",
            k->add_seed ? " &+ seed" : "");
    }
    fputs("func testKernels() {\n", swift);
    for (size_t j = 0; j < LENGTH(kernels); ++j) {
        const char *s = kernels[j].name;
        fprintf(swift, "    checkKernel(ref_%s, opt_%s)\n", s, s);
        const Kernel *k = &kernels[j];
        if (k->combine == SIL_ADD)
            fprintf(swift, "    checkLarge(opt_%s, %llu, %llu, %llu, %s)\n", s,
                    (unsigned long long)k->factor, (unsigned long long)k->stride,
                    (unsigned long long)k->bias, k->add_seed ? "true" : "false");
    }
    fputs("    if CommandLine.arguments.contains(\"--bench\") {\n", swift);
    for (size_t j = 0; j < 3; ++j) {
        const char *s = kernels[j].name;
        fprintf(swift, "        benchPair(\"%s\", ref_%s, opt_%s)\n", s, s, s);
    }
    fputs("    }\n}\n", swift);
}

/* Driver. */
/* Run the standalone unit suite with no arguments. In an empty directory,
 * --emit-only also writes the arm64 object and its Swift caller. Compile
 * them together with -parse-as-library -O and run with --bench for timings. */
int main(int argc, char **argv) {
    bool emit = argc == 2 && !strcmp(argv[1], "--emit-only");
    if (argc != 1 && !emit) return 2;
    test_loops();
    test_ownership();
    test_calls();
    test_flow();
    test_scalar_loop();
    test_buffer();
    if (emit) {
        MeBuilder obj;
        me_init(&obj);
        obj.subsections_via_symbols = true;
        int text = me_sec(&obj, "__TEXT", "__text", 4,
                          S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
        FILE *swift = fopen("Client.swift", "wx");
        assert(swift);
        fputs("import Dispatch\n", swift);
        emit_ownership(&obj, text, swift);
        emit_streams(&obj, text, swift);
        emit_periodic(&obj, text, swift);
        emit_buffers(&obj, text, swift);
        emit_guarded_loads(&obj, text, swift);
        emit_kernels(&obj, text, swift);
        fputs("@main struct Runner {\n"
              "    static func main() {\n"
              "        testOwnership()\n"
              "        testStreams()\n"
              "        testPeriodic()\n"
              "        testBuffers()\n"
              "        testGuarded()\n"
              "        testKernels()\n"
              "        print(\"native parity passed\")\n"
              "    }\n"
              "}\n", swift);
        assert(!ferror(swift) && fclose(swift) == 0);
        assert(me_write_obj(&obj, "Optimized.o", 0x000e0000, 0x001b0000));
        me_free(&obj);
    }
    puts("optimizer v2 checks passed");
    return 0;
}
