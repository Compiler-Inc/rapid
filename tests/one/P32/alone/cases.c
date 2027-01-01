#include "cases.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Case *cases;
static int case_count, case_room;

/* add(rule, "results", "operands", name...): types are separated by blanks. */
static int split(const char *text, char (*out)[24], int most) {
    int n = 0;
    while (*text) {
        size_t len = strcspn(text, " ");
        if (n == most || len >= 24) abort();
        memcpy(out[n], text, len);
        out[n++][len] = 0;
        text += len + (text[len] == ' ');
    }
    return n;
}

__attribute__((format(printf, 4, 5)))
static void add(Rule rule, const char *results, const char *operands, const char *name, ...) {
    if (case_count == case_room) {
        case_room = case_room ? case_room * 2 : 256;
        cases = realloc(cases, sizeof *cases * (size_t)case_room);
        if (!cases) abort();
    }
    Case *c = &cases[case_count++];
    memset(c, 0, sizeof *c);
    c->rule = rule;
    c->operand_count = split(operands, c->operands, MAX_OPERANDS);
    c->result_count = split(results, c->results, 2);
    va_list args;
    va_start(args, name);
    vsnprintf(c->name, sizeof c->name, name, args);
    va_end(args);
}

static const char *const ints[] = {"Int8", "Int16", "Int32", "Int64", "Int128", "Word"};
enum { INTS = sizeof ints / sizeof *ints };
static char text[4][80];
#define F(k, ...) (snprintf(text[k], sizeof text[k], __VA_ARGS__), (const char *)text[k])

static void integers(void) {
    static const char *const plain[] = {"add", "sub", "mul", "and", "or", "xor"};
    static const char *const compare[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    static const char *const over[] = {"sadd", "uadd", "ssub", "usub", "umul", "smul"};
    for (int k = 0; k < INTS; k++) {
        const char *t = ints[k], *two = F(0, "%s %s", t, t);
        for (int op = 0; op < 6; op++) add(ANY, t, two, "%s_%s", plain[op], t);
        for (int op = 0; op < 10; op++) add(ANY, "Int1", two, "cmp_%s_%s", compare[op], t);
        add(DIVISOR_S, t, two, "sdiv_%s", t);
        add(DIVISOR_S, t, two, "srem_%s", t);
        add(DIVISOR_U, t, two, "udiv_%s", t);
        add(DIVISOR_U, t, two, "urem_%s", t);
        add(SHIFT, t, two, "shl_%s", t);
        add(SHIFT, t, two, "ashr_%s", t);
        add(SHIFT, t, two, "lshr_%s", t);
        for (int op = 0; op < 6; op++)
            if (op < 5 || strcmp(t, "Int128"))
                add(ANY, F(1, "%s Int1", t), F(2, "%s %s Int1", t, t), "%s_with_overflow_%s", over[op], t);
        if (strcmp(t, "Int128")) {
            add(CONSTANT, t, F(1, "%s Int1", t), "int_ctlz_%s", t);
            add(CONSTANT, t, F(1, "%s Int1", t), "int_cttz_%s", t);
            add(ANY, t, t, "int_ctpop_%s", t);
            if (strcmp(t, "Int8") && strcmp(t, "Word")) add(ANY, t, t, "int_bswap_%s", t);
        }
    }
    for (int op = 0; op < 3; op++) add(ANY, "Int1", "Int1 Int1", "%s_Int1", plain[3 + op]);
    add(ANY, "Int1", "Int1 Int1", "cmp_eq_Int1");
    for (int op = 0; op < 10; op++)
        if (op < 2 || op > 5) add(ANY, "Int1", "RawPointer RawPointer", "cmp_%s_RawPointer", compare[op]);
}

static void conversions(void) {
    static const char *const all[] = {"Int1", "Int8", "Int16", "Int32", "Int64", "Int128"};
    for (int small = 0; small < 6; small++)
        for (int big = small + 1; big < 6; big++) {
            add(ANY, all[big], all[small], "zext_%s_%s", all[small], all[big]);
            add(ANY, all[big], all[small], "sext_%s_%s", all[small], all[big]);
            add(ANY, all[small], all[big], "trunc_%s_%s", all[big], all[small]);
            if (!small || big == 5) continue;
            add(ANY, F(0, "%s Int1", all[small]), all[big], "s_to_s_checked_trunc_%s_%s", all[big], all[small]);
            add(ANY, F(0, "%s Int1", all[small]), all[big], "s_to_u_checked_trunc_%s_%s", all[big], all[small]);
        }
    add(ANY, "Int64 Int1", "Int128", "s_to_s_checked_trunc_Int128_Int64");
    add(ANY, "Int64", "Word", "sextOrBitCast_Word_Int64");
    add(ANY, "Int64", "Int32", "sextOrBitCast_Int32_Int64");
    add(ANY, "Int64", "Word", "zextOrBitCast_Word_Int64");
    add(ANY, "Int128", "Int8", "zextOrBitCast_Int8_Int128");
    add(ANY, "Word", "Int64", "truncOrBitCast_Int64_Word");
    add(ANY, "Int64", "Int128", "truncOrBitCast_Int128_Int64");
    add(ANY, "Word", "RawPointer", "ptrtoint_Word");
    add(ANY, "RawPointer", "Word", "inttoptr_Word");
    add(ANY, "FPIEEE64", "Int64", "bitcast_Int64_FPIEEE64");
    add(ANY, "Int32", "FPIEEE32", "bitcast_FPIEEE32_Int32");
    add(ANY, "FPIEEE16", "Int16", "bitcast_Int16_FPIEEE16");
    add(ANY, "Int64", "Int64 Int64", "stringObjectOr_Int64");
    add(ANY, "Int1", "Int1 Int1", "int_expect_Int1");
    for (int k = 0; k < INTS - 1; k++) {
        add(ANY, F(0, "%s Int1", ints[k]), "IntLiteral", "s_to_s_checked_trunc_IntLiteral_%s", ints[k]);
        add(ANY, F(0, "%s Int1", ints[k]), "IntLiteral", "s_to_u_checked_trunc_IntLiteral_%s", ints[k]);
    }
    add(INDEX, "Word", "IntLiteral Word", "wordAtIndex_IntLiteral");
    add(ANY, "Int1", "IntLiteral", "isNegative_IntLiteral");
    add(ANY, "Word", "IntLiteral", "bitWidth_IntLiteral");
}

/* Widths between those of the library, and the pairs that only one place of the library uses. */
static void odd_widths(void) {
    static const char *const odd[] = {"Int2", "Int7", "Int24", "Int33", "Int48", "Int63"};
    static const char *const plain[] = {"add", "sub", "mul", "and", "or", "xor"};
    static const char *const compare[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    static const char *const over[] = {"sadd", "uadd", "ssub", "usub", "umul", "smul"};
    for (int k = 0; k < 6; k++) {
        const char *t = odd[k], *two = F(0, "%s %s", t, t);
        for (int op = 0; op < 6; op++) add(ANY, t, two, "%s_%s", plain[op], t);
        for (int op = 0; op < 10; op++) add(ANY, "Int1", two, "cmp_%s_%s", compare[op], t);
        for (int op = 0; op < (k < 3 ? 6 : 4); op++)
            add(ANY, F(1, "%s Int1", t), F(2, "%s %s Int1", t, t), "%s_with_overflow_%s", over[op], t);
        add(DIVISOR_S, t, two, "sdiv_%s", t);
        add(DIVISOR_S, t, two, "srem_%s", t);
        add(DIVISOR_U, t, two, "udiv_%s", t);
        add(DIVISOR_U, t, two, "urem_%s", t);
        add(SHIFT, t, two, "shl_%s", t);
        add(SHIFT, t, two, "ashr_%s", t);
        add(SHIFT, t, two, "lshr_%s", t);
        add(CONSTANT, t, F(1, "%s Int1", t), "int_ctlz_%s", t);
        add(CONSTANT, t, F(1, "%s Int1", t), "int_cttz_%s", t);
        add(ANY, t, t, "int_ctpop_%s", t);
        add(ANY, "Int128", t, "sext_%s_Int128", t);
        add(ANY, "Int64", t, "zext_%s_Int64", t);
        add(ANY, t, "Int128", "trunc_Int128_%s", t);
        add(ANY, F(1, "%s Int1", t), "Int64", "s_to_s_checked_trunc_Int64_%s", t);
        add(ANY, F(1, "%s Int1", t), "Int128", "s_to_u_checked_trunc_Int128_%s", t);
        add(ANY, F(1, "%s Int1", t), "IntLiteral", "s_to_s_checked_trunc_IntLiteral_%s", t);
        add(ANY, F(1, "%s Int1", t), "IntLiteral", "s_to_u_checked_trunc_IntLiteral_%s", t);
        add(ANY, "FPIEEE64", t, "sitofp_%s_FPIEEE64", t);
        add(ANY, "FPIEEE32", t, "uitofp_%s_FPIEEE32", t);
    }
    add(ANY, "Int48", "Int48", "int_bswap_Int48");
    static const char *const same[] = {"Int8", "Int16", "Int32", "Int64"};
    for (int from = 0; from < 4; from++) {
        add(ANY, same[from], same[from], "assumeNonNegative_%s", same[from]);
        for (int to = 0; to <= from; to++) {
            add(ANY, same[to], same[from], "truncOrBitCast_%s_%s", same[from], same[to]);
            add(ANY, same[from], same[to], "sextOrBitCast_%s_%s", same[to], same[from]);
            add(ANY, same[from], same[to], "zextOrBitCast_%s_%s", same[to], same[from]);
        }
    }
    add(ANY, "Int16", "FPIEEE16", "bitcast_FPIEEE16_Int16");
    add(ANY, "Int64", "FPIEEE64", "bitcast_FPIEEE64_Int64");
    add(ANY, "FPIEEE32", "Int32", "bitcast_Int32_FPIEEE32");
    add(ANY, "Vec16xInt8", "Vec4xFPIEEE32", "bitcast_Vec4xFPIEEE32_Vec16xInt8");
    add(ANY, "Int1", "Word", "int_is_constant_Word");
}

static void floats(void) {
    static const char *const two[] = {"fadd", "fsub", "fmul", "fdiv", "frem", "int_copysign"};
    static const char *const one[] = {"fneg", "int_fabs", "int_round", "int_rint", "int_nearbyint", "int_trunc", "int_floor",
                                      "int_ceil", "int_sin", "int_cos", "int_exp", "int_exp2", "int_log", "int_log2", "int_log10"};
    static const char *const compare[] = {"oeq", "ogt", "oge", "olt", "ole", "one", "ord",
                                          "ueq", "ugt", "uge", "ult", "ule", "une", "uno"};
    static const char *const types[] = {"FPIEEE16", "FPIEEE32", "FPIEEE64"};
    for (int k = 0; k < 3; k++) {
        const char *t = types[k];
        for (int op = 0; op < 6; op++) add(ANY, t, F(0, "%s %s", t, t), "%s_%s", two[op], t);
        for (int op = 0; op < 15; op++) add(ANY, t, t, "%s_%s", one[op], t);
        for (int op = 0; op < 14; op++) add(ANY, "Int1", F(0, "%s %s", t, t), "fcmp_%s_%s", compare[op], t);
        add(ANY, t, F(0, "%s %s %s", t, t, t), "int_fma_%s", t);
        add(ANY, t, "IntLiteral", "itofp_with_overflow_IntLiteral_%s", t);
        for (int to = 0; to < 4; to++) {
            add(IN_RANGE_S, ints[to], t, "fptosi_%s_%s", t, ints[to]);
            add(IN_RANGE_U, ints[to], t, "fptoui_%s_%s", t, ints[to]);
            add(ANY, t, ints[to], "sitofp_%s_%s", ints[to], t);
            add(ANY, t, ints[to], "uitofp_%s_%s", ints[to], t);
        }
        for (int big = k + 1; big < 3; big++) {
            add(ANY, types[big], t, "fpext_%s_%s", t, types[big]);
            add(ANY, t, types[big], "fptrunc_%s_%s", types[big], t);
        }
    }
}

static void vectors(void) {
    static const char *const plain[] = {"add", "sub", "mul", "and", "or", "xor"};
    static const char *const compare[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    static const char *const fp_compare[] = {"oeq", "oge", "ogt", "ole", "olt", "une"};
    static const char *const lanes[] = {"Int8", "Int16", "Int32", "Int64", "FPIEEE16", "FPIEEE32", "FPIEEE64"};
    for (int n = 2; n <= 64; n *= 2)
        for (int k = 0; k < 7; k++) {
            const char *lane = lanes[k], *t = F(0, "Vec%dx%s", n, lane), *pair = F(1, "%s %s", t, t);
            const char *bits = F(2, "Vec%dxInt1", n);
            add(LANE, lane, F(3, "%s Int32", t), "extractelement_%s_Int32", t);
            add(LANE, t, F(3, "%s %s Int32", t, lane), "insertelement_%s_%s_Int32", t, lane);
            add(CONSTANT, t, F(3, "%s Vec%dx%s Vec%dxInt32", t, n, lane, n), "shufflevector_%s_Vec%dxInt32", t, n);
            if (k >= 4) {
                for (int op = 0; op < 6; op++) add(ANY, bits, pair, "fcmp_%s_%s", fp_compare[op], t);
                continue;
            }
            for (int op = 0; op < 6; op++) add(ANY, t, pair, "%s_%s", plain[op], t);
            for (int op = 0; op < 10; op++) add(ANY, bits, pair, "cmp_%s_%s", compare[op], t);
            add(ANY, t, bits, "sext_%s_%s", bits, t);
        }
}

static void atomics(void) {
    static const char *const orders[] = {"monotonic", "acquire", "release", "acqrel", "seqcst"};
    static const char *const ops[] = {"add", "sub", "and", "or", "xor", "xchg", "max", "min", "umax", "umin"};
    static const char *const swaps[] = {"acqrel_acquire", "acquire_monotonic", "monotonic_monotonic", "release_monotonic",
                                        "seqcst_seqcst", "seqcst_acquire", "acqrel_monotonic", "acquire_acquire"};
    for (int k = 0; k < 5; k++) {
        const char *t = ints[k];
        for (int order = 0; order < 5; order++) {
            for (int op = 0; op < 10; op++)
                add(MEMORY, t, F(0, "RawPointer %s", t), "atomicrmw_%s_%s_%s", ops[op], orders[order], t);
            if (order != 2 && order != 3) add(MEMORY, t, "RawPointer", "atomicload_%s_%s", orders[order], t);
            if (order != 1 && order != 3) add(MEMORY, "", F(0, "RawPointer %s", t), "atomicstore_%s_%s", orders[order], t);
        }
        for (int op = 0; op < 8; op++)
            add(MEMORY, F(1, "%s Int1", t), F(0, "RawPointer %s %s", t, t), "cmpxchg_%s_%s", swaps[op], t);
        if (k < 4) add(MEMORY, t, "RawPointer", "atomicload_monotonic_volatile_%s", t);
    }
    for (int order = 1; order < 5; order++) add(ANY, "", "", "fence_%s", orders[order]);
    add(ANY, "", "", "fence_seqcst_singlethread");
    static const char *const weak[] = {"acqrel_acquire", "acqrel_monotonic", "acquire_acquire", "acquire_monotonic",
                                       "monotonic_monotonic", "release_monotonic", "seqcst_acquire", "seqcst_monotonic", "seqcst_seqcst"};
    static const char *const more[] = {"RawPointer", "Word", "FPIEEE16", "FPIEEE32", "FPIEEE64"};
    for (int k = 0; k < 5; k++) {
        const char *t = ints[k];
        for (int op = 0; op < 9; op++)
            add(MEMORY, F(1, "%s Int1", t), F(0, "RawPointer %s %s", t, t), "cmpxchg_%s_weak_%s", weak[op], t);
        add(MEMORY, F(1, "%s Int1", t), F(0, "RawPointer %s %s", t, t), "cmpxchg_seqcst_monotonic_%s", t);
        if (k < 4) add(MEMORY, "", F(0, "RawPointer %s", t), "atomicstore_monotonic_volatile_%s", t);
        t = more[k];
        add(MEMORY, t, "RawPointer", "atomicload_acquire_%s", t);
        add(MEMORY, t, "RawPointer", "atomicload_seqcst_%s", t);
        /* Not FPIEEE16: without optimization stock stores other bits than it was given, with -O the same as we do. */
        if (k != 2) add(MEMORY, "", F(0, "RawPointer %s", t), "atomicstore_seqcst_%s", t);
        if (k > 1) continue;
        add(MEMORY, F(1, "%s Int1", t), F(0, "RawPointer %s %s", t, t), "cmpxchg_seqcst_seqcst_%s", t);
        add(MEMORY, F(1, "%s Int1", t), F(0, "RawPointer %s %s", t, t), "cmpxchg_acqrel_acquire_%s", t);
        if (k) add(MEMORY, t, F(0, "RawPointer %s", t), "atomicrmw_xchg_acqrel_%s", t);
    }
}

static void of_type(Rule rule, const char *results, const char *operands, const char *name) {
    static const char *const types[][2] = {{"Int", "$sSiN"}, {"String", "$sSSN"}, {"Any", "$sypN"}, {"Bool", "$sSbN"}, {"Void", "$sytN"}};
    for (int k = 0; k < 6; k++) {
        if (rule == ARRAY && k % 5 && k != 4) continue;        /* others would need objects in memory */
        add(rule, results, operands, "%s", name);
        Case *c = &cases[case_count - 1];
        strcpy(c->type, types[k % 5][0]);
        strcpy(c->metadata, types[k % 5][1]);
        c->layout_known = k == 5;
    }
}

static void memory(void) {
    static const char *const arrays[] = {"copyArray", "takeArrayNoAlias", "takeArrayFrontToBack", "takeArrayBackToFront",
        "assignCopyArrayNoAlias", "assignCopyArrayFrontToBack", "assignCopyArrayBackToFront", "assignTakeArray"};
    add(COPY_BYTES, "", "RawPointer RawPointer Int64 Int1", "int_memcpy_RawPointer_RawPointer_Int64");
    add(COPY_BYTES, "", "RawPointer RawPointer Int64 Int1", "int_memmove_RawPointer_RawPointer_Int64");
    of_type(ANY, "Word", "", "sizeof");
    of_type(ANY, "Word", "", "strideof");
    of_type(ANY, "Word", "", "alignof");
    of_type(ANY, "Int1", "", "ispod");
    of_type(ANY, "Int1", "", "isbitwisetakable");
    for (int k = 0; k < 8; k++) of_type(ARRAY, "", "RawPointer RawPointer Word", arrays[k]);
    of_type(ARRAY, "", "RawPointer Word", "destroyArray");
    add(SAME, "Int1", "Any.Type Any.Type", "is_same_metatype");
    add(ANY, "Int32", "", "assert_configuration");
    add(ANY, "", "", "onFastPath");
    add(NIL, "Job", "NativeObject", "convertTaskToJob");
    add(OURS, "", "NativeObject", "willThrow");
    add(TO_BRIDGE_OBJECT, "AnyObject", "AnyObject", "COWBufferForReading");
    add(ANY, "Int1", "", "zeroInitializer");
    add(ANY, "Int128", "", "zeroInitializer");
    add(ANY, "FPIEEE32", "", "zeroInitializer");
    add(ANY, "Vec3xInt32", "", "zeroInitializer");
    add(ANY, "Vec64xInt64", "", "zeroInitializer");
    add(BRIDGE, "Word", "BridgeObject", "castBitPatternFromBridgeObject");
    add(BRIDGE, "Int1 Int1", "BridgeObject", "classifyBridgeObject");
    add(BRIDGE, "AnyObject", "BridgeObject", "castReferenceFromBridgeObject");
    add(TO_BRIDGE_OBJECT, "BridgeObject", "AnyObject Word", "castToBridgeObject");
    add(BRIDGE, "BridgeObject", "Int64", "valueToBridgeObject");
    add(ALLOCATE, "RawPointer", "Word Word", "allocRaw");
    add(ALLOCATE, "", "RawPointer Word Word", "deallocRaw");
}

const Case *all_cases(int *count) {
    if (!cases) {
        integers();
        conversions();
        odd_widths();
        floats();
        vectors();
        atomics();
        memory();
    }
    *count = case_count;
    return cases;
}
