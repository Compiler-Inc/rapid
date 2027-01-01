#include "../compiler/sil_opt.h"

/* Optimizer unit tests. */
#include <assert.h>
#include <string.h>

#define UT_COUNT(a) (sizeof(a) / sizeof((a)[0]))

static unsigned ut_count_op(const SilFunction *fn, SilOp op) {
    unsigned count = 0;
    for (uint32_t i = 0; i < fn->count; ++i) count += fn->insts[i].op == op;
    return count;
}

static const SilInst *ut_single(const SilFunction *fn, SilOp op) {
    assert(ut_count_op(fn, op) == 1);
    for (uint32_t i = 0; i < fn->count; ++i)
        if (fn->insts[i].op == op) return &fn->insts[i];
    return NULL;
}

static const SilInst *ut_returned(const SilFunction *fn) {
    const SilInst *ret = ut_single(fn, SIL_RETURN);
    assert(fn->result != SIL_VOID && ret->a < fn->count);
    return &fn->insts[ret->a];
}

static SilOptStats ut_optimize(SilFunction *fn) {
    SilOptStats stats = {0};
    assert(sil_verify(fn));
    assert(sil_optimize(fn, &stats));
    assert(sil_verify(fn));
    return stats;
}

/* The caller's instruction and block buffers must survive a failed attempt. */
static void ut_invalid(SilFunction *fn) {
    SilInst saved[16];
    SilBlock blocks[8];
    assert(fn->count <= UT_COUNT(saved) && fn->block_count <= UT_COUNT(blocks));
    uint32_t count = fn->count, nblocks = fn->block_count;
    memcpy(saved, fn->insts, count * sizeof(*saved));
    memcpy(blocks, fn->blocks, nblocks * sizeof(*blocks));
    assert(!sil_verify(fn));
    assert(!sil_optimize(fn, NULL));
    assert(fn->count == count && fn->block_count == nblocks);
    assert(!memcmp(saved, fn->insts, count * sizeof(*saved)));
    assert(!memcmp(blocks, fn->blocks, nblocks * sizeof(*blocks)));
}

static void ut_diamond(void) {
    SilInst code[] = {
        {SIL_ARG,    SIL_BOOL, 0, 0, 0},
        {SIL_ARG,    SIL_I64,  0, 0, 1},
        {SIL_BRANCH, SIL_VOID, 0, 1, 2},
        {SIL_ADD,    SIL_I64,  1, 1, 0},
        {SIL_JUMP,   SIL_VOID, 0, 0, 3},
        {SIL_SUB,    SIL_I64,  1, 1, 0},
        {SIL_JUMP,   SIL_VOID, 0, 0, 3},
        {SIL_PHI,    SIL_I64,  3, 5, SIL_PREDS(1, 2)},
        {SIL_RETURN, SIL_VOID, 7, 0, 0}
    };
    SilBlock blocks[] = {{0, 3}, {3, 2}, {5, 2}, {7, 2}};
    SilFunction fn = {
        .insts = code, .count = UT_COUNT(code), .capacity = UT_COUNT(code),
        .blocks = blocks, .block_count = UT_COUNT(blocks), .result = SIL_I64,
        .params = {SIL_BOOL, SIL_I64}, .param_count = 2
    };
    assert(sil_verify(&fn));
    code[0] = (SilInst){SIL_CONST, SIL_BOOL, 0, 0, 2};
    ut_invalid(&fn);
    code[0] = (SilInst){SIL_ARG, SIL_BOOL, 0, 0, 0};
    code[8].a = 3; /* Defined only on the true path. */
    ut_invalid(&fn);
    code[8].a = 7;
    code[7].imm = SIL_PREDS(2, 1); /* Each incoming value is on the wrong edge. */
    ut_invalid(&fn);
    code[7].imm = SIL_PREDS(1, 1);
    ut_invalid(&fn);
    code[7].imm = SIL_PREDS(1, 2);
    code[5].b = 3; /* A sibling block cannot supply a normal operand. */
    ut_invalid(&fn);
    code[5].b = 1;
    code[2].a = 1;
    ut_invalid(&fn);
    code[2].a = 0;
    code[4].imm = UINT64_MAX;
    ut_invalid(&fn);
    code[4].imm = 3;
    blocks[1].first = 2;
    ut_invalid(&fn);
    blocks[1].first = 3;
    code[8].op = SIL_NOP;
    ut_invalid(&fn);
    code[8].op = SIL_RETURN;
    --fn.capacity;
    ut_invalid(&fn);
    ++fn.capacity;
    ut_optimize(&fn);
    assert(ut_returned(&fn)->op == SIL_PHI);
}

static void ut_loop(void) {
    /* Count from zero while i < n. The backedge definition follows the phi. */
    SilInst code[] = {
        {SIL_ARG,    SIL_I64,  0, 0, 0},
        {SIL_CONST,  SIL_I64,  0, 0, 0},
        {SIL_CONST,  SIL_I64,  0, 0, 1},
        {SIL_JUMP,   SIL_VOID, 0, 0, 1},
        {SIL_PHI,    SIL_I64,  1, 7, SIL_PREDS(0, 2)},
        {SIL_SLT,    SIL_BOOL, 4, 0, 0},
        {SIL_BRANCH, SIL_VOID, 5, 2, 3},
        {SIL_ADD,    SIL_I64,  4, 2, 0},
        {SIL_JUMP,   SIL_VOID, 0, 0, 1},
        {SIL_RETURN, SIL_VOID, 4, 0, 0}
    };
    SilBlock blocks[] = {{0, 4}, {4, 3}, {7, 2}, {9, 1}};
    SilFunction fn = {
        .insts = code, .count = UT_COUNT(code), .capacity = UT_COUNT(code),
        .blocks = blocks, .block_count = UT_COUNT(blocks), .result = SIL_I64,
        .params = {SIL_I64}, .param_count = 1
    };
    code[7].a = 7;
    ut_invalid(&fn);
    code[7].a = 4;
    code[4].b = UINT32_MAX;
    ut_invalid(&fn);
    code[4].b = 7;
    ut_optimize(&fn);
    const SilInst *phi = ut_returned(&fn);
    assert(phi->op == SIL_PHI && fn.insts[phi->b].op == SIL_ADD);
    assert(fn.insts[phi->a].op == SIL_CONST && fn.insts[phi->a].imm == 0);
    assert(ut_count_op(&fn, SIL_BRANCH) == 1 && ut_count_op(&fn, SIL_SLT) == 1);
}

static void ut_folding(void) {
    static const struct {
        SilOp op;
        SilType input, result;
        uint64_t a, b, expected;
    } cases[] = {
        {SIL_ADD, SIL_I32,  SIL_I32,  UINT32_MAX, 2, 1},
        {SIL_SUB, SIL_I64,  SIL_I64,  0, 1, UINT64_MAX},
        {SIL_MUL, SIL_I64,  SIL_I64,  UINT64_MAX, 2, UINT64_MAX - 1},
        {SIL_AND, SIL_I32,  SIL_I32,  0x3c, 0x0f, 0x0c},
        {SIL_OR,  SIL_I64,  SIL_I64,  0x30, 0x0f, 0x3f},
        {SIL_XOR, SIL_I32,  SIL_I32,  0x3c, 0x0f, 0x33},
        {SIL_EQ,  SIL_BOOL, SIL_BOOL, 1, 0, 0},
        {SIL_SLT, SIL_I32,  SIL_BOOL, UINT32_MAX, 0, 1},
        {SIL_SLT, SIL_I64,  SIL_BOOL, 0, UINT64_C(1) << 63, 0}
    };
    for (size_t i = 0; i < UT_COUNT(cases); ++i) {
        SilInst code[] = {
            {SIL_CONST, cases[i].input, 0, 0, cases[i].a},
            {SIL_CONST, cases[i].input, 0, 0, cases[i].b},
            {cases[i].op, cases[i].result, 0, 1, 0},
            {SIL_RETURN, SIL_VOID, 2, 0, 0}
        };
        SilBlock block = {0, UT_COUNT(code)};
        SilFunction fn = {
            .insts = code, .count = UT_COUNT(code), .capacity = UT_COUNT(code),
            .blocks = &block, .block_count = 1, .result = cases[i].result
        };
        SilOptStats stats = ut_optimize(&fn);
        const SilInst *v = ut_returned(&fn);
        assert(stats.folded && v->op == SIL_CONST && v->imm == cases[i].expected);
        assert(v->type == cases[i].result && ut_count_op(&fn, SIL_CONST) == 1);
    }
}

static void ut_copies(void) {
    SilInst code[] = {
        {SIL_ARG,    SIL_I64,  0, 0, 0},
        {SIL_ARG,    SIL_I64,  0, 0, 1},
        {SIL_COPY,   SIL_I64,  0, 0, 0},
        {SIL_COPY,   SIL_I64,  2, 0, 0},
        {SIL_ADD,    SIL_I64,  3, 1, 0},
        {SIL_ADD,    SIL_I64,  0, 1, 0},
        {SIL_MUL,    SIL_I64,  4, 5, 0},
        {SIL_SUB,    SIL_I64,  0, 1, 0},
        {SIL_XOR,    SIL_I64,  7, 6, 0},
        {SIL_RETURN, SIL_VOID, 6, 0, 0}
    };
    SilBlock block = {0, UT_COUNT(code)};
    SilFunction fn = {
        .insts = code, .count = UT_COUNT(code), .capacity = UT_COUNT(code),
        .blocks = &block, .block_count = 1, .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    code[2].op = SIL_RETAIN;
    code[2].type = SIL_VOID;
    ut_invalid(&fn);
    code[2].op = SIL_COPY;
    code[2].type = SIL_I64;
    code[4].type = SIL_I32;
    ut_invalid(&fn);
    code[4].type = SIL_I64;
    fn.nonescaping = 1;
    ut_invalid(&fn);
    fn.nonescaping = 0;
    SilOptStats stats = ut_optimize(&fn);
    assert(stats.copies && stats.commoned && stats.dead);
    assert(!ut_count_op(&fn, SIL_COPY) && !ut_count_op(&fn, SIL_SUB));
    assert(!ut_count_op(&fn, SIL_XOR) && ut_count_op(&fn, SIL_ADD) == 1);
    const SilInst *product = ut_returned(&fn);
    assert(product->op == SIL_MUL && product->a == product->b);
    assert(fn.insts[product->a].op == SIL_ADD);
    assert(sil_optimize(&fn, NULL) && sil_verify(&fn));
}

static void ut_inline(void) {
    /* Swapped actual arguments check the parameter mapping of a noncommutative op. */
    SilInst body[] = {
        {SIL_ARG,    SIL_I64,  0, 0, 0},
        {SIL_ARG,    SIL_I64,  0, 0, 1},
        {SIL_SUB,    SIL_I64,  0, 1, 0},
        {SIL_CONST,  SIL_I64,  0, 0, 3},
        {SIL_MUL,    SIL_I64,  2, 3, 0},
        {SIL_RETURN, SIL_VOID, 4, 0, 0}
    };
    SilBlock block = {0, UT_COUNT(body)};
    SilFunction callee = {
        .insts = body, .count = UT_COUNT(body), .capacity = UT_COUNT(body),
        .blocks = &block, .block_count = 1, .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    const SilFunction *targets[] = {&callee};
    SilInst code[24] = {
        {SIL_CONST,  SIL_I64,  0, 0, 5},
        {SIL_CONST,  SIL_I64,  0, 0, 9},
        {SIL_CALL,   SIL_I64,  1, 0, 0},
        {SIL_ADD,    SIL_I64,  2, 0, 0},
        {SIL_RETURN, SIL_VOID, 3, 0, 0}
    };
    SilBlock caller = {0, 5};
    SilFunction fn = {
        .insts = code, .count = caller.count, .capacity = UT_COUNT(code),
        .blocks = &caller, .block_count = 1, .result = SIL_I64,
        .callees = targets, .callee_count = 1
    };
    code[2].imm = 1;
    ut_invalid(&fn);
    code[2].imm = 0;
    assert(sil_verify(&callee));
    /* A valid caller without room for the larger body keeps the call. */
    SilInst tight[5];
    memcpy(tight, code, sizeof(tight));
    SilBlock tight_block = caller;
    SilFunction compact = fn;
    compact.insts = tight;
    compact.capacity = UT_COUNT(tight);
    compact.blocks = &tight_block;
    SilOptStats stats = ut_optimize(&compact);
    assert(!stats.inlined && ut_count_op(&compact, SIL_CALL) == 1);
    assert(compact.count <= compact.capacity);

    stats = ut_optimize(&fn);
    assert(stats.inlined == 1 && !ut_count_op(&fn, SIL_CALL));
    const SilInst *v = ut_returned(&fn);
    assert(v->op == SIL_CONST && v->imm == 17);
    assert(ut_returned(&callee)->op == SIL_MUL && callee.count == UT_COUNT(body));
}

static void ut_arc(void) {
    const SilFunction external = {.result = SIL_I64};
    const SilFunction *targets[] = {&external};
    enum { BORROW, ESCAPE, DISTINCT, BARRIER, REVERSED };
    for (int scenario = BORROW; scenario <= REVERSED; ++scenario) {
        SilInst code[] = {
            {SIL_ARG,     SIL_PTR,  0, 0, 0},
            {SIL_ARG,     SIL_PTR,  0, 0, 1},
            {SIL_RETAIN,  SIL_VOID, 0, 0, 0},
            {SIL_NOP,     SIL_VOID, 0, 0, 0},
            {SIL_RELEASE, SIL_VOID, 0, 0, 0},
            {SIL_RETURN,  SIL_VOID, 0, 0, 0}
        };
        SilBlock block = {0, UT_COUNT(code)};
        SilFunction fn = {
            .insts = code, .count = UT_COUNT(code), .capacity = UT_COUNT(code),
            .blocks = &block, .block_count = 1, .result = SIL_VOID,
            .params = {SIL_PTR, SIL_PTR}, .param_count = 2,
            .nonescaping = scenario == ESCAPE ? 0u : 1u,
            .callees = targets, .callee_count = 1
        };
        if (scenario == DISTINCT) code[4].a = 1;
        if (scenario == BARRIER) code[3] = (SilInst){SIL_CALL, SIL_I64, 0, 0, 0};
        if (scenario == REVERSED) {
            code[2].op = SIL_RELEASE;
            code[4].op = SIL_RETAIN;
        }
        SilOptStats stats = ut_optimize(&fn);
        assert(stats.arc_pairs == (size_t)(scenario == BORROW));
        assert(ut_count_op(&fn, SIL_RETAIN) == (unsigned)(scenario != BORROW));
        assert(ut_count_op(&fn, SIL_RELEASE) == (unsigned)(scenario != BORROW));
        if (scenario == BARRIER) {
            /* The result is unused, but the call can observe reference counts. */
            assert(ut_single(&fn, SIL_RETAIN) < ut_single(&fn, SIL_CALL));
            assert(ut_single(&fn, SIL_CALL) < ut_single(&fn, SIL_RELEASE));
        }
    }
}

static void ut_preserved(const uint32_t *input, size_t count) {
    uint32_t words[16];
    assert(count <= UT_COUNT(words));
    memcpy(words, input, count * sizeof(*words));
    assert(sil_optimize_arm64(words, count, NULL) == count);
    assert(!memcmp(words, input, count * sizeof(*words)));
}

static void ut_peepholes(void) {
    const uint32_t ret = 0xd65f03c0u;
    const uint32_t move = 0xaa0503e5u; /* mov x5, x5 */
    const uint32_t store = 0xf90007e9u, load = 0xf94007e9u; /* x9, [sp, #8] */
    const uint32_t cmp0 = 0xf100001fu, cmp1 = 0xf100003fu; /* cmp xN, #0 */
    const uint32_t cset = 0x9a9f07e0u; /* cset x0, ne */
    SilOptStats stats = {0};
    uint32_t self[] = {move, ret};
    assert(sil_optimize_arm64(self, UT_COUNT(self), &stats) == 1);
    assert(self[0] == ret && stats.moves_removed == 1);

    uint32_t slots[] = {store, load, ret};
    size_t n = sil_optimize_arm64(slots, UT_COUNT(slots), &stats);
    assert(n >= 2 && stats.reloads_removed == 1 && slots[0] == store && slots[n-1] == ret);
    assert(stats.moves_removed == 1); /* Stats accumulate across functions. */
    uint32_t flags[] = {cmp0, cmp1, cset, ret};
    n = sil_optimize_arm64(flags, UT_COUNT(flags), &stats);
    assert(stats.compares_removed == 1 && n >= 3);
    assert(flags[0] == cmp1 && flags[1] == cset && flags[n-1] == ret);

    const uint32_t hazards[][3] = {
        {0x2a0503e5u, 0xaa0503e6u, ret}, /* mov w5, w5 clears upper bits */
        {0xb9000be9u, 0xb9400be9u, ret}, /* str/ldr w9, [sp, #8] */
        {store, load + 0x400, ret},      /* different slots */
        {0xf9000409u, 0xf9400409u, ret}, /* non-stack load can be observable */
        {cmp0, cset, ret},                /* conditional result uses flags */
        {cmp0, 0x9a020020u, ret},        /* adc x0, x1, x2 reads carry */
        {cmp0, 0x6b01801fu, ret},        /* reserved W shift of 32 */
        {cmp0, 0xebc1001fu, ret},        /* reserved compare shift kind */
        {move, 0x10000000u, ret},        /* adr x0, . */
        {move, 0x58000020u, ret},        /* ldr x0, literal */
        {move, 0x54000020u, ret}         /* b.eq +4 */
    };
    for (size_t i = 0; i < UT_COUNT(hazards); ++i)
        ut_preserved(hazards[i], UT_COUNT(hazards[i]));
    const uint32_t clobber[] = {store, 0xd2800029u, load, ret};
    ut_preserved(clobber, UT_COUNT(clobber));
}

static void ut_leaf(void) {
    const uint32_t push = 0xa9bf7bfdu, pop = 0xa8c17bfdu; /* x29, x30 */
    const uint32_t fp = 0x910003fdu; /* mov x29, sp */
    const uint32_t add = 0x91000400u, ret = 0xd65f03c0u;
    SilOptStats stats = {0};
    uint32_t leaf[] = {push, fp, add, pop, ret};
    size_t n = sil_optimize_arm64(leaf, UT_COUNT(leaf), &stats);
    assert(n >= 2 && stats.frames_removed == 1 && leaf[0] == add && leaf[n-1] == ret);
    uint32_t split[] = {
        0xd10083ffu, 0xa9017bfdu, 0x910043fdu, /* sub sp, #32; save; set fp */
        add,
        0xa9417bfdu, 0x910083ffu, ret
    };
    n = sil_optimize_arm64(split, UT_COUNT(split), &stats);
    assert(n >= 2 && stats.frames_removed == 2 && split[0] == add && split[n-1] == ret);
    const uint32_t hazards[] = {
        0x94000000u, /* bl */
        0xd63f0200u, /* blr x16 */
        0x910003e0u, /* mov x0, sp */
        0xaa1d03e0u, /* mov x0, x29 */
        0xaa0003feu, /* mov x30, x0 */
        0xf9400be0u  /* ldr x0, [sp, #16] */
    };
    for (size_t i = 0; i < UT_COUNT(hazards); ++i) {
        const uint32_t frame[] = {push, fp, hazards[i], pop, ret};
        ut_preserved(frame, UT_COUNT(frame));
    }
}

enum { UT_INSTS = 47 };

static uint64_t ut_random(uint64_t *state) {
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

/* Independent interpreter. Unsigned arithmetic wraps even at the signed
 * extrema, and truncating each result models the narrower SSA type. */
static uint64_t ut_eval(const SilInst *code, uint32_t n, const uint64_t args[2]) {
    uint64_t v[UT_INSTS] = {0};
    assert(n <= UT_INSTS);
    for (uint32_t i = 0; i < n; ++i) {
        const SilInst *s = &code[i];
        switch (s->op) {
            case SIL_NOP: continue;
            case SIL_ARG:   v[i] = args[s->imm]; break;
            case SIL_CONST: v[i] = s->imm; break;
            case SIL_COPY:  v[i] = v[s->a]; break;
            case SIL_ADD:   v[i] = v[s->a] + v[s->b]; break;
            case SIL_SUB:   v[i] = v[s->a] - v[s->b]; break;
            case SIL_MUL:   v[i] = v[s->a] * v[s->b]; break;
            case SIL_AND:   v[i] = v[s->a] & v[s->b]; break;
            case SIL_OR:    v[i] = v[s->a] | v[s->b]; break;
            case SIL_XOR:   v[i] = v[s->a] ^ v[s->b]; break;
            case SIL_RETURN: return v[s->a];
            default: assert(false);
        }
        if (s->type == SIL_I32) v[i] &= UINT32_MAX;
    }
    assert(false);
    return 0;
}

static void ut_random_graphs(void) {
    static const SilOp ops[] = {SIL_ADD, SIL_MUL, SIL_AND, SIL_OR, SIL_XOR, SIL_SUB};
    uint64_t seed = UINT64_C(0x5a17d1ff312bc299);
    SilOptStats stats = {0};
    for (unsigned trial = 0; trial < 128; ++trial) {
        SilType t = trial % 2 ? SIL_I32 : SIL_I64;
        SilInst code[UT_INSTS] = {{SIL_ARG, t, 0, 0, 0}, {SIL_ARG, t, 0, 0, 1}};
        for (uint32_t i = 2; i < 42; ++i) {
            uint64_t bits = ut_random(&seed);
            uint32_t a = (bits & 1) ? i - 1 : (uint32_t)(bits >> 32) % i;
            uint32_t b = (uint32_t)(bits >> 8) % i;
            SilOp op = ops[(bits >> 16) % UT_COUNT(ops)];
            if (i % 7 == 2) code[i] = (SilInst){SIL_CONST, t, 0, 0, bits};
            else if (i % 7 == 4) code[i] = (SilInst){SIL_COPY, t, i - 1, 0, 0};
            else code[i] = (SilInst){op, t, a, b, 0};
        }
        /* Keep both operand orders live through a copy. Exclude subtraction. */
        SilOp op = ops[trial % (UT_COUNT(ops) - 1)];
        code[42] = (SilInst){SIL_COPY, t, 41, 0, 0};
        code[43] = (SilInst){op, t, 42, 0, 0};
        code[44] = (SilInst){op, t, 0, 41, 0};
        code[45] = (SilInst){SIL_ADD, t, 43, 44, 0};
        code[46] = (SilInst){SIL_RETURN, SIL_VOID, 45, 0, 0};
        SilInst original[UT_INSTS];
        memcpy(original, code, sizeof(code));
        SilBlock block = {0, UT_INSTS};
        SilFunction fn = {
            .insts = code, .count = UT_INSTS, .capacity = UT_INSTS,
            .blocks = &block, .block_count = 1, .result = t,
            .params = {t, t}, .param_count = 2
        };
        assert(sil_verify(&fn) && sil_optimize(&fn, &stats) && sil_verify(&fn));
        for (unsigned j = 0; j < 32; ++j) {
            uint64_t args[2];
            args[0] = j == 0 ? UINT64_MAX : ut_random(&seed);
            args[1] = j == 0 ? 0 : ut_random(&seed);
            assert(ut_eval(original, UT_INSTS, args) == ut_eval(fn.insts, fn.count, args));
        }
    }
    assert(stats.commoned && stats.copies && stats.dead);
}

static void unit_tests(void) {
    assert(!sil_verify(NULL));
    ut_diamond();
    ut_loop();
    ut_folding();
    ut_copies();
    ut_inline();
    ut_arc();
    ut_random_graphs();
    ut_peepholes();
    ut_leaf();
}

#undef UT_COUNT

/* Native differential tests. Build at the repository root with
 * clang -std=c11 -O2 -Wall -Wextra -Werror compiler/sil_opt.c tests/test_ext_sil_opt.c -o opt-test
 * Run the test on arm64. --emit-only writes the object and Swift client
 * in the current build directory for independent linking and profiling. */
#include "../compiler/macho_emit.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static void test_pruning(void) {
    /* The untaken branch even contains a call. It must be removed, along
     * with its edge into the PHI. IDs change during block compaction. */
    const SilFunction external = {.result = SIL_I64};
    const SilFunction *targets[] = {&external};
    for (unsigned take = 0; take < 2; ++take) {
        SilInst code[] = {
            {SIL_CONST, SIL_BOOL, 0, 0, take}, {SIL_BRANCH, SIL_VOID, 0, 1, 2},
            {SIL_CALL, SIL_I64, 0, 0, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_CONST, SIL_I64, 0, 0, 37}, {SIL_JUMP, SIL_VOID, 0, 0, 3},
            {SIL_PHI, SIL_I64, 2, 4, SIL_PREDS(1, 2)},
            {SIL_RETURN, SIL_VOID, 6, 0, 0}
        };
        SilBlock blocks[] = {{0, 2}, {2, 2}, {4, 2}, {6, 2}};
        SilFunction fn = {
            .insts = code, .count = LENGTH(code), .capacity = LENGTH(code),
            .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
            .callees = targets, .callee_count = 1
        };
        ut_optimize(&fn);
        assert(fn.block_count == 3 && ut_count_op(&fn, SIL_CALL) == take);
        assert(ut_returned(&fn)->op == (take ? SIL_CALL : SIL_CONST));
        assert(!ut_count_op(&fn, SIL_PHI) && !ut_count_op(&fn, SIL_BRANCH));
        uint32_t small[2] = {0, 0xcafebabe};
        size_t n = 0;
        assert(!sil_lower_arm64(&fn, small, 1, NULL, &n));
        assert(n == take && small[1] == 0xcafebabe);
    }
}

static size_t emit_function(MeBuilder *m, int text, const char *name, SilFunction *fn) {
    uint32_t code[2048];
    SilRelocation fixups[32];
    size_t nr = LENGTH(fixups);
    size_t n = sil_lower_arm64(fn, code, LENGTH(code), fixups, &nr);
    assert(n && nr <= LENGTH(fixups));
    if (!nr) n = sil_optimize_arm64(code, n, NULL);
    me_align(m, text, 2);
    me_def_here(m, name, text, true, false, false);
    size_t fix = 0;
    for (size_t i = 0; i < n; ++i) {
        if (fix < nr && fixups[fix].word == i) {
            SilRelocation r = fixups[fix++];
            assert(r.kind != SIL_CALL || r.target == 0);
            me_emit_bl(m, text, r.kind == SIL_RETAIN ? "_swift_retain" :
                                r.kind == SIL_RELEASE ? "_swift_release" : "_sil_mix");
        } else me_emit_u32(m, text, code[i]);
    }
    assert(fix == nr);
    return n;
}

static void emit_loops(MeBuilder *m, int text) {
    SilInst body[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 33}, {SIL_MUL, SIL_I64, 0, 2, 0},
        {SIL_XOR, SIL_I64, 3, 1, 0}, {SIL_RETURN, SIL_VOID, 4, 0, 0}
    };
    SilBlock single = {0, LENGTH(body)};
    SilFunction callee = {
        .insts = body, .capacity = LENGTH(body), .count = LENGTH(body),
        .blocks = &single, .block_count = 1, .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    const SilFunction *targets[] = {&callee};
    emit_function(m, text, "_sil_mix", &callee);
    SilInst hot[32] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 2, 15, SIL_PREDS(0, 2)},
        {SIL_PHI, SIL_I64, 1, 14, SIL_PREDS(0, 2)},
        {SIL_SLT, SIL_BOOL, 5, 0, 0}, {SIL_BRANCH, SIL_VOID, 7, 2, 3},
        {SIL_COPY, SIL_I64, 6, 0, 0}, {SIL_ADD, SIL_I64, 9, 5, 0},
        {SIL_ADD, SIL_I64, 5, 9, 0}, {SIL_MUL, SIL_I64, 10, 11, 0},
        {SIL_CALL, SIL_I64, 9, 5, 0}, {SIL_ADD, SIL_I64, 13, 2, 0},
        {SIL_ADD, SIL_I64, 5, 3, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_RETURN, SIL_VOID, 6, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 4}, {9, 8}, {17, 1}};
    SilFunction loop = {
        .insts = hot, .count = 18, .capacity = LENGTH(hot),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2,
        .callees = targets, .callee_count = 1
    };
    size_t before = emit_function(m, text, "_sil_base", &loop);
    SilOptStats stats = ut_optimize(&loop);
    assert(stats.inlined && stats.copies && stats.commoned && stats.dead);
    size_t after = emit_function(m, text, "_sil_fast", &loop);
    assert(after < before);
    printf("integer loop %zu -> %zu instructions\n", before, after);

    SilInst arc[] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_PTR, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 33}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_PHI, SIL_I64, 2, 14, SIL_PREDS(0, 2)},
        {SIL_PHI, SIL_I64, 3, 12, SIL_PREDS(0, 2)},
        {SIL_SLT, SIL_BOOL, 6, 0, 0}, {SIL_BRANCH, SIL_VOID, 8, 2, 3},
        {SIL_RETAIN, SIL_VOID, 1, 0, 0}, {SIL_MUL, SIL_I64, 7, 4, 0},
        {SIL_XOR, SIL_I64, 11, 6, 0}, {SIL_RELEASE, SIL_VOID, 1, 0, 0},
        {SIL_ADD, SIL_I64, 6, 3, 0}, {SIL_JUMP, SIL_VOID, 0, 0, 1},
        {SIL_RETURN, SIL_VOID, 7, 0, 0}
    };
    SilBlock arc_blocks[] = {{0, 6}, {6, 4}, {10, 6}, {16, 1}};
    SilFunction borrow = {
        .insts = arc, .count = LENGTH(arc), .capacity = LENGTH(arc),
        .blocks = arc_blocks, .block_count = LENGTH(arc_blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_PTR}, .param_count = 2, .nonescaping = 2
    };
    before = emit_function(m, text, "_sil_arc_base", &borrow);
    stats = ut_optimize(&borrow);
    assert(stats.arc_pairs == 1);
    after = emit_function(m, text, "_sil_arc_fast", &borrow);
    assert(after < before);
    printf("ARC loop %zu -> %zu instructions\n", before, after);
}

/* Force spills and a cycle of stack-to-stack PHI assignments.
 * The two values swap places simultaneously on every backedge. */
static void emit_swap(MeBuilder *m, int text) {
    SilInst code[48] = {
        {SIL_ARG, SIL_I64, 0, 0, 0}, {SIL_ARG, SIL_I64, 0, 0, 1},
        {SIL_CONST, SIL_I64, 0, 0, 0}, {SIL_CONST, SIL_I64, 0, 0, 1}
    };
    uint32_t cursor = 4, v = 1;
    for (unsigned i = 1; i <= 13; ++i) {
        code[cursor] = (SilInst){SIL_CONST, SIL_I64, 0, 0, i};
        code[cursor + 1] = (SilInst){SIL_SUB, SIL_I64, v, cursor, 0};
        v = cursor + 1;
        cursor += 2;
    }
    code[cursor++] = (SilInst){SIL_JUMP, SIL_VOID, 0, 0, 1};
    uint32_t p = cursor;
    code[cursor++] = (SilInst){SIL_PHI, SIL_I64, 2, p+5, SIL_PREDS(0, 2)};
    code[cursor++] = (SilInst){SIL_PHI, SIL_I64, 1, p+2, SIL_PREDS(0, 2)};
    code[cursor++] = (SilInst){SIL_PHI, SIL_I64, v, p+1, SIL_PREDS(0, 2)};
    code[cursor++] = (SilInst){SIL_SLT, SIL_BOOL, p, 0, 0};
    code[cursor++] = (SilInst){SIL_BRANCH, SIL_VOID, p+3, 2, 3};
    code[cursor++] = (SilInst){SIL_ADD, SIL_I64, p, 3, 0};
    code[cursor++] = (SilInst){SIL_JUMP, SIL_VOID, 0, 0, 1};
    code[cursor++] = (SilInst){SIL_RETURN, SIL_VOID, p+1, 0, 0};
    SilBlock blocks[] = {{0, p}, {p, 5}, {p+5, 2}, {p+7, 1}};
    SilFunction swap = {
        .insts = code, .count = cursor, .capacity = LENGTH(code),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I64,
        .params = {SIL_I64, SIL_I64}, .param_count = 2
    };
    ut_optimize(&swap);
    emit_function(m, text, "_sil_swap", &swap);
}

static void emit_narrow(MeBuilder *m, int text) {
    /* Both paths use the same literal, once as an immediate and once
     * as a returned value. Exercise the highest legal 32-bit shift. */
    SilInst code[] = {
        {SIL_ARG, SIL_I32, 0, 0, 0}, {SIL_ARG, SIL_I32, 0, 0, 1},
        {SIL_CONST, SIL_I32, 0, 0, 0x80000001}, {SIL_EQ, SIL_BOOL, 0, 1, 0},
        {SIL_BRANCH, SIL_VOID, 3, 2, 1}, {SIL_MUL, SIL_I32, 2, 0, 0},
        {SIL_ADD, SIL_I32, 5, 1, 0}, {SIL_RETURN, SIL_VOID, 6, 0, 0},
        {SIL_RETURN, SIL_VOID, 2, 0, 0}
    };
    SilBlock blocks[] = {{0, 5}, {5, 3}, {8, 1}};
    SilFunction narrow = {
        .insts = code, .count = LENGTH(code), .capacity = LENGTH(code),
        .blocks = blocks, .block_count = LENGTH(blocks), .result = SIL_I32,
        .params = {SIL_I32, SIL_I32}, .param_count = 2
    };
    ut_optimize(&narrow);
    emit_function(m, text, "_sil_narrow", &narrow);
}

static const char swift_client[] =
    "import Dispatch\n"
    "@_silgen_name(\"sil_base\") func base(_ n: Int, _ seed: Int) -> Int\n"
    "@_silgen_name(\"sil_fast\") func fast(_ n: Int, _ seed: Int) -> Int\n"
    "@_silgen_name(\"sil_arc_base\") func arcBase(_ n: Int, _ ptr: UnsafeRawPointer) -> Int\n"
    "@_silgen_name(\"sil_arc_fast\") func arcFast(_ n: Int, _ ptr: UnsafeRawPointer) -> Int\n"
    "\n"
    "@_silgen_name(\"sil_swap\") func swapLoop(_ n: Int, _ seed: Int) -> Int\n"
    "@_silgen_name(\"sil_narrow\") func narrow(_ x: Int32, _ y: Int32) -> Int32\n"
    "\n"
    "final class Token {}\n"
    "\n"
    "@inline(never) func original(_ n: Int, _ seed: Int) -> Int {\n"
    "    var value = seed, i = 0\n"
    "    while i < n {\n"
    "        value = (value &* 33) ^ i\n"
    "        i &+= 1\n"
    "    }\n"
    "    return value\n"
    "}\n"
    "\n"
    "@inline(never) func originalARC(_ n: Int, _ token: Token) -> Int {\n"
    "    var value = 1, i = 0\n"
    "    while i < n {\n"
    "        let borrowed = token\n"
    "        withExtendedLifetime(borrowed) { value = (value &* 33) ^ i }\n"
    "        i &+= 1\n"
    "    }\n"
    "    return value\n"
    "}\n"
    "\n"
    "@inline(never) func sample(_ f: (Int) -> Int, _ n: Int, _ expected: Int) -> UInt64 {\n"
    "    let start = DispatchTime.now().uptimeNanoseconds\n"
    "    let result = f(n)\n"
    "    let elapsed = DispatchTime.now().uptimeNanoseconds - start\n"
    "    precondition(result == expected)\n"
    "    return elapsed\n"
    "}\n"
    "\n"
    "func bench(_ name: String, _ ref: (Int) -> Int, _ slow: (Int) -> Int, _ opt: (Int) -> Int) {\n"
    "    var a = [UInt64](), b = a, c = a\n"
    "    for j in 0..<11 {\n"
    "        let n = 150000 + j * 133\n"
    "        let value = ref(n)\n"
    "        if j % 2 == 0 {\n"
    "            a.append(sample(slow, n, value))\n"
    "            b.append(sample(opt, n, value))\n"
    "        } else {\n"
    "            b.append(sample(opt, n, value))\n"
    "            a.append(sample(slow, n, value))\n"
    "        }\n"
    "        c.append(sample(ref, n, value))\n"
    "    }\n"
    "    let before = a.sorted()[5], after = b.sorted()[5], native = c.sorted()[5]\n"
    "    print(name, \"median ns, baseline\", before, \"optimized\", after, \"swiftc -O\", native,\n"
    "          \"speedup\", Double(before) / Double(max(after, 1)))\n"
    "}\n"
    "\n"
    "@inline(never) func test(_ token: Token) {\n"
    "    let ptr = UnsafeRawPointer(Unmanaged.passUnretained(token).toOpaque())\n"
    "    defer { withExtendedLifetime(token) {} }\n"
    "    let input: [Int32] = [.min, -71, 0, 1, 8, .max]\n"
    "    let scale = Int32.min &+ 1\n"
    "    for x in input {\n"
    "        for y in input {\n"
    "            precondition(narrow(x, y) == (x == y ? scale : (x &* scale) &+ y))\n"
    "        }\n"
    "    }\n"
    "    for n in [-10, 0, 1, 2, 3, 17, 255, 4096] {\n"
    "        for seed in [Int.min, -71, 0, 42, Int.max] {\n"
    "            let swapped = n > 0 && n % 2 == 1 ? seed &- 91 : seed\n"
    "            precondition(swapLoop(n, seed) == swapped)\n"
    "            let value = original(n, seed)\n"
    "            precondition(base(n, seed) == value)\n"
    "            precondition(fast(n, seed) == value)\n"
    "        }\n"
    "        let value = originalARC(n, token)\n"
    "        precondition(arcBase(n, ptr) == value && arcFast(n, ptr) == value)\n"
    "    }\n"
    "    bench(\"integer\", { original($0, 9) }, { base($0, 9) }, { fast($0, 9) })\n"
    "    bench(\"ARC\", { originalARC($0, token) }, { arcBase($0, ptr) }, { arcFast($0, ptr) })\n"
    "}\n"
    "\n"
    "@main struct Runner {\n"
    "    static func main() {\n"
    "        weak var last: Token?\n"
    "        do {\n"
    "            let token = Token()\n"
    "            last = token\n"
    "            test(token)\n"
    "        }\n"
    "        precondition(last == nil)\n"
    "        print(\"native optimizer parity passed\")\n"
    "    }\n"
    "}\n";

int main(int argc, char **argv) {
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    unit_tests();
    test_pruning();
    char temp[] = "sil-opt.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder object;
    me_init(&object);
    object.subsections_via_symbols = true;
    int text = me_sec(&object, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    emit_loops(&object, text);
    emit_swap(&object, text);
    emit_narrow(&object, text);
    assert(me_write_obj(&object, "Loops.o", 0x000e0000, 0x001b0000));
    me_free(&object);
    FILE *f = fopen("Runner.swift", "w");
    assert(f && fputs(swift_client, f) >= 0 && fclose(f) == 0);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -O -parse-as-library -warnings-as-errors "
                  "Runner.swift Loops.o -o runner") == 0);
    assert(system("timeout 5 ./runner") == 0);
    assert(!remove("Loops.o") && !remove("Runner.swift") && !remove("runner"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
