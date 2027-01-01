/* Build a pair of native functions from the computed plan. Swift writes
 * the input and checks each field received in both directions. The only
 * prescribed locations here are scratch registers and the frame itself. */
#include "fixture.h"
#include <errno.h>

typedef struct {
    const char *swift, *builtin;
    uint32_t size;
    bool optional, vector;
} Scalar;

static const Scalar choices[] = {
    {"UInt8", "Int8", 1, false, false}, {"UInt16", "Int16", 2, false, false},
    {"UInt32", "Int32", 4, false, false}, {"UInt64", "Int64", 8, false, false},
    {"Float16", "FPIEEE16", 2, false, false}, {"Float", "FPIEEE32", 4, false, false},
    {"Double", "FPIEEE64", 8, false, false}, {"UInt128", "Int128", 16, false, false},
    {"UInt16?", "Int16", 2, true, false}, {"Double?", "FPIEEE64", 8, true, false},
    {"SIMD2<Float>", "Vec2xFPIEEE32", 8, false, true},
    {"SIMD4<Float>", "Vec4xFPIEEE32", 16, false, true}
};

static uint32_t seed;
static uint32_t roll(uint32_t limit) {
    seed = seed * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)seed * limit) >> 32);
}

static void copy(FILE *a, unsigned to, unsigned pos, unsigned from, unsigned offset, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        fprintf(a, "ldrb w11, [x%u,#%u]\nstrb w11, [x%u,#%u]\n", from, offset + i, to, pos + i);
}

static void word(FILE *a, unsigned reg, AbiSpot spot) {
    if (spot.where == ABI_STACK) fprintf(a, "ldr x%u, [x10,#%u]\n", reg, spot.offset);
    else {
        CHECK(spot.where == ABI_X);
        fprintf(a, "mov x%u, x%u\n", reg, spot.reg);
    }
}

static void input(FILE *a, unsigned id, const AbiCall *call, uint32_t index, uint32_t size) {
    CHECK(call && call->arg_count == index + 2 && call->results.piece_count == 1);
    const AbiArg *value = call->args + index;
    fprintf(a, ".globl _input%u\n_input%u:\nmov x10, sp\nsub sp, sp, #16\nmov x12, sp\n", id, id);
    word(a, 13, call->args[0].spots[0]);
    word(a, 14, call->args[index + 1].spots[0]);
    if (value->temporary) {
        word(a, 9, value->spots[0]);
        copy(a, 13, 0, 9, 0, size);
    } else {
        for (uint32_t i = 0; i < value->count; ++i) {
            AbiPiece p = value->pieces[i];
            AbiSpot s = value->spots[i];
            CHECK(p.offset + p.size <= size);
            if (s.where == ABI_STACK) {
                copy(a, 13, p.offset, 10, s.offset, p.size);
                continue;
            }
            if (s.where == ABI_D) fprintf(a, "str q%u, [sp]\n", s.reg);
            else if (p.cls == ABI_PAIR) fprintf(a, "stp x%u, x%u, [sp]\n", s.reg, s.reg + 1);
            else fprintf(a, "str x%u, [sp]\n", s.reg);
            copy(a, 13, p.offset, 12, 0, p.size);
        }
    }
    fprintf(a, "mov x%u, x14\nadd sp, sp, #16\nret\n", call->results.spots[0].reg);
}

static void output(FILE *a, unsigned id, const AbiCall *call, uint32_t size) {
    CHECK(call && call->arg_count == (call->results.indirect ? 2u : 1u));
    fprintf(a, ".globl _output%u\n_output%u:\nmov x10, sp\n", id, id);
    word(a, 9, call->args[call->arg_count - 1].spots[0]);
    const AbiResults *r = &call->results;
    CHECK(r->size == size);
    if (r->indirect) {
        CHECK(call->args[0].kind == ABI_ARG_RESULT_ADDRESS);
        word(a, 13, call->args[0].spots[0]);
        copy(a, 13, 0, 9, 0, size);
    } else {
        fputs("sub sp, sp, #16\nmov x12, sp\n", a);
        for (uint32_t i = 0; i < r->piece_count; ++i) {
            AbiPiece p = r->pieces[i];
            AbiSpot s = r->spots[i];
            CHECK(s.where != ABI_STACK && p.offset + p.size <= size);
            fputs("stp xzr, xzr, [sp]\n", a);
            copy(a, 12, 0, 9, p.offset, p.size);
            if (s.where == ABI_D) fprintf(a, "ldr q%u, [sp]\n", s.reg);
            else if (p.cls == ABI_PAIR) fprintf(a, "ldp x%u, x%u, [sp]\n", s.reg, s.reg + 1);
            else fprintf(a, "ldr x%u, [sp]\n", s.reg);
        }
        fputs("add sp, sp, #16\n", a);
    }
    fputs("ret\n", a);
}

static void init(FILE *s, unsigned id, const Scalar *const *types, unsigned n, bool nonzero) {
    fprintf(s, "Value%u(", id);
    for (unsigned i = 0; i < n; ++i) {
        const Scalar *t = types[i];
        fprintf(s, "%sf%u: ", i ? ", " : "", i);
        if (t->vector) fputs(".init(repeating: ", s);
        if (t->optional && !nonzero) fputs("nil", s);
        else fprintf(s, "%u", nonzero ? i + 41 : 0);
        if (t->vector) fputc(')', s);
    }
    fputc(')', s);
}

static bool sample(OneCx *cx, FILE *s, FILE *a, unsigned id) {
    unsigned n = 1 + roll(9);
    const Scalar **types = ONE_NEW_N(cx->arena, const Scalar *, n);
    const Ty **fields = ONE_NEW_N(cx->arena, const Ty *, n);
    uint32_t *offsets = ONE_NEW_N(cx->arena, uint32_t, n);
    uint32_t size = 0, alignment = 1;
    for (unsigned i = 0; i < n; ++i) {
        const Scalar *t = &choices[roll(sizeof(choices) / sizeof(choices[0]))];
        uint32_t align = t->size;
        types[i] = t;
        if (align > alignment) alignment = align;
        offsets[i] = (size + align - 1) & ~(align - 1);
        size = offsets[i] + t->size + t->optional;
        fields[i] = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(t->builtin)},
                            fx_fixed(t->size, align));
        if (t->optional) fields[i] = fx_enum(cx, fields[i], 2, t->size + 1, align);
    }
    Dcl *d = fx_decl(cx, DCL_STRUCT, "Value", 0, NULL);
    const Ty *value = fx_record(cx, d, NULL, 0, fields, offsets, n, size, alignment);
    uint32_t nx = roll(10), nd = roll(11), index = 1 + nx + nd;
    const AbiPiece *pieces;
    uint32_t count;
    if (!abi_explode(cx, value, NULL, &pieces, &count)) {
        /* Only a rounded word overlapping an earlier partial lane is
         * excluded. A refusal on an ordinary type is a test failure. */
        bool overlap = false;
        for (unsigned i = 0; i + 1 < n; ++i) {
            if (strcmp(types[i]->swift, "Float16") || offsets[i] % 8 ||
                offsets[i + 1] >= offsets[i] + 4) continue;
            for (unsigned j = i + 1; j < n && offsets[j] < offsets[i] + 8; ++j) {
                if (types[j]->builtin[0] != 'I') break;
                if (offsets[j] + types[j]->size + types[j]->optional > offsets[i] + 4)
                    overlap = true;
            }
        }
        CHECK(overlap);
        return false;
    }
    fprintf(s, "struct Value%u {\n", id);
    for (unsigned i = 0; i < n; ++i)
        fprintf(s, "    var f%u: %s\n", i, types[i]->swift);
    fputs("}\n", s);
    IrSlotTy *in = ONE_NEW_N(cx->arena, IrSlotTy, index + 2);
    in[0] = (IrSlotTy){.ty = ty_builtin(cx, "RawPointer"), .conv = IR_IN_TRIVIAL};
    const Ty *integer = ty_builtin(cx, "Int64"), *real = ty_builtin(cx, "FPIEEE64");
    fprintf(s, "@_silgen_name(\"input%u\") func testIn%u(_ dst: UnsafeMutableRawPointer", id, id);
    for (uint32_t j = 1; j < index; ++j) {
        fprintf(s, ", _ a%u: %s", j, j <= nx ? "UInt64" : "Double");
        in[j] = (IrSlotTy){.ty = j <= nx ? integer : real, .conv = IR_IN_TRIVIAL};
    }
    in[index] = (IrSlotTy){.ty = value, .conv = IR_IN_TRIVIAL};
    in[index + 1] = (IrSlotTy){.ty = integer, .conv = IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = integer, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_THIN, .params = in, .param_count = index + 2,
                 .results = &result, .result_count = 1};
    const AbiCall *incoming = abi_call(cx, fx_sig(cx, &sig));
    input(a, id, incoming, index, size);
    sig.param_count = 1;
    result.ty = value;
    output(a, id, abi_call(cx, fx_sig(cx, &sig)), size);

    fprintf(s, ", _ v: Value%u, _ last: UInt64) -> UInt64\n", id);
    fprintf(s, "@_silgen_name(\"output%u\") func testOut%u(_ source: UnsafeRawPointer) -> Value%u\n",
            id, id, id);
    fprintf(s, "func run%u() {\n    precondition(MemoryLayout<Value%u>.size == %u)\n", id, id, size);
    fputs("    var original = ", s);
    init(s, id, types, n, true);
    fputs("\n    var copy = ", s);
    init(s, id, types, n, false);
    fprintf(s, "\n    withUnsafeMutableBytes(of: &copy) { buffer in\n"
               "        precondition(testIn%u(buffer.baseAddress!", id);
    for (uint32_t j = 1; j < index; ++j) fprintf(s, ", %u", j);
    fprintf(s, ", original, 9231) == 9231)\n    }\n"
               "    let result = withUnsafeBytes(of: &original) { testOut%u($0.baseAddress!) }\n", id);
    for (unsigned i = 0; i < n; ++i)
        fprintf(s, "    precondition(copy.f%u == original.f%u && result.f%u == original.f%u)\n", i,i,i,i);
    fputs("}\n", s);
    return true;
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    char *end;
    unsigned long n = strtoul(argv[1], &end, 10);
    if (errno || *end || n > UINT32_MAX) return 2;
    seed = (uint32_t)n;
    n = strtoul(argv[2], &end, 10);
    if (errno || *end || !n || n > UINT32_MAX) return 2;
    FILE *s = fopen("Driver.swift", "w"), *a = fopen("Calls.s", "w");
    CHECK(s && a);
    fputs(".text\n.p2align 2\n", a);
    Arena arena, scratch;
    arena_init(&arena, 32768);
    arena_init(&scratch, 8192);
    OneModule module = {.arena = &arena};
    OneCx cx = {.arena = &arena, .scratch = &scratch, .module = &module};
    unsigned excluded = 0;
    for (unsigned i = 0; i < n;) {
        if (sample(&cx, s, a, i)) ++i;
        else ++excluded;
        arena_reset(&scratch);
    }
    if (excluded) fprintf(stderr, "%u overlapping layouts refused\n", excluded);
    fputs("@main enum Runner { static func main() {\n", s);
    for (unsigned i = 0; i < n; ++i) fprintf(s, "    run%u()\n", i);
    fprintf(s, "    print(\"%lu generated argument and result pairs passed\")\n} }\n", n);
    CHECK(!fclose(s) && !fclose(a));
    arena_free(&scratch);
    arena_free(&arena);
    return 0;
}
