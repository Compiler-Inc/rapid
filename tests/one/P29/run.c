/* Generate Driver.swift and Calls.o in the current test directory.
 * A Swift caller drives both an identity under register pressure and a
 * short wrapper which constructs the same long call to a Swift definition. */
#include "../P27/ir_fixture.h"
#include <errno.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef enum {
    BIT, U8, U16, U32, U64, I64, F16, F32, F64, U128, V2, V4, OPT16, OPT64, KINDS
} Kind;

static const struct {
    const char *swift, *builtin;
    uint32_t width;
} types[KINDS] = {
    [BIT] = {"Bool", "Int1", 1}, [U8] = {"UInt8", "Int8", 1},
    [U16] = {"UInt16", "Int16", 2}, [U32] = {"UInt32", "Int32", 4},
    [U64] = {"UInt64", "Int64", 8}, [I64] = {"Int64", "Int64", 8},
    [F16] = {"Float16", "FPIEEE16", 2}, [F32] = {"Float", "FPIEEE32", 4},
    [F64] = {"Double", "FPIEEE64", 8}, [U128] = {"UInt128", "Int128", 16},
    [V2] = {"SIMD2<Float>", "Vec2xFPIEEE32", 8}, [V4] = {"SIMD4<Float>", "Vec4xFPIEEE32", 16},
    [OPT16] = {"UInt16?", "Int16", 2}, [OPT64] = {"Double?", "FPIEEE64", 8}
};

typedef struct {
    unsigned integers, floats, count;
    Kind fields[9]; /* one field denotes the scalar itself */
} Sample;

static const Sample scalars[] = {
    {8, 1, 1, {BIT}}, {9, 1, 1, {U8}}, {7, 2, 1, {U16}}, {8, 0, 1, {U32}},
    {3, 0, 1, {U64}}, {9, 9, 1, {I64}}, {0, 7, 1, {F16}}, {9, 8, 1, {F16}},
    {2, 8, 1, {F32}}, {9, 9, 1, {F64}}, {1, 0, 1, {U128}}, {7, 1, 1, {U128}},
    {2, 8, 1, {V2}}, {1, 7, 1, {V4}}, {9, 9, 1, {V4}},
    {8, 1, 1, {OPT16}}, {7, 1, 1, {OPT64}}
};

static const Sample records[] = {
    {9, 9, 6, {V4, V4, V4, V4, V4, U8}}, /* indirect with a byte past the copy loop */
    {7, 7, 4, {U16, F64, U8, F32}},       /* split across both banks and the stack */
    {7, 0, 3, {U8, U8, U8}}, {8, 1, 2, {U32, U8}},
    {1, 8, 2, {U32, U16}}, {2, 2, 2, {U32, OPT16}},
    {8, 7, 4, {F16, F16, U8, U16}}, {7, 8, 3, {U128, V4, U16}},
    {0, 0, 3, {OPT64, OPT16, F32}}, {6, 7, 4, {F64, F64, F64, F64}}
};

static unsigned roll(uint32_t *seed, unsigned limit) {
    *seed = *seed * 1664525u + 1013904223u;
    return (unsigned)(((uint64_t)*seed * limit) >> 32);
}

static Sample random_record(uint32_t *seed) {
    /* Keep halves in the explicit cases above. A following rounded integer
     * lane can otherwise overlap a half, an unsupported layout. */
    static const Kind pool[] = {U8, U16, U32, U64, I64, F32, F64, U128, V2, V4, OPT16, OPT64};
    Sample s = {0};
    s.integers = roll(seed, 11);
    s.floats = roll(seed, 11);
    s.count = 2 + roll(seed, COUNT(s.fields) - 1);
    for (unsigned i = 0; i < s.count; ++i) s.fields[i] = pool[roll(seed, COUNT(pool))];
    return s;
}

static const Ty *layout(OneCx *cx, FILE *out, const Sample *s, const char *name) {
    const Ty *fields[COUNT(s->fields)];
    uint32_t offsets[COUNT(s->fields)], size = 0, align = 1;
    if (s->count > 1) fprintf(out, "public struct %s {\n", name);
    for (unsigned i = 0; i < s->count; ++i) {
        Kind k = s->fields[i];
        uint32_t w = types[k].width;
        const Ty *t = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(types[k].builtin)},
                              fx_fixed(w, w));
        bool optional = k == OPT16 || k == OPT64;
        fields[i] = optional ? fx_enum(cx, t, 2, w + 1, w) : t;
        if (s->count == 1) return fields[i];
        fprintf(out, "    let f%u: %s\n", i, types[k].swift);
        if (w > align) align = w;
        offsets[i] = (size + w - 1) & ~(w - 1);
        size = offsets[i] + w + optional;
    }
    fputs("}\n", out);
    Dcl *d = fx_decl(cx, DCL_STRUCT, name, 0, NULL);
    return fx_record(cx, d, NULL, 0, fields, offsets, s->count, size, align);
}

static const char *filler(Arena *a, unsigned i, bool fp) {
    return fp ? one_printf(a, "-%u.25", 300 + i) : one_printf(a, "107000000000000000%02u", i);
}

static IrValue *constant(IrBlock *bb, const Ty *type, unsigned i, bool fp) {
    IrInst *inst = append(bb, fp ? IR_FLOAT_LITERAL_OP : IR_INTEGER_LITERAL_OP, NULL, 0);
    inst->at.ty = type;
    if (fp) {
        double number = -300.25 - i;
        memcpy(&inst->at.number, &number, sizeof(number));
    } else inst->at.text = sv_from_cstr(filler(bb->func->module->cx->arena, i, false));
    return value(bb, type, inst);
}

static void emit_ir(IrModule *m, unsigned id, const Sample *s, const Ty *ty) {
    OneCx *cx = m->cx;
    Arena *a = cx->arena;
    unsigned n = s->integers + s->floats;
    IrSlotTy *params = ONE_NEW_N(a, IrSlotTy, n + 2);
    const Ty *integer = ty_builtin(cx, "Int64"), *real = ty_builtin(cx, "FPIEEE64");
    for (unsigned j = 0; j < n; ++j)
        params[j] = (IrSlotTy){.ty = j < s->integers ? integer : real, .conv = IR_IN_TRIVIAL};
    params[n] = (IrSlotTy){.ty = ty, .conv = IR_IN_TRIVIAL};
    params[n + 1] = (IrSlotTy){.ty = ty_builtin(cx, "Int1"), .conv = IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = ty, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_THIN, .params = params, .param_count = n + 2,
                 .results = &result, .result_count = 1};
    const IrSig *full = fx_sig(cx, &sig);
    const AbiCall *plan = abi_call(cx, full);
    CHECK(plan && plan->results.count == 1);
    if (id == COUNT(scalars)) CHECK(plan->results.indirect && plan->stack_size);
    if (plan->results.indirect) {
        const AbiArg *out = plan->args;
        CHECK(out->kind == ABI_ARG_RESULT_ADDRESS && out->count == 1);
        CHECK(out->spots[0].where == ABI_X && out->spots[0].reg == 8);
    }

    IrBlock *entry = function(m, one_printf(a, "echo%u", id), full);
    append(entry, IR_RETURN_OP, &entry->params.items[n], 1);

    IrFunc *host = ONE_NEW(a, IrFunc);
    *host = (IrFunc){.module = m, .id = m->funcs.count, .symbol = one_printf(a, "host%u", id),
                     .sig = full, .is_declaration = true, .linkage = IR_EXTERNAL};
    *ONE_PUSH(a, &m->funcs) = host;
    sig.params = params + n;
    sig.param_count = 2;
    IrBlock *bb = function(m, one_printf(a, "relay%u", id), fx_sig(cx, &sig));
    IrValue **args = ONE_NEW_N(a, IrValue *, n + 2);
    for (unsigned j = 0; j < n; ++j)
        args[j] = constant(bb, params[j].ty, j, j >= s->integers);
    args[n] = bb->params.items[0];
    args[n + 1] = bb->params.items[1];
    IrValue *result_value = call(bb, host, args);
    append(bb, IR_RETURN_OP, &result_value, 1);
}

/* Distinct lane values expose byte or lane permutations. The second input
 * flips every optional tag and changes both halves of the wide integers. */
static void initializer(FILE *out, const Sample *s, const char *name, bool alternate) {
    if (s->count > 1) fprintf(out, "%s(", name);
    for (unsigned i = 0; i < s->count; ++i) {
        unsigned n = (alternate ? 73 : 11) + i;
        if (s->count > 1) fprintf(out, "%sf%u: ", i ? ", " : "", i);
        Kind k = s->fields[i];
        if (alternate && (k == OPT16 || k == OPT64)) {
            fputs("nil", out);
            continue;
        }
        switch (k) {
        case BIT: fputs(alternate ? "false" : "true", out); break;
        case U8: fprintf(out, "%u", 128 + n); break;
        case U16: case OPT16: fprintf(out, "%u", 41000 + n); break;
        case U32: fprintf(out, "0xbadc%04x", n); break;
        case U64: fprintf(out, "0xfedcba98%08x", n); break;
        case I64: fprintf(out, "-0x71020304%08x", n); break;
        case F16: case F32: case F64: case OPT64: fprintf(out, "-%u.25", n); break;
        case U128: fprintf(out, "0x93456789%08x_fedcba98%08x", n, n + 1); break;
        case V2: fprintf(out, ".init(%u.25, -%u.5)", n, n + 1); break;
        case V4: fprintf(out, ".init(%u.25, -%u.5, %u.75, -%u)", n, n + 1, n + 2, n + 3); break;
        case KINDS: CHECK(false);
        }
    }
    if (s->count > 1) fputc(')', out);
}

static void sample(IrModule *m, FILE *out, unsigned id, const Sample *s) {
    Arena *a = m->cx->arena;
    const char *name = s->count == 1 ? types[s->fields[0]].swift : one_printf(a, "Value%u", id);
    const Ty *ty = layout(m->cx, out, s, name);
    const TlInfo *info = tl_info(m->cx, ty, NULL);
    CHECK(info && info->fixed);
    emit_ir(m, id, s, ty);

    fprintf(out, "private func sample%u(_ alternate: Bool) -> %s {\n    if alternate { return ", id, name);
    initializer(out, s, name, true);
    fputs(" }\n    return ", out);
    initializer(out, s, name, false);
    fprintf(out, "\n}\nprivate func same%u(_ a: %s, _ b: %s) {\n", id, name, name);
    if (s->count == 1) fputs("    expect(a, b)\n", out);
    else for (unsigned i = 0; i < s->count; ++i)
        fprintf(out, "    expect(a.f%u, b.f%u)\n", i, i);
    fputs("}\n", out);

    OneText signature = {.arena = a}, actual = {.arena = a};
    unsigned n = s->integers + s->floats;
    for (unsigned j = 0; j < n; ++j) {
        bool fp = j >= s->integers;
        one_text(&signature, "_ p%u: %s, ", j, fp ? "Double" : "UInt64");
        one_text(&actual, "%s, ", filler(a, j, fp));
    }
    const char *short_form = one_printf(a, "_ v: %s, _ alternate: Bool) -> %s", name, name);
    one_text(&signature, "%s", short_form);
    one_text(&actual, "original, alternate");
    fprintf(out, "@_silgen_name(\"echo%u\") func echo%u(%s\n", id, id, signature.items);
    fprintf(out, "@_silgen_name(\"relay%u\") func relay%u(%s\n", id, id, short_form);
    fprintf(out, "@_silgen_name(\"host%u\") public func host%u(%s {\n", id, id, signature.items);
    for (unsigned j = 0; j < n; ++j)
        fprintf(out, "    expect(p%u, %s)\n", j, filler(a, j, j >= s->integers));
    /* A distinct return makes a missing host call observable. */
    fprintf(out, "    same%u(v, sample%u(alternate))\n    return sample%u(!alternate)\n}\n", id, id, id);
    fprintf(out, "private func run%u() {\n    expect(MemoryLayout<%s>.size, %u)\n", id, name, info->size);
    fprintf(out, "    expect(MemoryLayout<%s>.alignment, %u)\n", name, info->align);
    fprintf(out, "    for alternate in [false, true] {\n        let original = sample%u(alternate)\n", id);
    fprintf(out, "        same%u(echo%u(%s), original)\n", id, id, actual.items);
    fprintf(out, "        same%u(relay%u(original, alternate), sample%u(!alternate))\n    }\n}\n\n", id, id, id);
}

static bool generate(IrModule *m, unsigned seed, unsigned count) {
    FILE *out = fopen("Driver.swift", "w");
    if (!out) return false;
    fprintf(out, "// Reproduce with --native-only %u %u\n", seed, count);
    fputs("@inline(never) private func expect<T: Equatable>(_ a: T, _ b: T, _ line: UInt = #line) {\n"
          "    precondition(a == b, line: line)\n}\n\n", out);
    uint32_t state = seed;
    unsigned id = 0;
    for (unsigned i = 0; i < COUNT(scalars); ++i) sample(m, out, id++, &scalars[i]);
    for (unsigned i = 0; i < count; ++i) {
        Sample s = i < COUNT(records) ? records[i] : random_record(&state);
        sample(m, out, id++, &s);
    }
    fputs("@main enum Runner {\n    static func main() {\n", out);
    for (unsigned i = 0; i < id; ++i) fprintf(out, "        run%u()\n", i);
    fprintf(out, "        print(\"P29 seed %u passed %u bidirectional ABI probes\")\n    }\n}\n", seed, id);
    bool ok = !ferror(out);
    return !fclose(out) && ok;
}

static bool write_object(IrModule *m) {
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cg);
    cg_mod_init(cg, "Probes");
    EmModule *em = em_module_new(m->cx, m, cg);
    bool ok = em != NULL;
    for (uint32_t i = 0; ok && i < m->funcs.count; ++i) {
        ok = em_function(em, m->funcs.items[i]);
        arena_reset(m->cx->scratch);
    }
    ok = ok && em_finish(em) && !m->cx->refusals.count && cg_mod_write_obj(cg, "Calls.o", CG_PLAT_MACOS);
    for (uint32_t i = 0; i < m->cx->refusals.count; ++i) {
        const OneRefusal *r = &m->cx->refusals.items[i];
        fprintf(stderr, "%s %s %s\n", r->symbol ? r->symbol : "module", r->place, r->text);
    }
    cg_mod_free(cg);
    free(cg);
    return ok;
}

static bool number(const char *arg, unsigned *out) {
    errno = 0;
    char *end;
    unsigned long n = strtoul(arg, &end, 0);
    if (errno || end == arg || *end || n > UINT32_MAX) return false;
    *out = (unsigned)n;
    return true;
}

int main(int argc, char **argv) {
    unsigned seed = 20261228, count = 40;
    if (argc < 2 || argc > 4 || strcmp(argv[1], "--native-only") ||
        (argc >= 3 && !number(argv[2], &seed)) || (argc >= 4 && !number(argv[3], &count)) ||
        !count || count > UINT32_MAX / 3 - COUNT(scalars)) {
        fprintf(stderr, "usage: run --native-only [seed [record-count]]\n");
        return 2;
    }
    OneCx *cx = one_test_cx("Probes");
    IrModule m = {.cx = cx};
    bool ok = generate(&m, seed, count) && write_object(&m);
    if (!ok) fprintf(stderr, "P29 generation failed for seed %u and %u records\n", seed, count);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
