/* Run emitted vector operations on whole buffers. Use independent scalar
 * lane computations and compare the result including both guard regions. */
#include "pm.h"
#include "em_internal.h"
#include "ir.h"

#include <fenv.h>
#include <math.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>

typedef enum {
    ADD, SUB, MUL, AND, OR, XOR, SHL, LSHR, ASHR, SWAP, POP, CLZ, CTZ, SEXT, ZEXT, TRUNC,
    FADD, FSUB, FMUL, FDIV, FNEG, ABS, ROOT, MAX, MIN,
    CEIL, FLOOR, TOWARD_ZERO, ROUND, RINT, NEARBY, FUSED,
    FPEXT, FPTRUNC, TO_SI, TO_UI, FROM_SI, FROM_UI
} Op;

static const char *const names[] = {
    "add", "sub", "mul", "and", "or", "xor", "shl", "lshr", "ashr",
    "int_bswap", "int_ctpop", "int_ctlz", "int_cttz", "sext", "zext", "trunc",
    "fadd", "fsub", "fmul", "fdiv", "fneg", "int_fabs", "int_sqrt", "int_maxnum", "int_minnum",
    "int_ceil", "int_floor", "int_trunc", "int_round", "int_rint", "int_nearbyint", "int_fma",
    "fpext", "fptrunc", "fptosi", "fptoui", "sitofp", "uitofp"
};

static const Ty *vector_type(OneCx *cx, bool fp, unsigned width, unsigned lanes) {
    return ty_builtin(cx, one_printf(cx->arena, "Vec%ux%s%u", lanes, fp ? "FPIEEE" : "Int", 8 * width));
}

static double from_bits(uint64_t x, unsigned width) {
    float f;
    double d;
    if (width == 4) { memcpy(&f, &x, 4); return f; }
    memcpy(&d, &x, 8);
    return d;
}

static uint64_t as_bits(double value, unsigned width) {
    uint64_t x = 0;
    if (width == 4) {
        float f = (float)value;
        memcpy(&x, &f, 4);
    } else memcpy(&x, &value, 8);
    return x;
}

static uint64_t reference(Op op, unsigned width, unsigned out, uint64_t x, uint64_t y) {
    uint64_t sign = UINT64_C(1) << (8 * width - 1);
    switch (op) {
    case ADD: return x + y;
    case SUB: return x - y;
    case MUL: return x * y;
    case AND: return x & y;
    case OR: return x | y;
    case XOR: return x ^ y;
    case SHL: return x << (y & 63);
    case LSHR: return x >> (y & 63);
    case ASHR: return (uint64_t)((int64_t)((x ^ sign) - sign) >> (y & 63));
    case SWAP: {
        uint64_t result = 0;
        for (unsigned n = 0; n < width; ++n) result = (result << 8) | ((x >> (8*n)) & 255);
        return result;
    }
    case POP: return __builtin_popcountll(x);
    case CLZ: return x ? __builtin_clzll(x) - (64 - width * 8) : width * 8;
    case CTZ: return x ? (unsigned)__builtin_ctzll(x) : width * 8;
    case SEXT: return (x ^ sign) - sign;
    case ZEXT: case TRUNC: return x;
    case FROM_SI: return as_bits((double)(int64_t)((x ^ sign) - sign), out);
    case FROM_UI: return as_bits((double)x, out);
    default: break;
    }
    double a = from_bits(x, width), b = from_bits(y, width);
    switch (op) {
    case FADD: return as_bits(a + b, out);
    case FSUB: return as_bits(a - b, out);
    case FMUL: return as_bits(a * b, out);
    case FDIV: return as_bits(a / b, out);
    case FNEG: return x ^ sign;
    case ABS: return x & ~sign;
    case ROOT: return as_bits(sqrt(a), out);
    case MAX: return as_bits(fmax(a, b), out);
    case MIN: return as_bits(fmin(a, b), out);
    case CEIL: return as_bits(ceil(a), out);
    case FLOOR: return as_bits(floor(a), out);
    case TOWARD_ZERO: return as_bits(trunc(a), out);
    case ROUND: return as_bits(round(a), out);
    case RINT: return as_bits(rint(a), out);
    case NEARBY: return as_bits(nearbyint(a), out);
    case FPEXT: case FPTRUNC: return as_bits(a, out);
    case TO_SI: return (uint64_t)(int64_t)a;
    case TO_UI: return (uint64_t)a;
    default: return 0;
    }
}

static IrB buffer_function(EmModule *em, const char *name) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer");
    IrSlotTy ptr = {.ty = raw, .conv = IR_IN_TRIVIAL}, params[] = {ptr, ptr, ptr};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = params, .param_count = 3});
    IrFunc *f = ir_func(em->ir, name, IR_PRIVATE, sig, NULL);
    return ir_builder(f);
}

static const uint32_t *emit_test(EmModule *em, IrFunc *f, size_t *count) {
    OneCx *cx = em->cx;
    const char *name = f->symbol;
    f->stage = IR_CANONICAL;
    ir_preds(f);
    MeSec *sec = me_section(em->me, em->cg->secs.text);
    size_t rels = sec->nrels;
    if (!ir_verify_func(em->ir, f) || !em_function(em, f) || sec->nrels != rels) return NULL;
    int symbol = me_find_sym(em->me, one_printf(cx->scratch, "_%s", name));
    if (symbol < 0) return NULL;
    size_t start = em->me->syms[symbol].sec_off;
    *count = (sec->len - start) / 4;
    return (const uint32_t *)(const void *)(sec->data + start);
}

static bool run_vector(EmModule *em, Op op, unsigned width, unsigned out, unsigned lanes, bool same,
                       unsigned local, int *checks) {
    OneCx *cx = em->cx;
    bool floats = op >= FADD && op <= TO_UI;
    const Ty *src = vector_type(cx, floats, width, lanes);
    const Ty *dst = vector_type(cx, op >= FADD && op != TO_SI && op != TO_UI, out, lanes);
    bool binary = op <= ASHR || (op >= FADD && op <= FDIV) || op == MIN || op == MAX;
    const char *name = one_printf(cx->arena, "vec_%s_%u_%u_%u_%u_%u", names[op], width, out,
                                  lanes, (unsigned)same, local);
    IrB b = buffer_function(em, name);
    IrValue **arg = b.block->params.items;
    IrValue *values[3];
    unsigned count_in = op == FUSED ? 3 : binary ? 2 : 1;
    for (unsigned n = 0; n < (same ? 1 : count_in); ++n) {
        IrValue *addr = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[n], src);
        values[n] = irb_load(&b, addr, IR_F_TRIVIAL);
    }
    if (same) values[1] = values[2] = values[0];
    const char *bi = one_printf(cx->arena, "%s_%.*s", names[op], (int)src->as.builtin.len, src->as.builtin.ptr);
    if (src != dst)
        bi = one_printf(cx->arena, "%s_%.*s", bi, (int)dst->as.builtin.len, dst->as.builtin.ptr);
    const Ty *inner = NULL, *outer = dst;
    if (local >= 2) {
        TyElem member = {.type = dst, .label = sv_from_cstr("data")};
        inner = ty_tuple(cx, &member, 1);
        member.type = inner;
        outer = ty_tuple(cx, &member, 1);
    }
    IrValue *slot = local && local < 4 ? irb_alloc_stack(&b, outer, NULL) : NULL;
    if (op == CLZ || op == CTZ) values[count_in++] = irb_int(&b, ty_builtin(cx, "Int1"), 0);
    IrValue *v = irb_builtin(&b, bi, NULL, dst, values, count_in);
    if (slot) {
        IrValue *result = v;
        if (inner) {
            result = irb_tuple(&b, inner, &result, 1);
            result = irb_tuple(&b, outer, &result, 1);
        }
        irb_store(&b, result, slot, IR_F_TRIVIAL);
        /* A second observer of the unwrapped value needs its own copy. */
        if (local == 3) irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[0], dst), IR_F_TRIVIAL);
        v = irb_load(&b, slot, IR_F_TRIVIAL);
        if (inner) v = irb_elem(&b, irb_elem(&b, v, 0), 0);
        irb_dealloc_stack(&b, slot);
    }
    if (local >= 4) {
        IrValue *part = irb_tuple(&b, inner, &v, 1);
        IrValue *wrap = irb_tuple(&b, outer, &part, 1);
        if (local == 5) irb_store(&b, part, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[0], inner), IR_F_TRIVIAL);
        irb_store(&b, wrap, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[2], outer), IR_F_TRIVIAL);
    } else irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[2], dst), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned packed = 0, copies = 0;
    for (size_t i = 0; i < count; i++) {
        if ((code[i] & 0x9e000000u) == 0x0e000000u) { packed++; copies = 0; }
        if ((code[i] & 0xffc003e0u) == 0xa90003e0u) ++copies;
    }
    if (local == 4 && out * lanes == 64 && copies) {
        fprintf(stderr, "FAIL %s emitted %u redundant stack stores\n", name, copies);
        return false;
    }
    unsigned size = (width > out ? width : out) * lanes;
    unsigned groups = (size + 15) / 16, per_group = 1;
    bool shift = op == SHL || op == LSHR || op == ASHR;
    if (shift) per_group = op == SHL ? 2 : 3;
    if (op == POP) per_group += __builtin_ctz(width);
    if (op == CTZ) per_group += width == 1 ? 1 : 2;
    if (width != out && op != FPEXT && op != FPTRUNC) {
        unsigned ratio = width > out ? width / out : out / width;
        per_group = __builtin_ctz(ratio) + (op >= TO_SI);
    }
    if (packed != per_group * groups + shift) {
        fprintf(stderr, "FAIL %s emitted %u packed operations\n", name, packed);
        return false;
    }
    ++*checks;
    uint64_t state = 19;
    for (unsigned round = 0; round < 8; round++) {
        alignas(16) unsigned char a[512], c[512], actual[544], expected[544];
        memset(actual, 0xa5, sizeof actual);
        memcpy(expected, actual, sizeof actual);
        for (unsigned j = 0; j < lanes; j++) {
            state = state * UINT64_C(6364136223846793005) + 1;
            uint64_t x = round ? state : UINT64_MAX, y = state >> 13;
            if (op >= SHL && op <= CTZ) {
                if (round == 1) x = 0;
                if (round == 2) x = UINT64_C(1) << ((j * 7) % (width * 8));
                if (round == 3) y = j % 2 ? width * 8 - 1 : 0;
                if (round == 4) y = j % 2 ? 64 : width * 8;
            }
            if (floats) {
                double val = round ? (double)(state % 801) * 0.125 : -0.0;
                if ((j & 1) && op != ROOT && op != TO_UI) val = -val;
                x = as_bits(val, width);
                y = as_bits((double)(1 + y % 39) * 0.25, width);
            }
            if (op >= CEIL && op <= NEARBY) {
                if (round == 1) x = as_bits(j % 2 ? -2.5 : 3.5, width);
                if (round == 2) x = as_bits(j % 2 ? INFINITY : -INFINITY, width);
                if (round == 3) x = as_bits(j % 2 ? -NAN : NAN, width) | 7;
                if (round == 4) x = 1 | ((uint64_t)(j & 1) << (width*8 - 1));
            }
            uint64_t z = 0;
            if (op == FUSED) {
                z = as_bits(-(double)(1 + j) / 3, width);
                if (round == 2) {
                    /* Separate rounding would produce zero. */
                    double e = width == 4 ? 0x1p-23 : 0x1p-52;
                    x = as_bits(1 + e, width);
                    y = as_bits(1 - e, width);
                    z = as_bits(-1, width);
                }
                if (same) y = z = x;
                memcpy(actual + 16 + j * width, &z, width);
            }
            memcpy(a + j * width, &x, width);
            memcpy(c + j * width, &y, width);
            uint64_t mask = UINT64_MAX >> (64 - width * 8);
            uint64_t answer = reference(op, width, out, x & mask, (same ? x : y) & mask);
            if (op == FUSED) {
                double m = from_bits(x, width), n = from_bits(y, width), add = from_bits(z, width);
                answer = as_bits(width == 4 ? fmaf((float)m, (float)n, (float)add) : fma(m, n, add), width);
            }
            memcpy(expected + 16 + j * out, &answer, out);
        }
        uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)c, (uintptr_t)(actual + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual) ||
            ((local == 3 || local == 5) && memcmp(a, expected + 16, out * lanes))) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool mask_lane(const char *op, unsigned width, bool fp, uint64_t a, uint64_t b) {
    if (!fp) {
        if (!strcmp(op, "eq")) return a == b;
        if (!strcmp(op, "ne")) return a != b;
        if (*op == 's') {
            uint64_t sign = UINT64_C(1) << (width * 8 - 1);
            a ^= sign;
            b ^= sign;
        }
        return op[1] == 'l' ? (op[2] == 't' ? a < b : a <= b) : (op[2] == 't' ? a > b : a >= b);
    }
    double x = from_bits(a, width), y = from_bits(b, width);
    bool unordered = isnan(x) || isnan(y);
    if (!strcmp(op, "ord")) return !unordered;
    if (!strcmp(op, "uno")) return unordered;
    if (unordered) return *op == 'u';
    if (op[1] == 'e') return x == y;
    if (op[1] == 'n') return x != y;
    return op[1] == 'l' ? (op[2] == 't' ? x < y : x <= y) : (op[2] == 't' ? x > y : x >= y);
}

static bool run_mask(EmModule *em, const char *op, unsigned width, unsigned size, bool fp,
                     bool zero, bool observe, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = size / width;
    const Ty *src = vector_type(cx, fp, width, lanes), *dst = vector_type(cx, false, width, lanes);
    const Ty *bits = ty_builtin(cx, one_printf(cx->arena, "Vec%uxInt1", lanes));
    const char *cmp = one_printf(cx->arena, "%scmp_%s_%.*s", fp ? "f" : "", op,
                                 (int)src->as.builtin.len, src->as.builtin.ptr);
    const char *ext = one_printf(cx->arena, "%cext_%.*s_%.*s", zero ? 'z' : 's',
                                 (int)bits->as.builtin.len, bits->as.builtin.ptr,
                                 (int)dst->as.builtin.len, dst->as.builtin.ptr);
    const char *name = one_printf(cx->arena, "mask_%s_%c_%u", cmp, *ext, (unsigned)observe);
    IrB b = buffer_function(em, name);
    IrValue **arg = b.block->params.items;
    IrValue *in[2];
    for (unsigned k = 0; k < 2; ++k)
        in[k] = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[k], src), IR_F_TRIVIAL);
    IrValue *test = irb_builtin(&b, cmp, NULL, bits, in, 2);
    IrValue *v = irb_builtin(&b, ext, NULL, dst, &test, 1);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[2], dst), IR_F_TRIVIAL);
    if (observe) irb_store(&b, test, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[0], bits), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned packed = 0;
    for (size_t j = 0; j < count; ++j) packed += (code[j] & 0x9e000000u) == 0x0e000000u;
    if (observe ? packed != 0 : packed < (size + 15) / 16) {
        fprintf(stderr, "FAIL %s packed instructions %u\n", name, packed);
        return false;
    }
    ++*checks;
    uint64_t state = 75, mask = UINT64_MAX >> (64 - width * 8);
    for (unsigned round = 0; round < 10; ++round) {
        alignas(16) unsigned char a[64], c[64], actual[96], expected[96];
        memset(actual, 0xc1, sizeof actual);
        memcpy(expected, actual, sizeof actual);
        uint64_t flags = 0;
        for (unsigned j = 0; j < lanes; ++j) {
            state = state * UINT64_C(6364136223846793005) + 1;
            uint64_t x = state & mask, y = (state ^ (state >> 15)) & mask;
            if (fp) {
                x = as_bits((double)(int32_t)state * 0.5, width);
                y = as_bits((double)(int32_t)(state >> 32) * 0.5, width);
                if (round == 1) { x = as_bits(-0.0, width); y = 0; }
                if (round == 2) x = as_bits(j % 2 ? -INFINITY : INFINITY, width);
                if (round == 3) x = as_bits(NAN, width) | 3;
                if (round == 4) y = as_bits(-NAN, width);
                if (round == 5) x = as_bits(INFINITY, width) | 1;
                if (round == 6) { x = 1; y = (uint64_t)(j & 1) << (width * 8 - 1); }
            } else {
                if (round == 1) { x = mask; y = 0; }
                if (round == 2) { x = mask >> 1; y = x + 1; }
            }
            if (!round || (j && j % 3 == 0)) y = x;
            memcpy(a + j * width, &x, width);
            memcpy(c + j * width, &y, width);
            bool set = mask_lane(op, width, fp, x, y);
            flags |= (uint64_t)set << j;
            uint64_t value = set ? (zero ? 1 : mask) : 0;
            memcpy(expected + 16 + j * width, &value, width);
        }
        uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)c, (uintptr_t)(actual + 16)};
        fenv_t saved;
        if (fp && feholdexcept(&saved)) return false;
        int ran = pm_cpu_call(code, count, argv);
        bool invalid = fp && fetestexcept(FE_INVALID);
        if (fp && fesetenv(&saved)) return false;
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual) || invalid != (fp && round == 5) ||
            (observe && memcmp(a, &flags, (lanes + 7) / 8))) {
            fprintf(stderr, "FAIL %s round %u invalid %u\n", name, round, (unsigned)invalid);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool check_masks(EmModule *em, int *checks) {
    const char *ints[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    const char *floats[] = {"oeq", "une", "olt", "ole", "ogt", "oge", "ult", "ule",
                            "ugt", "uge", "ord", "uno", "one", "ueq"};
    for (unsigned fp = 0; fp <= 1; ++fp) {
        unsigned count = fp ? sizeof floats / sizeof *floats : sizeof ints / sizeof *ints;
        for (unsigned k = 0; k < count; ++k) {
            const char *op = fp ? floats[k] : ints[k];
            for (unsigned w = fp ? 4 : 1; w <= 8; w *= 2)
                for (unsigned size = 8; size <= 64; size *= 2) {
                    if (size <= w) continue;
                    if (!run_mask(em, op, w, size, fp, false, false, checks) ||
                        !run_mask(em, op, w, size, fp, true, false, checks)) return false;
                }
            if (!run_mask(em, op, 4, 16, fp, false, true, checks)) return false;
        }
    }
    return true;
}

static bool run_splat(EmModule *em, unsigned width, unsigned bytes, bool scalar, bool fp, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = bytes / width;
    const Ty *in = scalar ? ty_builtin(cx, one_printf(cx->arena, "%s%u", fp ? "FPIEEE" : "Int", 8*width))
                          : vector_type(cx, fp, width, 16 / width);
    const Ty *dst = vector_type(cx, fp, width, lanes);
    const Ty *mask = vector_type(cx, false, 1, lanes);
    const char *name = one_printf(cx->arena, "splat_%u_%u_%u_%u", width, bytes, (unsigned)scalar, (unsigned)fp);
    IrB b = buffer_function(em, name);
    IrValue **args = b.block->params.items;
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], in), IR_F_TRIVIAL);
    IrValue *y = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], in), IR_F_TRIVIAL);
    IrValue *m = irb_builtin(&b, "zeroInitializer", NULL, mask, NULL, 0);
    const char *op = one_printf(cx->arena, "shufflevector_%.*s_%.*s",
        (int)in->as.builtin.len, in->as.builtin.ptr, (int)mask->as.builtin.len, mask->as.builtin.ptr);
    IrValue *v = irb_builtin(&b, op, NULL, dst, (IrValue *[]){x, y, m}, 3);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[2], dst), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    uint32_t dup = (fp ? 0x4e000400u : 0x4e000c00u) | width << 16;
    unsigned repeats = 0;
    for (size_t i = 0; i < count; ++i) if ((code[i] & ~0x3e0u) == dup) ++repeats;
    if (repeats != 1) {
        fprintf(stderr, "FAIL %s emitted %u broadcasts\n", name, repeats);
        return false;
    }
    ++*checks;
    alignas(16) unsigned char a[16], c[16], actual[544], expected[544];
    for (unsigned j = 0; j < sizeof c; ++j) c[j] = 251 - 5 * j;
    for (unsigned round = 0; round < 8; ++round) {
        for (unsigned j = 0; j < sizeof a; ++j) a[j] = 19 * j + 31 * round;
        memset(actual, 0xa5, sizeof actual);
        memcpy(expected, actual, sizeof expected);
        for (unsigned j = 0; j < lanes; ++j) memcpy(expected + 16 + j * width, a, width);
        uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)c, (uintptr_t)(actual + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool run_shuffle(EmModule *em, unsigned width, unsigned size, unsigned out, unsigned mw,
                        bool fp, bool same, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = size / width, results = out / width;
    const Ty *vec = vector_type(cx, fp, width, lanes);
    const Ty *dst = vector_type(cx, fp, width, results);
    const Ty *mask = vector_type(cx, false, mw, results);
    const char *name = one_printf(cx->arena, "shuffle_%u_%u_%u_%u_%u_%u",
                                   width, size, out, mw, (unsigned)fp, (unsigned)same);
    IrB b = buffer_function(em, name);
    IrValue **args = b.block->params.items;
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], vec), IR_F_TRIVIAL);
    IrValue *y = same ? x : irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], vec), IR_F_TRIVIAL);
    IrValue *m = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[2], mask), IR_F_TRIVIAL);
    const char *op = one_printf(cx->arena, "shufflevector_%.*s_%.*s",
        (int)vec->as.builtin.len, vec->as.builtin.ptr, (int)mask->as.builtin.len, mask->as.builtin.ptr);
    IrValue *v = irb_builtin(&b, op, NULL, dst, (IrValue *[]){x, y, m}, 3);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[2], dst), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned tables = 0, step = out == 8 || mw > width * 4 ? 8 : 16;
    uint32_t lookup = 0x0e020000u | (size == 16 ? 0x2000u : 0) | (step == 16 ? 0x40000000u : 0);
    for (size_t i = 0; i < count; ++i) if (code[i] == lookup) ++tables;
    if (tables != (size > 16 ? 0 : out / step)) {
        fprintf(stderr, "FAIL %s emitted %u table lookups\n", name, tables);
        return false;
    }
    ++*checks;
    alignas(16) unsigned char a[32], c[32], actual[288], expected[288];
    for (unsigned j = 0; j < size; ++j) { a[j] = 7 * j; c[j] = 251 - 5 * j; }
    for (unsigned round = 0; round < 8; ++round) {
        memset(actual, 0xa5, sizeof actual);
        for (unsigned j = 0; j < results; ++j) {
            uint64_t idx = round == 0 ? j : round == 1 ? UINT64_MAX - j :
                           (round * UINT64_C(6364136223846793005)) ^ (j * 37u);
            memcpy(actual + 16 + j * mw, &idx, mw);
        }
        memcpy(expected, actual, sizeof expected);
        for (unsigned j = 0; j < results; ++j) {
            uint64_t idx = 0;
            memcpy(&idx, actual + 16 + j * mw, mw);
            idx %= lanes * 2;
            const unsigned char *src = idx < lanes || same ? a : c;
            memcpy(expected + 16 + j * width, src + idx % lanes * width, width);
        }
        uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)c, (uintptr_t)(actual + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

/* Extract one lane from a source and insert it in a different register
 * group of a second value. Variable indices also exercise the bounded path. */
static bool run_lanes(EmModule *em, unsigned width, unsigned size, bool fp, bool variable, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = size / width;
    const Ty *vec = vector_type(cx, fp, width, lanes);
    const Ty *elt = ty_builtin(cx, one_printf(cx->arena, "%s%u", fp ? "FPIEEE" : "Int", 8 * width));
    const Ty *index = ty_builtin(cx, "Int32");
    const char *name = one_printf(cx->arena, "lane_%u_%u_%u_%u", width, size, (unsigned)fp, (unsigned)variable);
    IrB b = buffer_function(em, name);
    IrValue **arg = b.block->params.items;
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[0], vec), IR_F_TRIVIAL);
    IrValue *y = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[1], vec), IR_F_TRIVIAL);
    unsigned get = lanes / 2 - 1, put = lanes - 1;
    IrValue *gi = variable ? irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[0], index), IR_F_TRIVIAL)
                           : irb_int(&b, index, get);
    IrValue *pi = variable ? irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[1], index), IR_F_TRIVIAL)
                           : irb_int(&b, index, put);
    const char *tag = one_printf(cx->arena, "Vec%ux%s%u", lanes, fp ? "FPIEEE" : "Int", width * 8);
    const char *read = one_printf(cx->arena, "extractelement_%s_Int32", tag);
    const char *write = one_printf(cx->arena, "insertelement_%s_%.*s_Int32", tag,
                                   (int)elt->as.builtin.len, elt->as.builtin.ptr);
    IrValue *lane = irb_builtin(&b, read, NULL, elt, (IrValue *[]){x, gi}, 2);
    IrValue *v = irb_builtin(&b, write, NULL, vec, (IrValue *[]){y, lane, pi}, 3);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[2], vec), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    bool insert = false;
    for (size_t k = 0; k < count; ++k)
        if ((code[k] & 0xffe0fc00u) == 0x4e001c00u) insert = true;
    if (insert != !variable) return false;
    ++*checks;
    for (unsigned round = 0; round < (variable ? lanes : 1); ++round) {
        alignas(16) unsigned char a[64], c[64], actual[96], expected[96];
        for (unsigned j = 0; j < size; ++j) { a[j] = 91 + j; c[j] = 41 - j; }
        if (variable) {
            uint32_t i = ~round, j = round + lanes;
            memcpy(a, &i, 4);
            memcpy(c, &j, 4);
            get = i & (lanes - 1);
            put = j & (lanes - 1);
        }
        memset(actual, 0xa5, sizeof actual);
        memcpy(expected, actual, sizeof actual);
        memcpy(expected + 16, c, size);
        memcpy(expected + 16 + put * width, a + get * width, width);
        uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)c, (uintptr_t)(actual + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

/* Check a dot product, a sum of squares and a broadcast coefficient against
 * separate scalar arithmetic. The output shares a buffer with the inputs. */
static bool run_integer_dot(EmModule *em, unsigned width, bool same, bool scaled, int *checks) {
    OneCx *cx = em->cx;
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *ty = ty_builtin(cx, one_printf(cx->arena, "Int%u", width * 8));
    const char *name = one_printf(cx->arena, "dot_%u_%u_%u", width, (unsigned)same, (unsigned)scaled);
    IrB b = buffer_function(em, name);
    IrValue **arg = b.block->params.items;
    IrValue *meta = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[2], word);
    IrValue *n = irb_load(&b, meta, IR_F_TRIVIAL);
    IrValue *seed = irb_load(&b, irb_index_addr(&b, meta, irb_int(&b, word, 1)), IR_F_TRIVIAL);
    if (ty != word)
        seed = irb_builtin(&b, one_printf(cx->arena, "trunc_Int64_Int%u", width * 8), NULL, ty, &seed, 1);
    IrValue *rhs = same ? arg[0] : arg[1];
    if (scaled) rhs = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, rhs, ty), IR_F_TRIVIAL);
    const char *op = one_printf(cx->arena, "rapid_fp_dot_Int%u", width * 8);
    IrValue *result = irb_builtin(&b, op, NULL, ty, (IrValue *[]){arg[0], rhs, n, seed}, 4);
    irb_store(&b, result, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, arg[2], ty), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t words;
    const uint32_t *code = emit_test(em, b.f, &words);
    if (!code) return false;
    bool reduce = false, packed = false;
    for (size_t k = 0; k < words; ++k) {
        reduce |= (code[k] & 0xff3fffffu) == 0x4e31b800u || code[k] == 0x5ef1b800u;
        packed |= (code[k] & 0xff20fc00u) == (scaled ? 0x4e208400u : 0x4e209400u);
    }
    if (!reduce || !packed) return false;
    ++*checks;
    uint64_t state = 23;
    for (unsigned len = 0; len <= 17 * 16 / width + 1; ++len) {
        alignas(16) unsigned char a[304], c[304];
        memset(a, 0x5a, sizeof a);
        memset(c, 0x8c, sizeof c);
        uint64_t actual[3] = {len, state, UINT64_MAX}, expected[3];
        memcpy(expected, actual, sizeof actual);
        uint64_t sum = state;
        unsigned off = (len % 2) * width;
        for (unsigned j = 0; j < len; ++j) {
            state = state * UINT64_C(6364136223846793005) + 1;
            uint64_t x = j % 3 ? state : UINT64_MAX;
            uint64_t y = same ? x : scaled ? UINT64_MAX - 2 : state >> 11;
            memcpy(a + off + j * width, &x, width);
            memcpy(c + off + j * width, &y, width);
            sum += x * y;
        }
        memcpy(expected, &sum, width);
        uint64_t argv[8] = {len ? (uintptr_t)(a + off) : 0, (uintptr_t)(c + off), (uintptr_t)actual};
        int ran = pm_cpu_call(code, words, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s length %u\n", name, len);
            return false;
        }
        ++*checks;
    }
    return true;
}

typedef enum { DOT_LANES, DOT_SUM, DOT_ZERO_SUM, DOT_LIVE, DOT_ZERO_LIVE } DotMode;

/* Both inputs end at an inaccessible page. Exercise zero trips, partial
 * groups, odd alignment, wrapping and independent lane accumulators. */
static bool run_guarded_dot(EmModule *em, unsigned width, unsigned size, bool same, DotMode mode,
                            unsigned char *end_a, unsigned char *end_b, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = size / width;
    const Ty *t = lanes == 1 ? ty_builtin(cx, one_printf(cx->arena, "Int%u", width * 8))
                             : vector_type(cx, false, width, lanes);
    bool compact = cx->options->optimize == ONE_LEVEL_SIZE;
    const char *name = one_printf(cx->arena, "guarded_dot_%u_%u_%u_%u_%u",
                                  width, size, (unsigned)same, mode, (unsigned)compact);
    IrSlotTy ptr = {.ty = ty_builtin(cx, "RawPointer"), .conv = IR_IN_TRIVIAL};
    IrSlotTy len = {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL};
    IrSlotTy params[] = {ptr, ptr, len, ptr, ptr};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = params, .param_count = 5});
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **p = b.block->params.items;
    IrValue *initial = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[3], t);
    bool zero = mode == DOT_ZERO_SUM || mode == DOT_ZERO_LIVE;
    IrValue *init = zero ? irb_builtin(&b, "zeroInitializer", NULL, t, NULL, 0) :
                           irb_load(&b, initial, IR_F_TRIVIAL);
    IrValue *args[] = {p[0], same ? p[0] : p[1], p[2], init};
    const char *dot = one_printf(cx->arena, "rapid_fp_dot_%.*s", (int)t->as.builtin.len, t->as.builtin.ptr);
    IrValue *v = irb_builtin(&b, dot, NULL, t, args, 4);
    if (mode == DOT_LANES) {
        irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[4], t), IR_F_TRIVIAL);
    } else {
        const Ty *elt = ty_builtin(cx, one_printf(cx->arena, "Int%u", width * 8));
        const char *get = one_printf(cx->arena, "extractelement_Vec%uxInt%u_Int32", lanes, width * 8);
        const char *add = one_printf(cx->arena, "add_Int%u", width * 8);
        IrValue *sum = NULL;
        for (unsigned j = lanes; j; --j) {
            IrValue *idx = irb_int(&b, ty_builtin(cx, "Int32"), j - 1);
            IrValue *x = irb_builtin(&b, get, NULL, elt, (IrValue *[]){v, idx}, 2);
            sum = sum ? irb_builtin(&b, add, NULL, elt, (IrValue *[]){x, sum}, 2) : x;
        }
        if (mode == DOT_LIVE) irb_store(&b, v, initial, IR_F_TRIVIAL);
        if (mode == DOT_ZERO_LIVE) irb_store(&b, init, initial, IR_F_TRIVIAL);
        irb_store(&b, sum, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[4], elt), IR_F_TRIVIAL);
    }
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned mla = 0, reduce = 0, groups = lanes == 1 ? 1 : size / 16;
    unsigned unroll = compact || groups >= 8 ? groups : 8;
    unsigned batch = lanes == 1 ? 16 * unroll / width : unroll / groups;
    bool pair = !compact && same && groups < 8;
    unsigned decrements = 0, full = 0;
    bool memory = false;
    for (size_t k = 0; k < count; ++k) {
        if (code[k] == (0xf100016bu | (batch * 2 << 10))) ++full;
        if (code[k] == (0xf100016bu | (batch << 10))) ++decrements; /* subs x11, x11, batch */
        if ((code[k] & 0xff20fc00u) == 0x4e209400u) { ++mla; memory = false; }
        /* No loads or stores between the final multiply-add and reduction. */
        if (mla && !reduce && (code[k] & 0x0a000000u) == 0x08000000u) memory = true;
        if ((code[k] & 0xff3ffc00u) == 0x4e31b800u) ++reduce;
    }
    /* Only an independently observed large zero seed needs a fill loop. */
    unsigned fill = mode == DOT_ZERO_LIVE && size == 256;
    if (decrements != 2 + fill + pair || full != pair ||
        mla != (pair ? 3 : 1) * unroll + (unroll > groups ? groups : 0) ||
        reduce != (lanes == 1 || mode != DOT_LANES) ||
        (memory && (mode == DOT_SUM || mode == DOT_ZERO_SUM))) {
        fprintf(stderr, "FAIL %s product %u reduce %u memory %d decrements %u\n",
                name, mla, reduce, memory, decrements);
        return false;
    }
    ++*checks;

    /* Include multiple full batches, then half and single groups, with
     * the input ending exactly at the guard for every remainder. */
    for (unsigned n = 0; n <= (pair ? 768 : 320) / size + 3; ++n) {
        alignas(16) unsigned char init_bytes[256], actual[288], expected[288];
        unsigned char *a = end_a - n * size, *c = same ? a : end_b - n * size;
        memset(actual, 0xa5, sizeof actual);
        memcpy(expected, actual, sizeof actual);
        unsigned char expected_init[256];
        for (unsigned k = 0; k < size; ++k) init_bytes[k] = 253 - k * 89;
        memcpy(expected_init, init_bytes, size);
        if (mode == DOT_ZERO_LIVE) memset(expected_init, 0, size);
        uint64_t total = 0;
        for (unsigned j = 0; j < lanes; ++j) {
            uint64_t sum = 0;
            if (!zero) memcpy(&sum, init_bytes + j * width, width);
            for (unsigned k = 0; k < n; ++k) {
                uint64_t x = 0, y = 0;
                memcpy(&x, a + k * size + j * width, width);
                memcpy(&y, c + k * size + j * width, width);
                sum += x * y;
            }
            if (mode == DOT_LANES) memcpy(expected + 16 + j * width, &sum, width);
            if (mode == DOT_LIVE) memcpy(expected_init + j * width, &sum, width);
            total += sum;
        }
        if (mode != DOT_LANES) memcpy(expected + 16, &total, width);
        uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)c, n, (uintptr_t)init_bytes, (uintptr_t)(actual + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual) || memcmp(init_bytes, expected_init, size)) {
            fprintf(stderr, "FAIL %s length %u\n", name, n);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool check_integer_dots(EmModule *em, int *checks) {
    long page = sysconf(_SC_PAGESIZE);
    if (page < 1024) return false;
    unsigned char *mem = mmap(NULL, page * 4, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) return false;
    unsigned char *a = mem + page, *b = mem + 3 * page;
    bool ok = !mprotect(a, page, PROT_NONE) && !mprotect(b, page, PROT_NONE);
    for (int j = 1; j <= 1024; ++j) { a[-j] = j * 47 + 13; b[-j] = j * 191 - 1; }
    const OneOptions *saved = em->cx->options;
    OneOptions options = *saved;
    em->cx->options = &options;
    for (unsigned opt = 0; ok && opt < 2; ++opt) {
        options.optimize = opt ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED;
        for (unsigned width = 1; ok && width <= 4; width *= 2) {
            unsigned sizes[] = {width, 16, 32, 64, 128, 256};
            for (unsigned k = 0; ok && k < 6 && sizes[k] <= 64 * width; ++k)
                for (unsigned m = 0; ok && m <= (k ? DOT_ZERO_LIVE : DOT_LANES); ++m)
                    ok = run_guarded_dot(em, width, sizes[k], false, m, a, b, checks) &&
                         run_guarded_dot(em, width, sizes[k], true, m, a, b, checks);
        }
    }
    em->cx->options = saved;
    munmap(mem, page * 4);
    return ok;
}

static bool run_lane_sum(EmModule *em, unsigned width, unsigned size, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = size / width;
    const Ty *vec = vector_type(cx, false, width, lanes);
    const Ty *elt = ty_builtin(cx, one_printf(cx->arena, "Int%u", width * 8));
    const char *name = one_printf(cx->arena, "lane_sum_%u_%u_%u", width, size, mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[0], vec), IR_F_TRIVIAL);
    const char *get = one_printf(cx->arena, "extractelement_Vec%uxInt%u_Int32", lanes, width * 8);
    const char *add = one_printf(cx->arena, "add_Int%u", width * 8);
    IrValue *sum = NULL, *first = NULL;
    for (unsigned j = 0; j < lanes; ++j) {
        unsigned at = mode == 1 && j == lanes - 1 ? lanes - 1 : lanes - 1 - j;
        IrValue *index = irb_int(&b, ty_builtin(cx, "Int32"), at);
        IrValue *v = irb_builtin(&b, get, NULL, elt, (IrValue *[]){x, index}, 2);
        if (!sum) sum = first = v;
        else sum = irb_builtin(&b, add, NULL, elt, (IrValue *[]){v, sum}, 2);
    }
    if (mode == 2) irb_store(&b, first, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], elt), IR_F_TRIVIAL);
    irb_store(&b, sum, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], elt), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned reductions = 0;
    for (size_t k = 0; k < count; ++k)
        if ((code[k] & 0xbf3fffffu) == 0x0e31b800u || code[k] == 0x5ef1b800u ||
            code[k] == 0x0ea0bc00u) ++reductions;
    if (reductions != (mode == 0)) {
        fprintf(stderr, "FAIL %s emitted %u reductions\n", name, reductions);
        return false;
    }
    ++*checks;
    for (unsigned round = 0; round < 8; ++round) {
        alignas(16) unsigned char a[64];
        for (unsigned j = 0; j < size; ++j) a[j] = round ? 21 * round + j * 49 : 255;
        uint64_t ref = 0, head = 0;
        for (unsigned j = 0; j < lanes; ++j) {
            uint64_t x = 0;
            unsigned k = mode == 1 && !j ? lanes - 1 : j;
            memcpy(&x, a + k * width, width);
            ref += x;
            if (j == lanes - 1) head = x;
        }
        uint64_t actual[4] = {3, 5, 7, 11}, expected[4] = {3, 5, 7, 11};
        if (mode == 2) memcpy(expected + 1, &head, width);
        memcpy(expected + 2, &ref, width);
        uint64_t args[8] = {(uintptr_t)a, (uintptr_t)(actual + 1), (uintptr_t)(actual + 2)};
        int ran = pm_cpu_call(code, count, args);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool scalar_relation(unsigned pred, uint64_t x, uint64_t y, unsigned bits) {
    uint64_t signed_x = x ^ (UINT64_C(1) << (bits - 1));
    uint64_t signed_y = y ^ (UINT64_C(1) << (bits - 1));
    switch (pred) {
    case 0: return x == y;
    case 1: return x != y;
    case 2: return signed_x < signed_y;
    case 3: return signed_x <= signed_y;
    case 4: return signed_x > signed_y;
    case 5: return signed_x >= signed_y;
    case 6: return x < y;
    case 7: return x <= y;
    case 8: return x > y;
    default: return x >= y;
    }
}

static bool run_compare_chain(EmModule *em, unsigned bits, unsigned pred, unsigned mode, int *checks) {
    static const char *const rel[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    OneCx *cx = em->cx;
    const char *name = one_printf(cx->arena, "chain_%u_%s_%u", bits, rel[pred], mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    const Ty *t = ty_builtin(cx, one_printf(cx->arena, "Int%u", bits));
    const Ty *bit = ty_builtin(cx, "Int1"), *wide = ty_builtin(cx, "Int64");
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[0], t), IR_F_TRIVIAL);
    IrValue *y = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], t), IR_F_TRIVIAL);
    IrValue *out = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], wide);
    bool any = mode & 1, flip = mode & 2, shared = mode == 4;
    unsigned imm = mode == 5 ? 32 : 31;
    IrValue *first = irb_builtin(&b, one_printf(cx->arena, "cmp_sge_Int%u", bits), NULL, bit,
                                 (IrValue *[]){x, irb_int(&b, t, 2)}, 2);
    const char *op = one_printf(cx->arena, "cmp_%s_Int%u", rel[pred], bits);
    IrValue *other = irb_builtin(&b, op, NULL, bit, (IrValue *[]){x, y}, 2);
    IrValue *both = irb_builtin(&b, any ? "or_Int1" : "and_Int1", NULL, bit,
                                (IrValue *[]){other, first}, 2);
    IrValue *lit = irb_int(&b, t, imm);
    IrValue *last = irb_builtin(&b, op, NULL, bit,
                                (IrValue *[]){flip ? lit : y, flip ? y : lit}, 2);
    IrValue *result = irb_builtin(&b, any ? "and_Int1" : "or_Int1", NULL, bit,
                                  (IrValue *[]){both, last}, 2);
    if (shared) result = irb_builtin(&b, "xor_Int1", NULL, bit, (IrValue *[]){result, first}, 2);
    if (mode < 2) {
        IrBlock *yes = irb_block(&b), *no = irb_block(&b);
        irb_cond_br(&b, result, yes, no);
        irb_at(&b, yes);
        irb_store(&b, irb_int(&b, wide, 1), out, IR_F_TRIVIAL);
        irb_return(&b, NULL);
        irb_at(&b, no);
        irb_store(&b, irb_int(&b, wide, 0), out, IR_F_TRIVIAL);
    } else {
        IrValue *v = irb_builtin(&b, "zext_Int1_Int64", NULL, wide, &result, 1);
        irb_store(&b, v, out, IR_F_TRIVIAL);
    }
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned chain = 0;
    for (size_t k = 0; k < count; ++k)
        chain += (code[k] & 0xffe00410u) == (bits == 64 ? 0xfa400000u : 0x7a400000u);
    if (chain != (mode < 4 ? 2u : shared ? 0u : 1u)) {
        fprintf(stderr, "FAIL %s expected chain, got %u\n", name, chain);
        return false;
    }
    ++*checks;
    uint64_t sign = UINT64_C(1) << (bits - 1);
    uint64_t samples[] = {0, 1, 2, 30, 31, 32, sign - 1, sign, sign + 1, (sign - 1) | sign};
    for (unsigned a = 0; a < 10; ++a) for (unsigned c = 0; c < 10; ++c) {
        uint64_t l = samples[a], r = samples[c], got = 7;
        bool initial = scalar_relation(5, l, 2, bits);
        bool mid = scalar_relation(pred, l, r, bits);
        bool tail = scalar_relation(pred, flip ? imm : r, flip ? r : imm, bits);
        bool want = any ? (initial || mid) && tail : (initial && mid) || tail;
        if (shared) want ^= initial;
        uint64_t args[8] = {(uintptr_t)&l, (uintptr_t)&r, (uintptr_t)&got};
        int ran = pm_cpu_call(code, count, args);
        if (ran < 0) return true;
        if (!ran || got != want) {
            fprintf(stderr, "FAIL %s operands %u %u\n", name, a, c);
            return false;
        }
        ++*checks;
    }
    return true;
}

/* Exercise bit extraction across both sides of the word boundary, then
 * widen to expose any unwanted upper bits in the result register. */
/* Store a tested bit at a fixed or variable lane of a local vector.
 * A second use of the extended bit must keep its ordinary value. */
static bool run_bit_store(EmModule *em, unsigned width, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    bool dynamic = mode & 1, sign = mode & 2, invert = mode & 4, shared = mode & 8;
    unsigned lanes = 16 / width, by = mode & 2 ? 63 : 5;
    const Ty *vec = vector_type(cx, false, width, lanes);
    const Ty *wide = ty_builtin(cx, "Int64"), *word = ty_builtin(cx, "Word");
    const Ty *elt = ty_builtin(cx, one_printf(cx->arena, "Int%u", width * 8));
    const char *name = one_printf(cx->arena, "bit_store_%u_%u", width, mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    IrValue *out = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], vec);
    IrValue *slot = irb_alloc_stack(&b, vec, NULL);
    irb_store(&b, irb_load(&b, out, IR_F_TRIVIAL), slot, IR_F_TRIVIAL);
    IrValue *ptr = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &slot, 1, NULL, NULL, 0)->results[0];
    IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, elt);
    IrBlock *body = irb_block(&b);
    irb_br(&b, body, NULL, 0);
    irb_at(&b, body);
    IrValue *index = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], wide);
    IrValue *lane = dynamic ? irb_load(&b, index, IR_F_TRIVIAL) : NULL;
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[0], wide), IR_F_TRIVIAL);
    IrValue *shift = irb_builtin(&b, "lshr_Int64", NULL, wide, (IrValue *[]){x, irb_int(&b, wide, by)}, 2);
    IrValue *bit = irb_builtin(&b, "and_Int64", NULL, wide, (IrValue *[]){shift, irb_int(&b, wide, 1)}, 2);
    IrValue *cmp = irb_builtin(&b, invert ? "cmp_eq_Int64" : "cmp_ne_Int64", NULL, ty_builtin(cx, "Int1"),
                               (IrValue *[]){bit, irb_int(&b, wide, 0)}, 2);
    const char *ext = one_printf(cx->arena, "%sext_Int1_Int%u", sign ? "s" : "z", width * 8);
    IrValue *v = irb_builtin(&b, ext, NULL, elt, &cmp, 1);
    IrValue *offset = dynamic ? irb_builtin(&b, "truncOrBitCast_Int64_Word", NULL, word, &lane, 1) :
                                irb_int(&b, word, lanes - 1);
    irb_store(&b, v, irb_index_addr(&b, base, offset), IR_F_TRIVIAL);
    if (shared) irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], elt), IR_F_TRIVIAL);
    irb_store(&b, irb_load(&b, slot, IR_F_TRIVIAL), out, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, slot);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    uint32_t size = (uint32_t)__builtin_ctz(width) << 30;
    uint32_t form = size | (dynamic ? 0x38206809u | (width > 1 ? 0x1000u : 0) : 0x390003e9u);
    bool direct = false;
    for (size_t k = 0; k < count; ++k)
        direct |= (code[k] & (dynamic ? 0xffe0fc1fu : 0xffc003ffu)) == form;
    if (direct == shared) {
        fprintf(stderr, "FAIL %s direct store %d\n", name, direct);
        return false;
    }
    ++*checks;
    for (unsigned j = 0; j < lanes * 2; ++j) {
        uint64_t input = (uint64_t)(j / lanes) << by, pos = dynamic ? j % lanes : lanes - 1;
        uint64_t value = ((input >> by) ^ invert) ? (sign ? UINT64_MAX : 1) : 0;
        alignas(16) unsigned char actual[48], expected[48];
        memset(actual, 0xa6, sizeof actual);
        memcpy(actual, &pos, 8);
        memcpy(expected, actual, sizeof actual);
        if (shared) memcpy(expected, &value, width);
        memcpy(expected + 16 + width * pos, &value, width);
        uint64_t argv[8] = {(uintptr_t)&input, (uintptr_t)actual, (uintptr_t)(actual + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s position %u\n", name, j);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool run_bit_test(EmModule *em, unsigned bits, unsigned by, unsigned out, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    const char *name = one_printf(cx->arena, "bit_%u_%u_%u_%u", bits, by, out, mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    const Ty *src = ty_builtin(cx, one_printf(cx->arena, "Int%u", bits));
    const Ty *dst = ty_builtin(cx, one_printf(cx->arena, "Int%u", out));
    const Ty *wide = ty_builtin(cx, "Int64");
    bool sign = mode & 1, eq = mode & 2, shared = mode & 8;
    unsigned target = (mode >> 2) & 1, mask = mode & 16 ? 3 : 1;
    IrValue *input = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[0], src), IR_F_TRIVIAL);
    IrValue *shift = irb_builtin(&b, one_printf(cx->arena, "lshr_Int%u", bits), NULL, src,
                                 (IrValue *[]){input, irb_int(&b, src, by)}, 2);
    IrValue *masked = irb_builtin(&b, one_printf(cx->arena, "and_Int%u", bits), NULL, src,
                                  (IrValue *[]){irb_int(&b, src, mask), shift}, 2);
    const char *cmp = one_printf(cx->arena, "cmp_%s_Int%u", eq ? "eq" : "ne", bits);
    IrValue *test = irb_builtin(&b, cmp, NULL, ty_builtin(cx, "Int1"),
                                (IrValue *[]){irb_int(&b, src, target), masked}, 2);
    const char *ext = one_printf(cx->arena, "%sext_Int1_Int%u", sign ? "s" : "z", out);
    IrValue *v = irb_builtin(&b, ext, NULL, dst, &test, 1);
    if (out < 64)
        v = irb_builtin(&b, one_printf(cx->arena, "zext_Int%u_Int64", out), NULL, wide, &v, 1);
    if (shared) irb_store(&b, masked, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], src), IR_F_TRIVIAL);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], wide), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    bool inverse = eq == !target;
    uint32_t form = (by >= 32 || out == 64 ? 0x80400000u : 0u) | (by << 16) | (by << 10) |
                    (sign && !inverse ? 0x13000000u : 0x53000000u);
    bool found = false;
    for (size_t k = 0; k + 1 < count; ++k) {
        if ((code[k] & 0xfffffc00u) != form) continue;
        if (!inverse || (code[k+1] & 0x7ffffc00u) == (sign ? 0x51000400u : 0x52000000u)) found = true;
    }
    if (found != (mode < 8)) {
        fprintf(stderr, "FAIL %s extraction form\n", name);
        return false;
    }
    ++*checks;
    for (unsigned round = 0; round < 8; ++round) {
        uint64_t input_bits = (UINT64_C(0x975e32ac0901d83a) * round) ^ ((uint64_t)round << by);
        if (bits == 32) input_bits &= UINT32_MAX;
        uint64_t actual[4] = {3, 0, 7, 11}, expected[4] = {3, 0, 7, 11};
        uint64_t value = (input_bits >> by) & mask;
        if (shared) expected[1] = value;
        expected[2] = ((value == target) == eq) ? (sign ? UINT64_MAX >> (64 - out) : 1) : 0;
        uint64_t args[8] = {(uintptr_t)&input_bits, (uintptr_t)(actual + 1), (uintptr_t)(actual + 2)};
        int ran = pm_cpu_call(code, count, args);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool run_rotated_logic(EmModule *em, unsigned bits, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    const char *name = one_printf(cx->arena, "rotated_logic_%u_%u", bits, mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    const Ty *src = ty_builtin(cx, one_printf(cx->arena, "Int%u", bits));
    bool reverse = mode & 1, shared = mode == 6, literal = mode == 7;
    unsigned opc = (mode / 2) % 3, by = reverse ? bits - 1 : mode ? bits / 2 : 3;
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[0], src), IR_F_TRIVIAL);
    IrValue *y = mode == 8 ? x : literal ? irb_int(&b, src, 255) :
                 irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], src), IR_F_TRIVIAL);
    const char *shl = one_printf(cx->arena, "shl_Int%u", bits);
    const char *shr = one_printf(cx->arena, "lshr_Int%u", bits);
    const char *merge = one_printf(cx->arena, "%s_Int%u", opc ? "or" : "add", bits);
    const char *op = one_printf(cx->arena, "%s_Int%u", !opc ? "and" : opc == 1 ? "or" : "xor", bits);
    IrValue *a = irb_builtin(&b, reverse ? shr : shl, NULL, src,
                             (IrValue *[]){x, irb_int(&b, src, reverse ? by : bits - by)}, 2);
    IrValue *c = irb_builtin(&b, reverse ? shl : shr, NULL, src,
                             (IrValue *[]){x, irb_int(&b, src, reverse ? bits - by : by)}, 2);
    IrValue *rot = irb_builtin(&b, merge, NULL, src, (IrValue *[]){a, c}, 2);
    IrValue *v = irb_builtin(&b, op, NULL, src, (IrValue *[]){reverse ? rot : y, reverse ? y : rot}, 2);
    if (shared) irb_store(&b, rot, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], src), IR_F_TRIVIAL);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], src), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    uint32_t pattern = (bits == 64 ? 0x8ac00000u : 0x0ac00000u) | (opc << 29) | (by << 10);
    unsigned fused = 0;
    for (size_t k = 0; k < count; ++k) fused += (code[k] & 0xffe0fc00u) == pattern;
    if (fused != (unsigned)(!shared && !literal)) {
        fprintf(stderr, "FAIL %s combined words %u\n", name, fused);
        return false;
    }
    ++*checks;
    uint64_t mask = UINT64_MAX >> (64 - bits);
    for (unsigned round = 0; round < 24; ++round) {
        uint64_t xval = UINT64_C(0x756b93acfe812643) * round;
        uint64_t yval = UINT64_C(0xc74bdc61359aa83f) * (round + 3);
        uint64_t actual[4] = {3, yval, 7, 11}, expected[4] = {3, yval, 7, 11};
        uint64_t r = ((xval & mask) >> by) | (xval << (bits - by));
        uint64_t other = mode == 8 ? xval : literal ? 255 : yval;
        uint64_t result = !opc ? r & other : opc == 1 ? r | other : r ^ other;
        if (shared) memcpy(expected + 1, &r, bits / 8);
        memcpy(expected + 2, &result, bits / 8);
        uint64_t args[8] = {(uintptr_t)&xval, (uintptr_t)(actual + 1), (uintptr_t)(actual + 2)};
        int ran = pm_cpu_call(code, count, args);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool run_rotation(EmModule *em, unsigned bits, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    const char *name = one_printf(cx->arena, "rotate_%u_%u", bits, mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    const Ty *src = ty_builtin(cx, one_printf(cx->arena, "Int%u", bits));
    bool left = mode & 1, shared = mode == 7, different = mode == 8;
    unsigned op = mode / 2 % 3, by = left ? 1 : bits - 7, other = bits - by + (mode == 6);
    IrValue *x = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[0], src), IR_F_TRIVIAL);
    IrValue *y = different ? irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], src), IR_F_TRIVIAL) : x;
    const char *f = one_printf(cx->arena, "%s_Int%u", left ? "shl" : "lshr", bits);
    const char *s = one_printf(cx->arena, "%s_Int%u", left ? "lshr" : "shl", bits);
    const char *merge = one_printf(cx->arena, "%s_Int%u", op == 0 ? "or" : op == 1 ? "xor" : "add", bits);
    IrValue *first = irb_builtin(&b, f, NULL, src, (IrValue *[]){x, irb_int(&b, src, by)}, 2);
    IrValue *second = irb_builtin(&b, s, NULL, src, (IrValue *[]){y, irb_int(&b, src, other)}, 2);
    IrValue *v = irb_builtin(&b, merge, NULL, src, (IrValue *[]){second, first}, 2);
    if (shared) irb_store(&b, first, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[1], src), IR_F_TRIVIAL);
    irb_store(&b, v, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], src), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    bool found = false;
    for (size_t k = 0; k < count; ++k)
        if ((code[k] & 0xffe0fc00u) == ((bits == 64 ? 0x93c00000u : 0x13800000u) |
                                       ((left ? other : by) << 10)) &&
            ((code[k] >> 5) & 31) == ((code[k] >> 16) & 31)) found = true;
    if (found != (mode < 6)) {
        fprintf(stderr, "FAIL %s rotation form\n", name);
        return false;
    }
    ++*checks;
    for (unsigned round = 0; round < 10; ++round) {
        uint64_t input = UINT64_C(0xfedcba9801234567) * round, tail = ~input;
        uint64_t actual[4] = {3, tail, 7, 11}, expected[4] = {3, tail, 7, 11};
        uint64_t a = input & (UINT64_MAX >> (64 - bits)), c = different ? tail : a;
        uint64_t head = left ? a << by : a >> by, rest = left ? c >> other : c << other;
        uint64_t result = op == 0 ? head | rest : op == 1 ? head ^ rest : head + rest;
        if (shared) memcpy(expected + 1, &head, bits / 8);
        memcpy(expected + 2, &result, bits / 8);
        uint64_t args[8] = {(uintptr_t)&input, (uintptr_t)(actual + 1), (uintptr_t)(actual + 2)};
        int ran = pm_cpu_call(code, count, args);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

/* The two linear streams end exactly at inaccessible pages. Move the
 * first invalid position through every group and tail, including a
 * negative subscript and an index exactly past the table. */
static bool run_indexed_dot(EmModule *em, unsigned width, bool first, unsigned char *end,
                            long page, int *checks) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer"), *word = ty_builtin(cx, "Int64");
    const Ty *lane = ty_builtin(cx, width == 8 ? "FPIEEE64" : "FPIEEE32");
    const Ty *triple = ty_tuple(cx, (TyElem[]){{.type = word}, {.type = word}, {.type = lane}}, 3);
    const Ty *pair = ty_tuple(cx, (TyElem[]){{.type = word}, {.type = lane}}, 2);
    IrSlotTy ptr = {.ty = raw, .conv = IR_IN_TRIVIAL}, len = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy args[] = {ptr, ptr, ptr, len, len, ptr, ptr};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = args, .param_count = 7});
    const char *name = one_printf(cx->arena, "idx_%u_%u", width, (unsigned)first);
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **p = b.block->params.items;
    IrValue *init = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[5], lane), IR_F_TRIVIAL);
    IrValue *state = irb_tuple(&b, triple, (IrValue *[]){p[3], p[4], init}, 3);
    const char *bi = one_printf(cx->arena, "rapid_fp_dot_indexed_%c_FPIEEE%u", first ? 'l' : 'r', width * 8);
    IrValue *out = irb_builtin(&b, bi, NULL, pair, (IrValue *[]){p[0], p[1], p[2], state}, 4);
    irb_store(&b, irb_elem(&b, out, 0), irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[6], word), IR_F_TRIVIAL);
    IrValue *s = irb_index_addr(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[6], word), irb_int(&b, word, 1));
    IrValue *dest = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &s, 1, NULL, NULL, 0)->results[0];
    irb_store(&b, irb_elem(&b, out, 1), irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, dest, lane), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned mul = 0, add = 0;
    for (size_t k = 0; k < count; ++k) {
        uint32_t op = code[k] & 0xffa0fc00u;
        if (op == 0x1e200800u) {
            unsigned index = mul++ % 4;
            if (((code[k] >> 5) & 31) != (first ? 1 : 16) + index ||
                ((code[k] >> 16) & 31) != (first ? 16 : 1) + index) return false;
        }
        if (op == 0x1e202800u) ++add;
    }
    if (mul != 5 || add != 5) return false;
    ++*checks;
    unsigned char *table = end + 3 * page;
    uint64_t length = page / width;
    for (unsigned k = 0; k < length; ++k) {
        uint64_t x = as_bits(((int)(k % 15) - 7) * -0.33291, width);
        memcpy(table + width * k, &x, width);
    }
    for (unsigned n = 0; n <= 23; ++n) {
        unsigned char *a = end - n * width;
        uint64_t *indices = (uint64_t *)(void *)(end + 2 * page) - n;
        for (unsigned stop = 0; stop <= n; ++stop) {
            uint64_t seed = as_bits(n & 1 ? -0.0 : 1.375, width), sum = seed;
            for (unsigned k = 0; k < n; ++k) {
                uint64_t x = as_bits(((int)(k % 7) - 4) * 43.197, width), y = 0;
                memcpy(a + k * width, &x, width);
                indices[k] = k == stop ? (n & 1 ? UINT64_MAX : length) : (k * 113 + n) % length;
                if (k >= stop) continue;
                memcpy(&y, table + indices[k] * width, width);
                uint64_t product = reference(FMUL, width, width, first ? y : x, first ? x : y);
                sum = reference(FADD, width, width, sum, product);
            }
            uint64_t actual[4] = {3, UINT64_MAX, 0, 7};
            uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)indices, (uintptr_t)table, n, length,
                                (uintptr_t)&seed, (uintptr_t)(actual + 1)};
            int ran = pm_cpu_call(code, count, argv);
            if (ran < 0) return true;
            if (!ran || actual[0] != 3 || actual[1] != n - stop || actual[2] != sum || actual[3] != 7) {
                fprintf(stderr, "FAIL %s n%u stop%u\n", name, n, stop);
                return false;
            }
            ++*checks;
        }
    }
    return true;
}

/* Exercise both loop entries, every remainder, a second trip through the
 * main group and zero rows. The last input elements precede guard pages.
 * A product near one followed by cancellation distinguishes contraction. */
static bool run_ordered_dot(EmModule *em, unsigned width, bool matrix, unsigned char *end,
                            long page, int *checks) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer"), *word = ty_builtin(cx, "Int64");
    const Ty *fp = ty_builtin(cx, width == 8 ? "FPIEEE64" : "FPIEEE32");
    IrSlotTy ptr = {.ty = raw, .conv = IR_IN_TRIVIAL}, len = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy args[] = {ptr, ptr, ptr, len, len, ptr};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = args, .param_count = 6});
    bool compact = cx->options->optimize == ONE_LEVEL_SIZE;
    const char *name = one_printf(cx->arena, "ordered_%u_%u_%u", width, (unsigned)matrix, (unsigned)compact);
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **p = b.block->params.items;
    const char *bi = one_printf(cx->arena, "rapid_fp_%s_FPIEEE%u", matrix ? "matvec" : "dot", width * 8);
    if (matrix) {
        irb_builtin(&b, bi, NULL, NULL, p, 5);
    } else {
        IrValue *seed = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[5], fp), IR_F_TRIVIAL);
        IrValue *dot = irb_builtin(&b, bi, NULL, fp, (IrValue *[]){p[0], p[1], p[4], seed}, 4);
        irb_store(&b, dot, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], fp), IR_F_TRIVIAL);
    }
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned mul = 0, add = 0;
    for (size_t k = 0; k < count; ++k) {
        uint32_t op = code[k] & 0xffa0fc00u;
        if (op == 0x1e200800u) ++mul;
        if (op == 0x1e202800u) {
            if ((code[k] & 0x3ffu) != 0) return false;
            ++add;
        }
    }
    if (mul != (compact ? 1 : 15) || mul != add) return false;
    ++*checks;
    for (unsigned mode = 0; mode < 5; ++mode) {
        for (unsigned n = 0; n <= 35; ++n) {
            unsigned rows = matrix ? (mode + n) % 4 : 1;
            unsigned char *a = end - n * rows * width, *v = end + 2 * page - n * width;
            unsigned char expected[40], out[40];
            memset(out, 0xa5, sizeof out);
            memcpy(expected, out, sizeof out);
            uint64_t seed = as_bits(mode == 1 ? -1.0 : mode == 2 ? -0.0 : 0.875, width);
            for (unsigned r = 0; r < rows; ++r) {
                uint64_t sum = matrix ? 0 : seed;
                for (unsigned k = 0; k < n; ++k) {
                    uint64_t x = as_bits((int)((13 * r + k) % 19) - 8.75, width);
                    uint64_t y = as_bits(((int)(k % 7) - 2) / 3.07, width);
                    if (mode == 1) {
                        double delta = width == 4 ? 0x1p-13 : 0x1p-28;
                        x = as_bits(k + 1 == n ? 1 + delta : k == 0 && matrix ? -1 : 0, width);
                        y = as_bits(k + 1 == n ? 1 - delta : 1, width);
                    } else if (mode == 2) {
                        x = as_bits(-0.0, width);
                        y = as_bits(1.0, width);
                    } else if (mode == 3 && k + 1 == n) {
                        x = as_bits(NAN, width) | 13;
                    } else if (mode == 4 && k % 3 != 1) {
                        x = as_bits(k % 3 ? -0x1p90 : 0x1p90, width);
                        y = as_bits(1.0, width);
                    }
                    memcpy(a + (r * n + k) * width, &x, width);
                    memcpy(v + k * width, &y, width);
                    uint64_t product = reference(FMUL, width, width, x, y);
                    sum = reference(FADD, width, width, sum, product);
                }
                memcpy(expected + 8 + r * width, &sum, width);
            }
            uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)v, (uintptr_t)(out + 8), rows, n,
                                (uintptr_t)&seed};
            int ran = pm_cpu_call(code, count, argv);
            if (ran < 0) return true;
            if (!ran || memcmp(expected, out, sizeof out)) {
                fprintf(stderr, "FAIL %s rows%u n%u mode%u\n", name, rows, n, mode);
                return false;
            }
            ++*checks;
        }
    }
    return true;
}

/* Shift a window over repeated, nonmonotone indices. Put the last
 * coefficient, index and table entry immediately before guard pages.
 * Check the whole output including the gaps between successive rows. */
static bool run_window_products(EmModule *em, unsigned width, bool first, unsigned char *end,
                                long page, int *checks) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer"), *word = ty_builtin(cx, "Int64");
    const Ty *lane = ty_builtin(cx, width == 8 ? "FPIEEE64" : "FPIEEE32");
    const Ty *shape = ty_tuple(cx, (TyElem[]){{.type = word}, {.type = word}, {.type = word},
                                              {.type = lane}}, 4);
    IrSlotTy ptr = {.ty = raw, .conv = IR_IN_TRIVIAL}, len = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy args[] = {ptr, ptr, ptr, ptr, len, len, len, ptr};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = args, .param_count = 8});
    const char *name = one_printf(cx->arena, "windows_%u_%u", width, (unsigned)first);
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **p = b.block->params.items;
    IrValue *seed = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[7], lane), IR_F_TRIVIAL);
    IrValue *state = irb_tuple(&b, shape, (IrValue *[]){p[4], p[5], p[6], seed}, 4);
    const char *bi = one_printf(cx->arena, "rapid_fp_matvec_windows_%c_FPIEEE%u", first ? 'l' : 'r', width * 8);
    irb_builtin(&b, bi, NULL, NULL, (IrValue *[]){p[0], p[1], p[2], p[3], state}, 5);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned mul = 0, add = 0, shift = 0;
    for (size_t k = 0; k < count; ++k) {
        uint32_t op = code[k] & 0xffa0fc00u;
        if (op == 0x6e20dc00u || op == 0x1e200800u) {
            if (((code[k] >> (first ? 16 : 5)) & 31) != 6) return false;
            ++mul;
        }
        if (op == 0x4e20d400u || op == 0x1e202800u) ++add;
        if ((code[k] & 0xffe08400u) == 0x6e000000u) ++shift;
    }
    if (!shift || mul != shift + 1 || mul != add) return false;
    ++*checks;
    for (unsigned mode = 0; mode < 6; ++mode) {
        for (unsigned rows = 0; rows <= 39; ++rows) {
            unsigned n = (rows * 7 + mode * 13) % 24;
            unsigned len = n && rows ? n + rows - 1 : 0;
            unsigned stride = (mode % 3 * 2 + 1) * width;
            unsigned char *a = end - width * n, *table = end + 4 * page - 89 * width;
            uint64_t *indices = (uint64_t *)(void *)(end + 2 * page) - len;
            unsigned char expected[1600], actual[1600];
            memset(expected, 0xa5, sizeof expected);
            memcpy(actual, expected, sizeof actual);
            uint64_t init = as_bits(mode == 1 ? -1.0 : mode == 2 ? -0.0 : 1.375, width);
            double delta = width == 4 ? 0x1p-13 : 0x1p-28;
            for (unsigned k = 0; k < n; ++k) {
                uint64_t x = as_bits(((int)(k % 7) - 4) * 43.197, width);
                if (mode == 1) x = as_bits(k + 1 == n ? 1 + delta : 0, width);
                if (mode == 2) x = as_bits(-0.0, width);
                if (mode == 3 && k + 1 == n) x = as_bits(NAN, width) | 27;
                if (mode == 4 && k % 3 != 1) x = as_bits(k % 3 ? -0x1p90 : 0x1p90, width);
                memcpy(a + width * k, &x, width);
            }
            for (unsigned k = 0; k < 89; ++k) {
                uint64_t y = as_bits(((int)(k % 17) - 7) / -4.29, width);
                if (mode == 1) y = as_bits(1 - delta, width);
                if (mode == 2 || mode == 4) y = as_bits(1.0, width);
                if (mode == 5 && k == 88) y = as_bits(NAN, width) | 13;
                memcpy(table + width * k, &y, width);
            }
            for (unsigned k = 0; k < len; ++k) indices[k] = k % 5 ? (k * 43 + n) % 89 : 88;
            for (unsigned j = 0; n && j < rows; ++j) {
                uint64_t sum = init;
                for (unsigned k = 0; k < n; ++k) {
                    uint64_t x = 0, y = 0;
                    memcpy(&x, a + width * k, width);
                    memcpy(&y, table + width * indices[j + k], width);
                    uint64_t product = reference(FMUL, width, width, first ? y : x, first ? x : y);
                    sum = reference(FADD, width, width, sum, product);
                }
                memcpy(expected + 8 + j * stride, &sum, width);
            }
            uint64_t argv[8] = {(uintptr_t)a, (uintptr_t)indices, (uintptr_t)table,
                                (uintptr_t)(actual + 8), rows, n, stride, (uintptr_t)&init};
            int ran = pm_cpu_call(code, count, argv);
            if (ran < 0) return true;
            if (!ran || memcmp(actual, expected, sizeof actual)) {
                fprintf(stderr, "FAIL %s mode%u rows%u n%u\n", name, mode, rows, n);
                return false;
            }
            ++*checks;
        }
    }
    return true;
}

static bool check_guarded_products(EmModule *em, int *checks) {
    long page = sysconf(_SC_PAGESIZE);
    if (page < 1024) return false;
    unsigned char *mem = mmap(NULL, page * 6, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) return false;
    bool ok = true;
    for (int j = 1; j < 6 && ok; j += 2) ok = !mprotect(mem + j * page, page, PROT_NONE);
    const OneOptions *saved = em->cx->options;
    OneOptions options = *saved;
    em->cx->options = &options;
    for (unsigned mode = 0; mode < 2 && ok; ++mode) {
        options.optimize = mode ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED;
        for (unsigned width = 4; width <= 8 && ok; width *= 2)
            ok = run_ordered_dot(em, width, false, mem + page, page, checks) &&
                 run_ordered_dot(em, width, true, mem + page, page, checks);
    }
    em->cx->options = saved;
    for (unsigned width = 4; width <= 8 && ok; width *= 2)
        ok = run_indexed_dot(em, width, false, mem + page, page, checks) &&
             run_indexed_dot(em, width, true, mem + page, page, checks) &&
             run_window_products(em, width, false, mem + page, page, checks) &&
             run_window_products(em, width, true, mem + page, page, checks);
    munmap(mem, page * 6);
    return ok;
}

/* Exercise both input aliases and a separate destination. Deliberately
 * misalign each record, reverse the walk and check every byte of padding. */
/* Update a nonzero field of a local record in place. With a second
 * row, the map must advance from the middle field to the last field. */
static bool run_local_map(EmModule *em, unsigned bytes, unsigned rows, unsigned dst, int *checks) {
    OneCx *cx = em->cx;
    const Ty *vec = vector_type(cx, false, 1, bytes);
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *record = ty_tuple(cx, (TyElem[]){{.type = vec}, {.type = vec}, {.type = vec}}, 3);
    const char *name = one_printf(cx->arena, "local_map_%u_%u_%u", bytes, rows, dst);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    IrValue *slot[2], *ptr[2];
    for (unsigned k = 0; k < 2; ++k) {
        slot[k] = irb_alloc_stack(&b, record, NULL);
        IrValue *src = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[k], record);
        irb_store(&b, irb_load(&b, src, IR_F_TRIVIAL), slot[k], IR_F_TRIVIAL);
        IrValue *field = irb_inst(&b, IR_TUPLE_ELEMENT_ADDR_OP, &slot[k], 1,
                                  &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        ptr[k] = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &field, 1, NULL, NULL, 0)->results[0];
    }
    const char *bi = one_printf(cx->arena, "rapid_fp_affine_map_binary_sub_Vec%uxInt8", bytes);
    IrValue *args[] = {ptr[0], ptr[1], ptr[dst], irb_int(&b, word, rows), irb_int(&b, word, bytes)};
    irb_builtin(&b, bi, NULL, NULL, args, 5);
    IrValue *out = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], record);
    irb_store(&b, irb_load(&b, slot[dst], IR_F_TRIVIAL), out, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, slot[1]);
    irb_dealloc_stack(&b, slot[0]);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned direct = 0;
    for (size_t j = 0; j < count; ++j)
        if ((code[j] & 0xffc003ffu) == 0x3dc003e1u) ++direct; /* ldr q1 from frame */
    if (direct != (rows == 1 ? bytes / 16 : 0)) {
        fprintf(stderr, "FAIL %s direct loads %u\n", name, direct);
        return false;
    }
    ++*checks;
    alignas(16) unsigned char input[2][192], actual[224], expected[224];
    for (unsigned k = 0; k < sizeof input[0]; ++k) {
        input[0][k] = 17 * k + 103;
        input[1][k] = 19 * k + 41;
    }
    memset(actual, 0xa5, sizeof actual);
    memcpy(expected, actual, sizeof actual);
    memcpy(expected + 16, input[dst], bytes * 3);
    for (unsigned k = bytes; k < (1 + rows) * bytes; ++k)
        expected[16 + k] = input[0][k] - input[1][k];
    uint64_t argv[8] = {(uintptr_t)input[0], (uintptr_t)input[1], (uintptr_t)(actual + 16)};
    int ran = pm_cpu_call(code, count, argv);
    if (ran < 0) return true;
    if (!ran || memcmp(actual, expected, sizeof actual)) {
        fprintf(stderr, "FAIL %s local record\n", name);
        return false;
    }
    ++*checks;
    return true;
}

enum { MAP_NOT_RIGHT = 5 };

static bool run_binary_map(EmModule *em, Op op, unsigned width, unsigned bytes,
                           bool single, unsigned form, int *checks) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer"), *word = ty_builtin(cx, "Int64");
    IrSlotTy p = {.ty = raw, .conv = IR_IN_TRIVIAL}, n = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy args[] = {p, p, p, n, n};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = args, .param_count = 5});
    const char *name = one_printf(cx->arena, "binary_%s_%u_%u_%u_%u", names[op], width, bytes,
                                  (unsigned)single, form);
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **a = b.block->params.items;
    const char *forms[] = {"", "l0", "l1", "r0", "r1"};
    Op second = op >= FADD ? FSUB : SUB;
    bool invert = form == MAP_NOT_RIGHT;
    const char *suffix = invert ? "not_" :
        form ? one_printf(cx->arena, "%s_%s_", forms[form], names[second]) : "";
    const char *bi = one_printf(cx->arena, "rapid_fp_affine_map_binary_%s_%sVec%ux%s%u",
        names[op], suffix, bytes / width, op >= FADD ? "FPIEEE" : "Int", width * 8);
    IrValue *len = single ? irb_int(&b, word, 1) : a[3];
    irb_builtin(&b, bi, NULL, NULL, (IrValue *[]){a[0], a[1], a[2], len, a[4]}, 5);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned packed = 0;
    for (size_t j = 0; j < count; ++j)
        if ((code[j] & 0x9e000000u) == 0x0e000000u) ++packed;
    unsigned instructions = invert ? (op == XOR ? 2 : 1) : (form ? 2 : 1);
    if (packed != bytes / 16 * instructions) return false;
    ++*checks;
    for (int mode = 0; mode < 6; ++mode) {
        int stride = (int)bytes + 3;
        int first = 9 + (mode < 3 ? 0 : 3 * stride);
        if (mode >= 3) stride = -stride;
        int dst = mode % 3;
        for (int rows = single ? 1 : -1; rows <= (single ? 1 : 4); ++rows) {
            unsigned char actual[3][560], expected[3][560];
            memset(actual, 0xa6, sizeof actual);
            memcpy(expected, actual, sizeof actual);
            for (int row = 0; row < rows; ++row) {
                for (unsigned j = 0; j < bytes; j += width) {
                    int k = first + row * stride + (int)j;
                    uint64_t x = UINT64_C(0xd35d1a36b53cc185) * (k + 1);
                    uint64_t y = UINT64_C(0x9f13268afbb41e07) * (k + 7);
                    if (op >= FADD) {
                        x = as_bits(j ? (k - 35) * 0.375 : -0.0, width);
                        y = as_bits((1 + k % 19) * 0.25, width);
                        if (form && op == FMUL && !j) {
                            double e = width == 4 ? 0x1p-23 : 0x1p-52;
                            x = as_bits(1 + e, width);
                            y = as_bits(1 - e, width);
                        }
                    }
                    uint64_t z = reference(op, width, width, x, invert ? ~y : y);
                    if (form && !invert) {
                        uint64_t again = (form & 1) ? x : y;
                        z = reference(second, width, width, form <= 2 ? z : again, form <= 2 ? again : z);
                    }
                    memcpy(actual[0] + k, &x, width);
                    memcpy(actual[1] + k, &y, width);
                    memcpy(expected[0] + k, &x, width);
                    memcpy(expected[1] + k, &y, width);
                    memcpy(expected[dst] + k, &z, width);
                }
            }
            uint64_t argv[8] = {(uintptr_t)(actual[0] + first), (uintptr_t)(actual[1] + first),
                (uintptr_t)(actual[dst] + first), (uint64_t)rows, (uint64_t)stride};
            int ran = pm_cpu_call(code, count, argv);
            if (ran < 0) return true;
            if (!ran || memcmp(actual, expected, sizeof actual)) {
                fprintf(stderr, "FAIL %s mode %d rows %d\n", name, mode, rows);
                return false;
            }
            ++*checks;
        }
    }
    return true;
}

/* Compare paired result stores against the original four scalar updates.
 * The second pair can alias either half of the first pair. */
static bool run_sum_difference(EmModule *em, unsigned width, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    const char *name = one_printf(cx->arena, "sum_difference_%u_%u", width, mode);
    IrB b = buffer_function(em, name);
    IrValue **p = b.block->params.items;
    const Ty *fp = ty_builtin(cx, width == 8 ? "FPIEEE64" : "FPIEEE32");
    const Ty *word = ty_builtin(cx, "Int64");
    const Dcl *pair = dcl_find_type(cx, "Fields", width == 8 ? "Pair64" : "Pair32");
    const Dcl *cell = dcl_find_type(cx, "Fields", width == 8 ? "Cell64" : "Cell32");
    DclList fields, member;
    if (!pair || !cell || !dcl_fields(cx, pair, &fields) || fields.count != 2 ||
        !dcl_fields(cx, cell, &member) || member.count != 1) return false;
    const Ty *rec = ty_nominal(cx, pair, NULL, 0), *lane = ty_nominal(cx, cell, NULL, 0);
    IrValue *addr[2], *field[2][2], *x[2][2], *out[2][2], *a[2][2];
    for (unsigned k = 0; k < 2; ++k) {
        addr[k] = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[k], rec);
        for (unsigned j = 0; j < 2; ++j) {
            field[k][j] = irb_field(&b, addr[k], fields.items[j]);
            x[k][j] = irb_load(&b, field[k][j], IR_F_TRIVIAL);
            if (!k && j && mode != 1) continue;
            a[k][j] = irb_field(&b, x[k][j], member.items[0]);
        }
    }
    for (unsigned k = 0; k < 2; ++k) {
        const char *op = one_printf(cx->arena, "%s_FPIEEE%u", k ? "fsub" : "fadd", width * 8);
        for (unsigned j = 0; j < 2; ++j) {
            if (!k && j && mode != 1) a[0][1] = irb_field(&b, x[0][1], member.items[0]);
            unsigned swap = k && j && mode == 4;
            IrValue *v = irb_builtin(&b, op, NULL, fp, (IrValue *[]){a[swap][j], a[1-swap][j]}, 2);
            out[k][j] = irb_struct(&b, lane, &v, 1);
        }
        for (unsigned j = 0; j < 2; ++j) {
            IrValue *dst = mode == 1 ? irb_field(&b, addr[k], fields.items[j]) :
                           field[k][mode == 3 && k ? 1-j : j];
            irb_store(&b, out[k][j], dst, IR_F_TRIVIAL);
        }
    }
    if (mode == 2) irb_store(&b, out[0][0], field[1][1], IR_F_TRIVIAL);
    if (mode == 5) irb_store(&b, irb_struct(&b, lane, &a[0][1], 1), field[1][1], IR_F_TRIVIAL);
    IrValue *aa = irb_builtin(&b, "ptrtoint_Int64", NULL, word, p, 1);
    IrValue *bb = irb_builtin(&b, "ptrtoint_Int64", NULL, word, p + 1, 1);
    IrValue *dist = irb_builtin(&b, "sub_Int64", NULL, word, (IrValue *[]){bb, aa}, 2);
    irb_store(&b, dist, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[2], word), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) { fprintf(stderr, "FAIL emit %s\n", name); return false; }
    uint32_t stp = (width == 8 ? 0x6d000000u : 0x2d000000u) | (1u << 10);
    unsigned paired = 0;
    for (size_t k = 0; k < count; ++k) paired += (code[k] & 0xfffffc1fu) == stp;
    if (paired != (mode < 2 ? 2u : 0u)) {
        fprintf(stderr, "FAIL %s paired stores %u\n", name, paired);
        return false;
    }
    for (unsigned r = 0; r < 80; ++r) {
        uint64_t mem[10], want[10], v[2][2] = {0}, delta = 77;
        memset(mem, 0xa5, sizeof mem);
        unsigned offset[] = {32, 32 + (r % 5)*width - width};
        for (unsigned j = 0; j < 6; ++j) {
            double z = (int)((j * 1151 + r * 173) % 181) - 90;
            uint64_t bits = as_bits(r < 5 ? (j & 1 ? -0.0 : 0.0) : z / 11.0, width);
            memcpy((char *)mem + 32 + j*width - width, &bits, width);
        }
        memcpy(want, mem, sizeof want);
        for (unsigned k = 0; k < 2; ++k)
            for (unsigned j = 0; j < 2; ++j)
                memcpy(&v[k][j], (char *)mem + offset[k] + j*width, width);
        for (unsigned k = 0; k < 2; ++k) {
            for (unsigned j = 0; j < 2; ++j) {
                unsigned swap = k && j && mode == 4;
                uint64_t bits = reference(k ? FSUB : FADD, width, width, v[swap][j], v[1-swap][j]);
                memcpy((char *)want + offset[k] + (k && mode == 3 ? 1-j : j)*width, &bits, width);
            }
        }
        if (mode == 2 || mode == 5) {
            uint64_t bits = mode == 2 ? reference(FADD, width, width, v[0][0], v[1][0]) : v[0][1];
            memcpy((char *)want + offset[1] + width, &bits, width);
        }
        uint64_t args[8] = {(uintptr_t)mem + offset[0], (uintptr_t)mem + offset[1], (uintptr_t)&delta};
        int ran = pm_cpu_call(code, count, args);
        if (ran < 0) break;
        if (!ran || delta != args[1] - args[0] || memcmp(mem, want, sizeof want)) {
            fprintf(stderr, "FAIL %s round %u\n", name, r);
            return false;
        }
        ++*checks;
    }
    return true;
}

static bool check_sum_difference(EmModule *em, int *checks) {
    const char types[] = "// module: Fields\n"
        "@frozen public struct Cell32 { public var raw: Builtin.FPIEEE32 }\n"
        "@frozen public struct Cell64 { public var raw: Builtin.FPIEEE64 }\n"
        "@frozen public struct Pair32 {\n public var x: Fields.Cell32\n public var y: Fields.Cell32\n}\n"
        "@frozen public struct Pair64 {\n public var x: Fields.Cell64\n public var y: Fields.Cell64\n}\n";
    const char *why = NULL;
    if (!dcl_add_prelude(em->cx, types, sizeof types - 1, &why)) {
        fprintf(stderr, "FAIL pair types %s\n", why);
        return false;
    }
    for (unsigned width = 4; width <= 8; width *= 2)
        for (unsigned mode = 0; mode < 6; ++mode)
            if (!run_sum_difference(em, width, mode, checks)) return false;
    return true;
}

static bool run_paired_map(EmModule *em, unsigned width, unsigned mode, unsigned char *end, int *checks) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer"), *word = ty_builtin(cx, "Int64");
    const Ty *lane = ty_builtin(cx, width == 8 ? "FPIEEE64" : "FPIEEE32");
    const Ty *pair = ty_tuple(cx, (TyElem[]){{.type = lane}, {.type = lane}}, 2);
    IrSlotTy p = {.ty = raw, .conv = IR_IN_TRIVIAL};
    IrSlotTy args[] = {p, p, p, {.ty = word, .conv = IR_IN_TRIVIAL}, p};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = args, .param_count = 5});
    bool compact = cx->options->optimize == ONE_LEVEL_SIZE;
    const char *name = one_printf(cx->arena, "pair_%u_%u_%u", width, mode, (unsigned)compact);
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **a = b.block->params.items;
    IrValue *pa = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[4], lane);
    IrValue *pb = irb_index_addr(&b, pa, irb_int(&b, word, 1));
    IrValue *alpha = irb_load(&b, pa, IR_F_TRIVIAL), *beta = irb_load(&b, pb, IR_F_TRIVIAL);
    IrValue *scales = irb_tuple(&b, pair, (IrValue *[]){alpha, beta}, 2);
    const char *bi = one_printf(cx->arena, "rapid_fp_affine_map_pair_%c%c%c%c_FPIEEE%u",
        mode & 1 ? 's' : 'a', mode & 2 ? 'l' : 'r', mode & 4 ? 's' : 'a', mode & 8 ? 'l' : 'r', width * 8);
    irb_builtin(&b, bi, NULL, NULL, (IrValue *[]){a[0], a[1], a[2], a[3], scales}, 5);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned products = 0;
    for (size_t k = 0; k < count; ++k) {
        uint32_t op = code[k] & 0xffa0fc00u;
        bool indexed = op == 0x4f809000u;
        if (!indexed && op != 0x6e20dc00u) continue;
        bool pair = !compact && products < 4;
        unsigned x = pair ? products / 2 : products % 2;
        unsigned y = pair ? 4 + products : 3 + x;
        bool left = mode & (2u << (2 * x));
        if (indexed == left || ((code[k] >> 5) & 31) != (left ? x : y) ||
            ((code[k] >> 16) & 31) != (left ? y : x) ||
            ((code[k] >> 22) & 1) != (width == 8)) {
            fprintf(stderr, "FAIL %s product %u: %08x\n", name, products, code[k]);
            return false;
        }
        ++products;
    }
    if (products != (compact ? 2 : 6)) return false;
    ++*checks;
    static const unsigned positions[][3] = {
        {2,26,51}, {6,6,6}, {4,5,45}, {5,4,45}, {5,46,4}, {4,46,5}, {45,5,4}, {45,4,5},
        {8,12,16}, {16,12,8}, {8,10,12}, {12,10,8}, {4,4,38}, {38,4,4}, {4,38,4},
        {4,7,36}, {4,36,7}, {36,4,7}, {4,11,36}, {4,36,11}, {36,4,11},
        {4,12,20}, {20,12,4}, {51,2,26}, {2,51,26}
    };
    for (unsigned j = 0; j < sizeof positions / sizeof positions[0]; ++j) {
        unsigned last = positions[j][0];
        for (unsigned k = 1; k < 3; ++k)
            if (positions[j][k] > last) last = positions[j][k];
        for (int n = -2; n <= 17; ++n) {
            /* Rotate the three streams against the guard and test each
             * remainder, including overlaps just below a full group. */
            unsigned extent = last + (n > 0 ? n : 0);
            unsigned char *actual = end - width * extent;
            alignas(16) unsigned char expected[72 * 8], constants[16];
            uint64_t s[] = {as_bits(1.0 / 7.0, width), as_bits(-0.81, width)};
            for (unsigned k = 0; k < 2; ++k) memcpy(constants + width*k, &s[k], width);
            for (unsigned k = 0; k < extent; ++k) {
                uint64_t val = as_bits(k % 13 == 0 ? -0.0 : ((int)(k % 9) - 4) * 2.4789, width);
                memcpy(expected + width*k, &val, width);
            }
            memcpy(actual, expected, extent * width);
            for (int index = 0; index < n; ++index) {
                for (unsigned k = 0; k < 2; ++k) {
                    unsigned pos = (positions[j][k] + index) * width;
                    uint64_t x = 0, y = 0;
                    memcpy(&x, expected + pos, width);
                    memcpy(&y, expected + (positions[j][k+1] + index) * width, width);
                    uint64_t prod = reference(FMUL, width, width, y, s[k]);
                    uint64_t sum = reference(mode & (1u << (2*k)) ? FSUB : FADD, width, width, x, prod);
                    memcpy(expected + pos, &sum, width);
                }
            }
            uint64_t argv[8] = {0, 0, 0, n == -2 ? (uint64_t)INT64_MIN : (uint64_t)n, (uintptr_t)constants};
            for (unsigned k = 0; k < 3; ++k) argv[k] = (uintptr_t)(actual + width*positions[j][k]);
            int ran = pm_cpu_call(code, count, argv);
            if (ran < 0) return true;
            if (!ran || memcmp(actual, expected, extent * width)) {
                fprintf(stderr, "FAIL %s layout %u count %d\n", name, j, n);
                return false;
            }
            ++*checks;
        }
    }
    return true;
}

static bool check_paired_maps(EmModule *em, int *checks) {
    long page = sysconf(_SC_PAGESIZE);
    if (page < 1024) return false;
    unsigned char *mem = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) return false;
    bool ok = !mprotect(mem + page, page, PROT_NONE);
    const OneOptions *saved = em->cx->options;
    OneOptions options = *saved;
    em->cx->options = &options;
    for (unsigned opt = 0; ok && opt < 2; ++opt) {
        options.optimize = opt ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED;
        for (unsigned mode = 0; ok && mode < 16; ++mode)
            ok = run_paired_map(em, 4, mode, mem + page, checks) &&
                 run_paired_map(em, 8, mode, mem + page, checks);
    }
    em->cx->options = saved;
    munmap(mem, 2 * page);
    return ok;
}

/* Exercise both operand positions, reuse of the first input, multiple
 * consumers and an exact local destination. Check intermediate rounding
 * and guards independently of the final arithmetic instruction. */
static bool run_chain(EmModule *em, unsigned width, unsigned size, bool fp, unsigned mode, int *checks) {
    OneCx *cx = em->cx;
    unsigned lanes = size / width;
    const Ty *vec = vector_type(cx, fp, width, lanes), *raw = ty_builtin(cx, "RawPointer");
    IrSlotTy ptr = {.ty = raw, .conv = IR_IN_TRIVIAL};
    IrSlotTy args[] = {ptr, ptr, ptr, ptr, ptr, ptr, ptr};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = args, .param_count = 7});
    const char *name = one_printf(cx->arena, "chain_%u_%u_%u_%u", width, size, (unsigned)fp, mode);
    IrB b = ir_builder(ir_func(em->ir, name, IR_PRIVATE, sig, NULL));
    IrValue **p = b.block->params.items;
    IrValue *v[5];
    for (unsigned k = 0; k < 5; ++k)
        v[k] = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[k], vec), IR_F_TRIVIAL);
    IrValue *slot = mode == 2 ? irb_alloc_stack(&b, vec, NULL) : NULL;
    const Op integers[] = {XOR, ADD, SUB, AND, OR, width == 8 ? SUB : MUL};
    const Op floats[] = {FMUL, FADD, FSUB, FDIV, MAX, MIN};
    unsigned steps = mode == 0 || mode == 3 ? 2 : 4;
    IrValue *value = v[0], *first = NULL;
    Op ops[4];
    unsigned other[4];
    for (unsigned k = 0; k < steps; ++k) {
        ops[k] = (fp ? floats : integers)[(k + mode * 2) % 6];
        other[k] = mode == 4 ? 0 : mode == 5 || (mode == 6 && k == 3) ? 1 : k + 1;
        const char *bi = one_printf(cx->arena, "%s_%.*s", names[ops[k]],
                                    (int)vec->as.builtin.len, vec->as.builtin.ptr);
        IrValue *pair[2];
        pair[k & 1] = value;
        pair[1 - (k & 1)] = v[other[k]];
        value = irb_builtin(&b, bi, NULL, vec, pair, 2);
        if (!k) first = value;
    }
    if (slot) {
        irb_store(&b, value, slot, IR_F_TRIVIAL);
        value = irb_load(&b, slot, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, slot);
    }
    irb_store(&b, value, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[5], vec), IR_F_TRIVIAL);
    if (mode == 3) irb_store(&b, first, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[6], vec), IR_F_TRIVIAL);
    irb_return(&b, NULL);
    size_t count;
    const uint32_t *code = emit_test(em, b.f, &count);
    if (!code) return false;
    unsigned dependent = 0;
    for (size_t k = 0; k < count; ++k) {
        if ((code[k] & 0x9e000000u) != 0x0e000000u) continue;
        unsigned d = code[k] & 31, lhs = (code[k] >> 5) & 31, rhs = (code[k] >> 16) & 31;
        if (d > 2 || lhs > 2 || rhs > 2) {
            fprintf(stderr, "FAIL %s clobbered register at %zu\n", name, k);
            return false;
        }
        if (lhs == d || rhs == d) ++dependent;
    }
    if (mode != 3 && dependent != (steps - 1) * ((size + 15) / 16)) {
        fprintf(stderr, "FAIL %s dependent operations %u\n", name, dependent);
        return false;
    }
    ++*checks;
    uint64_t state = 123, mask = UINT64_MAX >> (64 - width * 8);
    for (unsigned round = 0; round < 6; ++round) {
        alignas(16) unsigned char src[5][512], actual[2][544], expected[2][544];
        memset(actual, 0xa5, sizeof actual);
        memcpy(expected, actual, sizeof actual);
        for (unsigned j = 0; j < lanes; ++j) {
            uint64_t data[5];
            for (unsigned k = 0; k < 5; ++k) {
                state = state * UINT64_C(6364136223846793005) + 1;
                data[k] = state & mask;
                if (fp) {
                    double x = (1 + state % 239) / 7.89;
                    if ((k + j) & 1) x = -x;
                    if (!mode && !round) {
                        double e = width == 4 ? 0x1p-23 : 0x1p-52;
                        x = !k ? 1 + e : k == 1 ? 1 - e : -1;
                    }
                    data[k] = as_bits(x, width);
                }
                memcpy(src[k] + j * width, &data[k], width);
            }
            uint64_t val = data[0];
            for (unsigned k = 0; k < steps; ++k) {
                uint64_t x = data[other[k]];
                val = reference(ops[k], width, width, k & 1 ? x : val, k & 1 ? val : x) & mask;
                if (mode == 3 && !k) memcpy(expected[1] + 16 + j * width, &val, width);
            }
            memcpy(expected[0] + 16 + j * width, &val, width);
        }
        uint64_t argv[8] = {(uintptr_t)src[0], (uintptr_t)src[1], (uintptr_t)src[2],
                            (uintptr_t)src[3], (uintptr_t)src[4], (uintptr_t)(actual[0] + 16),
                            (uintptr_t)(actual[1] + 16)};
        int ran = pm_cpu_call(code, count, argv);
        if (ran < 0) break;
        if (!ran || memcmp(actual, expected, sizeof actual)) {
            fprintf(stderr, "FAIL %s round %u\n", name, round);
            return false;
        }
        ++*checks;
    }
    return true;
}

bool pm_check_vectors(EmModule *em, int *checks) {
    if (!check_sum_difference(em, checks)) return false;
    if (!check_masks(em, checks)) return false;
    for (unsigned width = 1; width <= 8; width *= 2) {
        for (unsigned bytes = 8; bytes <= width * 64; bytes *= 2) {
            if (bytes == width) continue;
            for (unsigned mode = 0; mode < 7; ++mode) {
                if (!run_chain(em, width, bytes, false, mode, checks)) return false;
                if (width >= 4 && !run_chain(em, width, bytes, true, mode, checks)) return false;
            }
        }
        for (unsigned size = 8; size <= 16; size *= 2) {
            if (size <= width) continue;
            for (unsigned out = 8; out <= 32; out *= 2) {
                if (out <= width) continue;
                for (unsigned mw = 1; mw <= 8; mw *= 2)
                    if (!run_shuffle(em, width, size, out, mw, false, false, checks)) return false;
                if (!run_shuffle(em, width, size, out, 4, width > 1, true, checks)) return false;
            }
        }
        for (unsigned out = 8; out <= 64 * width; out *= 2) {
            if (out <= width) continue;
            for (unsigned scalar = 0; scalar <= 1; ++scalar) {
                if (!run_splat(em, width, out, scalar, false, checks)) return false;
                if (width >= 2 && !run_splat(em, width, out, scalar, true, checks)) return false;
            }
        }
        if (!run_shuffle(em, width, 32, 16, 4, false, false, checks)) return false;
    }
    if (!check_guarded_products(em, checks)) return false;
    for (unsigned bytes = 16; bytes <= 64; bytes *= 2)
        for (unsigned dst = 0; dst < 2; ++dst)
            for (unsigned rows = 1; rows <= 2; ++rows)
                if (!run_local_map(em, bytes, rows, dst, checks)) return false;
    const Op maps[] = {ADD, SUB, MUL, AND, OR, XOR, FADD, FSUB, FMUL, FDIV};
    for (unsigned j = 0; j < sizeof maps / sizeof *maps; ++j) {
        Op op = maps[j];
        for (unsigned width = op >= FADD ? 4 : 1; width <= 8; width *= 2) {
            if (op == MUL && width == 8) continue;
            if (!run_binary_map(em, op, width, 16, true, 0, checks) ||
                !run_binary_map(em, op, width, 32, true, 0, checks) ||
                !run_binary_map(em, op, width, 64, true, 0, checks) ||
                !run_binary_map(em, op, width, 128, true, 0, checks) ||
                !run_binary_map(em, op, width, 128, false, 0, checks)) return false;
            if (op == AND || op == OR || op == XOR) {
                if (!run_binary_map(em, op, width, 16, true, MAP_NOT_RIGHT, checks) ||
                    !run_binary_map(em, op, width, 64, true, MAP_NOT_RIGHT, checks) ||
                    !run_binary_map(em, op, width, 128, false, MAP_NOT_RIGHT, checks)) return false;
            }
            for (unsigned form = 1; form <= 4; ++form)
                if (!run_binary_map(em, op, width, 16, true, form, checks) ||
                    !run_binary_map(em, op, width, 128, false, form, checks)) return false;
        }
    }
    if (!check_paired_maps(em, checks)) return false;
    for (unsigned width = 1; width <= 8; width *= 2)
        for (unsigned mode = 0; mode < 16; ++mode)
            if (!run_bit_store(em, width, mode, checks)) return false;
    for (unsigned bits = 32; bits <= 64; bits *= 2) {
        for (unsigned pred = 0; pred < 10; ++pred)
            for (unsigned mode = 0; mode < 6; ++mode)
                if (!run_compare_chain(em, bits, pred, mode, checks)) return false;
        for (unsigned mode = 0; mode < 9; ++mode)
            if (!run_rotation(em, bits, mode, checks) ||
                !run_rotated_logic(em, bits, mode, checks)) return false;
        for (unsigned out = 8; out <= 64; out *= 2)
            for (unsigned mode = 0; mode < 8; ++mode)
                if (!run_bit_test(em, bits, mode & 2 ? bits - 1 : 9, out, mode, checks)) return false;
        if (!run_bit_test(em, bits, 7, 8, 11, checks) || !run_bit_test(em, bits, 4, 64, 19, checks))
            return false;
    }
    if (!check_integer_dots(em, checks)) return false;
    for (unsigned width = 1; width <= 8; width *= 2) {
        if (!run_integer_dot(em, width, false, true, checks)) return false;
        if (width < 8 && (!run_integer_dot(em, width, false, false, checks) ||
                          !run_integer_dot(em, width, true, false, checks))) return false;
    }
    for (unsigned width = 1; width <= 8; width *= 2)
        for (unsigned size = 8; size <= 64; size *= 2) {
            if (size <= width) continue;
            for (unsigned mode = 0; mode < 3; ++mode)
                if (!run_lane_sum(em, width, size, mode, checks)) return false;
            for (unsigned fp = 0; fp <= (width >= 2); ++fp)
                if (!run_lanes(em, width, size, fp, false, checks) ||
                    !run_lanes(em, width, size, fp, true, checks)) return false;
        }
    for (unsigned from = 1; from <= 4; from *= 2) {
        for (unsigned to = 2 * from; to <= 8; to *= 2) {
            for (unsigned lanes = 2; lanes <= 64; lanes *= 2) {
                if (to > 2 * from || lanes * from < 8) {
                    for (unsigned local = 0; local <= 2; ++local) {
                        if (!run_vector(em, TRUNC, to, from, lanes, false, local, checks) ||
                            !run_vector(em, SEXT, from, to, lanes, false, local, checks) ||
                            !run_vector(em, ZEXT, from, to, lanes, false, local, checks)) return false;
                    }
                }
                if (to >= 4 &&
                    (!run_vector(em, TO_SI, to, from, lanes, false, 0, checks) ||
                     !run_vector(em, TO_UI, to, from, lanes, false, 0, checks) ||
                     !run_vector(em, FROM_SI, from, to, lanes, false, 0, checks) ||
                     !run_vector(em, FROM_UI, from, to, lanes, false, 0, checks))) return false;
            }
        }
    }
    for (Op op = ADD; op <= FROM_UI; op++) {
        for (unsigned width = op >= FADD ? 4 : 1; width <= 8; width *= 2) {
            if ((op == SWAP && width == 1) || ((op == CLZ || op == CTZ) && width == 8)) continue;
            bool widen = op == SEXT || op == ZEXT || op == FPEXT;
            bool narrow = op == TRUNC || op == FPTRUNC;
            if ((width == 8 && (op == MUL || widen)) || (narrow && (width == 1 || (op == FPTRUNC && width != 8))))
                continue;
            unsigned out = widen ? width * 2 : narrow ? width / 2 : width;
            unsigned max_width = width > out ? width : out;
            for (unsigned size = 8; size <= 64 * max_width; size *= 2) {
                unsigned lanes = size / max_width;
                if (lanes < 2 || lanes * width < 8 || lanes * out < 8) continue;
                if (!run_vector(em, op, width, out, lanes, false, 0, checks)) return false;
                if ((op == MUL || op == FMUL || op == FUSED || op == XOR || (op >= SHL && op <= ASHR)) &&
                    !run_vector(em, op, width, out, lanes, true, 0, checks)) return false;
                if (op == XOR || op == FADD || op == FUSED || op == TRUNC || op == SEXT)
                    for (unsigned local = 1; local <= 5; ++local)
                        if (!run_vector(em, op, width, out, lanes, false, local, checks)) return false;
            }
        }
    }
    return true;
}
