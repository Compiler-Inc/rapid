#include "../compiler/async_completion.h"
#include "../compiler/async_task.h"
#include <assert.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>

/* Differential tests of async signatures, calls, closures and thunks. Swift calls our
 * functions and they call Swift, so each signature is checked from both sides.
 *
 *   test_ext_async_call                    run everything
 *   test_ext_async_call signatures1 dispatch    run some parts
 *   test_ext_async_call --emit-only        leave the objects and clients behind */

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* ---- Types ---- */

typedef struct {
    const char *swift, *name;   /* spelling, and suffix of the mk_ and sh_ functions */
    const char *metadata;       /* accessor, or symbol if it starts with '=' */
    CgAbiType abi;
    AfLanes lanes;
    bool explicit_lanes, indirect;
} Type;

enum { T_INT, T_INT8, T_INT16, T_INT32, T_BOOL, T_FLOAT, T_DOUBLE, T_STRING, T_OBJ, T_ARRAY, T_OPT, T_S3,
       T_SM, T_SF, T_S2, T_S5, T_V3, T_EN, T_ANY, T_FN, T_EMPTY, T_WIDE, T_SIMD, T_HALF, T_WEAK,
       T_ERRORS, T_E1 = T_ERRORS, T_E2, T_ED, T_E5, T_EE, NTYPES, T_GENERIC = NTYPES };
static Type types[NTYPES];

static CgAbiType prim(CgAbiKind k) { return cg_abi_type_prim(k); }

static CgAbiType structure(const CgAbiKind *kinds, int n) {
    CgAbiType fields[8];
    for (int i = 0; i < n; ++i) fields[i] = prim(kinds[i]);
    CgAbiLayout l;
    cg_abi_layout_struct(fields, n, &l);
    return cg_abi_type_struct_val(&l);
}
#define STRUCT(...) structure((const CgAbiKind[]){ __VA_ARGS__ }, \
                              (int)(sizeof((CgAbiKind[]){ __VA_ARGS__ }) / sizeof(CgAbiKind)))

static void lanes(Type *t, const char *text) {
    /* "i8@0 f4@8": kind, size, offset */
    int offset, size, used;
    char kind;
    while (sscanf(text, " %c%d@%d%n", &kind, &size, &offset, &used) == 3) {
        af_lanes_add(&t->lanes, (uint32_t)offset, (uint32_t)size, kind == 'f');
        text += used;
    }
    CHECK(af_lanes_finish(&t->lanes));
    t->explicit_lanes = true;
}

static CgAbiType opaque(uint32_t size, uint32_t align) {
    CgAbiLayout l = { .size = size, .stride = size, .align = align };
    return cg_abi_type_struct_val(&l);
}

static void make_types(void) {
    static const struct { int at; const char *swift, *name, *meta; CgAbiKind kind; } simple[] = {
        { T_INT, "Int", "Int", "=_$sSiN", CG_ABI_INT },
        { T_INT8, "Int8", "Int8", "=_$ss4Int8VN", CG_ABI_INT8 },
        { T_INT16, "Int16", "Int16", "=_$ss5Int16VN", CG_ABI_INT16 },
        { T_INT32, "Int32", "Int32", "=_$ss5Int32VN", CG_ABI_INT32 },
        { T_BOOL, "Bool", "Bool", "=_$sSbN", CG_ABI_BOOL },
        { T_FLOAT, "Float", "Float", "=_$sSfN", CG_ABI_FLOAT },
        { T_DOUBLE, "Double", "Double", "=_$sSdN", CG_ABI_DOUBLE },
        { T_STRING, "String", "String", "=_$sSSN", CG_ABI_STRING },
        { T_OBJ, "Obj", "Obj", "_$s6Client3ObjCMa", CG_ABI_CLASS },
        { T_ARRAY, "[Int]", "Array", NULL, CG_ABI_ARRAY },
        { T_ANY, "Any", "Any", "_af_any", CG_ABI_ANY },
        { T_FN, "@Sendable (Int) -> Int", "Fn", NULL, CG_ABI_CLOSURE },
    };
    for (size_t i = 0; i < sizeof(simple) / sizeof(simple[0]); ++i) {
        Type *t = &types[simple[i].at];
        t->swift = simple[i].swift;
        t->name = simple[i].name;
        t->metadata = simple[i].meta;
        t->abi = prim(simple[i].kind);
    }
#define T(index, text, accessor, value) \
    types[index].swift = text; types[index].name = text; types[index].metadata = accessor; types[index].abi = value
    T(T_S3, "S3", "_$s6Client2S3VMa", STRUCT(CG_ABI_INT8, CG_ABI_INT16, CG_ABI_INT32));
    lanes(&types[T_S3], "i1@0 i2@2 i4@4");
    T(T_SM, "SM", "_$s6Client2SMVMa", STRUCT(CG_ABI_INT, CG_ABI_DOUBLE, CG_ABI_FLOAT));
    lanes(&types[T_SM], "i8@0 f8@8 f4@16");
    T(T_SF, "SF", "_$s6Client2SFVMa", STRUCT(CG_ABI_FLOAT, CG_ABI_INT8, CG_ABI_INT8, CG_ABI_DOUBLE));
    lanes(&types[T_SF], "f4@0 i1@4 i1@5 f8@8");
    T(T_S2, "S2", "_$s6Client2S2VMa", STRUCT(CG_ABI_STRING, CG_ABI_INT));
    lanes(&types[T_S2], "i8@0 i8@8 i8@16");
    T(T_S5, "S5", "_$s6Client2S5VMa", STRUCT(CG_ABI_STRING, CG_ABI_CLASS, CG_ABI_INT, CG_ABI_INT));
    lanes(&types[T_S5], "i8@0 i8@8 i8@16 i8@24 i8@32");
    T(T_V3, "V3", "_$s6Client2V3VMa", STRUCT(CG_ABI_FLOAT, CG_ABI_FLOAT, CG_ABI_FLOAT));
    lanes(&types[T_V3], "f4@0 f4@4 f4@8");
    CgAbiEnumCase cases[2] = { { true, prim(CG_ABI_STRING) }, { true, prim(CG_ABI_INT) } };
    CgAbiLayout l;
    cg_abi_layout_enum(cases, 2, &l);
    CHECK(l.size == 17);
    T(T_EN, "EN", "_$s6Client2ENOMa", cg_abi_type_enum_val(&l));
    lanes(&types[T_EN], "i8@0 i8@8 i1@16");
    CgAbiType d = prim(CG_ABI_DOUBLE);
    cg_abi_layout_optional(&d, &l);
    CHECK(l.size == 9);
    T(T_OPT, "Double?", NULL, cg_abi_type_enum_val(&l));
    types[T_OPT].name = "Opt";
    lanes(&types[T_OPT], "i8@0 i1@8");
    T(T_EMPTY, "Empty", "_$s6Client5EmptyVMa", opaque(0, 1));
    types[T_EMPTY].explicit_lanes = true;
    T(T_WIDE, "Int128", "=_$ss6Int128VN", opaque(16, 16));
    lanes(&types[T_WIDE], "i16@0");
    T(T_SIMD, "SIMD4<Float>", NULL, opaque(16, 16));
    types[T_SIMD].name = "Simd";
    lanes(&types[T_SIMD], "f16@0");
    T(T_HALF, "Float16", "=_$ss7Float16VN", opaque(2, 2));
    lanes(&types[T_HALF], "f2@0");
    /* Address-only and not movable bit by bit. */
    CgAbiLayout weak = { .size = 16, .stride = 16, .align = 8, .is_nontrivial = true, .is_non_bitwise_takable = true };
    T(T_WEAK, "Weak", "_$s6Client4WeakVMa", cg_abi_type_struct_val(&weak));
    types[T_WEAK].indirect = true;
    T(T_E1, "E1", "_$s6Client2E1VMa", STRUCT(CG_ABI_INT));
    lanes(&types[T_E1], "i8@0");
    T(T_E2, "E2", "_$s6Client2E2VMa", STRUCT(CG_ABI_STRING, CG_ABI_INT));
    lanes(&types[T_E2], "i8@0 i8@8 i8@16");
    T(T_ED, "ED", "_$s6Client2EDVMa", STRUCT(CG_ABI_DOUBLE));
    lanes(&types[T_ED], "f8@0");
    T(T_E5, "E5", "_$s6Client2E5VMa", STRUCT(CG_ABI_STRING, CG_ABI_INT, CG_ABI_INT, CG_ABI_INT));
    lanes(&types[T_E5], "i8@0 i8@8 i8@16 i8@24 i8@32");
    T(T_EE, "EE", "_$s6Client2EEOMa", opaque(1, 1));
    lanes(&types[T_EE], "i1@0");
#undef T
}

static AfSlotType slot_type(int type, bool derive) {
    AfSlotType s = {0};
    if (type == T_GENERIC) { s.indirect = true; return s; }
    const Type *t = &types[type];
    s.type.abi = &t->abi;
    if (t->metadata) {
        bool symbol = t->metadata[0] == '=';
        s.type.meta = (AfMeta){ .kind = symbol ? AF_META_SYMBOL : AF_META_ACCESSOR, .symbol = t->metadata + symbol };
    }
    if (t->explicit_lanes && !derive) s.lanes = &t->lanes;
    s.indirect = t->indirect;
    return s;
}

/* ---- Random signatures ---- */

enum { MAX_PARAMS = 14, MAX_RESULTS = 6, PER_PART = 40, SIGNATURE_PARTS = 5 };

typedef struct {
    int id, nparams, nresults, self;    /* self: a type, or -1 */
    int params[MAX_PARAMS], results[MAX_RESULTS];
    bool owned[2][MAX_PARAMS];          /* by our function, by the Swift function */
    bool generic, sync;                 /* <T: Q, U>, and a synchronous Swift function */
    int error[2];                       /* 0 none, 1 any Error, otherwise a type */
} Signature;

static uint32_t rng;
static uint32_t rnd(uint32_t n) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng % n;
}

static void make_signature(Signature *s, int id) {
    memset(s, 0, sizeof(*s));
    s->id = id;
    rng = 2463534242u ^ (uint32_t)(id * 7919);
    for (int i = 0; i < 8; ++i) rnd(2);
    s->sync = rnd(3) == 0;
    /* 16-byte integers only where they stay in registers, see test_refusals. */
    s->generic = rnd(3) == 0;
    s->nparams = (int)rnd(rnd(2) ? MAX_PARAMS : 4);
    s->nresults = (int)rnd(rnd(3) ? 3 : MAX_RESULTS);
    int kinds = T_ERRORS + (s->generic ? 4 : 0);
    for (int i = 0; i < s->nparams; ++i) {
        int k = (int)rnd((uint32_t)kinds);
        if (k == T_WIDE && i) k = T_INT8;
        s->params[i] = k < T_ERRORS ? k : T_GENERIC;
        s->owned[0][i] = rnd(4) == 0;
        s->owned[1][i] = rnd(4) == 0;
        /* A copy or destruction of T would need its metadata in the thunk. */
        if (s->params[i] == T_GENERIC || s->params[i] == T_WEAK) s->owned[1][i] = s->owned[0][i];
    }
    bool half = false;
    for (int i = 0; i < s->nresults; ++i) {
        int k = (int)rnd((uint32_t)kinds);
        /* Optimized stock code loses small integers that share a word with a float
         * before them, so af_plan refuses that. */
        if (half && (k == T_INT8 || k == T_INT16 || k == T_INT32 || k == T_BOOL || k == T_S3)) k = T_INT;
        half |= k == T_HALF || k == T_FLOAT || k == T_V3 || k == T_SM;
        s->results[i] = k < T_ERRORS ? k : T_GENERIC;
    }
    if (s->generic) {           /* Swift insists that T is used */
        if (!s->nparams) s->nparams = 1;
        s->params[0] = T_GENERIC;
        s->owned[1][0] = s->owned[0][0];
    }
    static const int selves[] = { -1, -1, -1, T_OBJ, T_S3, T_S5, T_S2 };
    s->self = s->generic ? -1 : selves[rnd(7)];
    int e = (int)rnd(8);
    s->error[1] = e < 2 ? 0 : e == 2 ? 1 : T_ERRORS + e - 3;
    s->error[0] = s->error[1];
    if (s->error[1] != 1 && rnd(3) == 0) s->error[0] = 1;       /* widened */
}

static void declare(FILE *o, const Signature *s, int side);

static void emit_signature(AfModule *m, const Signature *s) {
    MeBuilder *me = &m->mod->me;
    AfPlan plans[2];
    for (int side = 0; side < 2; ++side) {
        AfSlotType params[MAX_PARAMS + 2], results[MAX_RESULTS];
        int n = 0;
        for (int i = 0; i < s->nparams; ++i) {
            /* Layouts without floating point parts or gaps say enough by themselves. */
            int k = s->params[i];
            bool plain = k == T_S3 || k == T_S2 || k == T_S5 || k == T_V3 || k == T_EN || k == T_OPT;
            params[n] = slot_type(k, i == 0 && plain);
            params[n++].owned = s->owned[side][i];
        }
        params[n++] = slot_type(T_INT, false);
        if (s->generic) params[n++] = slot_type(T_INT, false);      /* U.Type, a pointer */
        if (s->self >= 0) { params[n] = slot_type(s->self, false); params[n++].self = true; }
        for (int i = 0; i < s->nresults; ++i) results[i] = slot_type(s->results[i], false);
        AfSignature g = { .results = results, .nresults = s->nresults, .params = params, .nparams = n,
                          .ngenerics = s->generic ? 3 : 0, .synchronous = side && s->sync };
        int e = s->error[side];
        g.error = e == 0 ? AF_NO_ERROR : e == 1 ? AF_ANY_ERROR : AF_TYPED_ERROR;
        if (e > 1) g.error_type = slot_type(e, false);
        CHECK(af_plan(me, &g, &plans[side]) || (declare(stderr, s, side), fprintf(stderr, ": %s\n", me_error(me)), 0));
    }
    char symbol[32], callee[32], witness[64] = "";
    snprintf(symbol, sizeof(symbol), "_af_%d", s->id);
    snprintf(callee, sizeof(callee), "_cl_%d%s", s->id, s->sync ? "" : "Tu");
    if (s->error[1] > 1)
        snprintf(witness, sizeof(witness), "_af_error_%s", types[s->error[1]].swift);
    AfSource params[MAX_PARAMS + 2], generics[3];
    for (int i = 0; i < MAX_PARAMS + 2; ++i) params[i] = (AfSource){ .kind = AF_SOURCE_PARAM, .index = i };
    for (int i = 0; i < 3; ++i) generics[i] = (AfSource){ .kind = AF_SOURCE_GENERIC, .index = i };
    AfThunk k = { .symbol = symbol, .linkage = AF_PUBLIC, .outer = &plans[0], .inner = &plans[1],
                  .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = callee }, .params = params, .generics = generics,
                  .error_witness = { .kind = AF_META_ACCESSOR, .symbol = witness } };
    CHECK(af_thunk(m, &k) || (fprintf(stderr, "%d: %s\n", s->id, me_error(me)), 0));
    af_plan_free(&plans[0]);
    af_plan_free(&plans[1]);
}

static const char *spelling(int type) { return type == T_GENERIC ? "T" : types[type].swift; }
static const char *suffix(int type) { return type == T_GENERIC ? "T" : types[type].name; }

static void declare(FILE *o, const Signature *s, int side) {
    fprintf(o, "@_silgen_name(\"%s_%d\") func %s_%d%s(", side ? "cl" : "af", s->id, side ? "cl" : "af", s->id,
            s->generic ? "<T: Q, U>" : "");
    for (int i = 0; i < s->nparams; ++i)
        fprintf(o, "_ a%d: %s%s%s, ", i, s->owned[side][i] ? "__owned " : "",
                s->params[i] == T_FN ? "@escaping " : "", spelling(s->params[i]));
    fprintf(o, "_ s: Int%s)%s", s->generic ? ", _ u: U.Type" : "", side && s->sync ? "" : " async");
    if (s->error[side] == 1) fputs(" throws", o);
    if (s->error[side] > 1) fprintf(o, " throws(%s)", types[s->error[side]].swift);
    if (!s->nresults) return;
    fputs(s->nresults > 1 ? " -> (" : " -> ", o);
    for (int i = 0; i < s->nresults; ++i) {
        bool function = s->nresults == 1 && s->results[i] == T_FN;
        fprintf(o, "%s%s%s%s", i ? ", " : "", function ? "(" : "", spelling(s->results[i]), function ? ")" : "");
    }
    if (s->nresults > 1) fputc(')', o);
}

static void client_signature(FILE *o, const Signature *s) {
    const char *open = "";
    if (s->self >= 0) { fprintf(o, "extension %s {\n", types[s->self].swift); open = "}\n"; }
    declare(o, s, 1);
    fputs(" {\n", o);
    if (!s->sync) fputs("    if s % 3 == 0 { await Task.yield() }\n", o);
    for (int i = 0; i < s->nparams; ++i)
        fprintf(o, "    same(sh_%s(a%d), sh_%s(%s%s(s + %d)), %d, %d)\n", suffix(s->params[i]), i, suffix(s->params[i]),
                s->params[i] == T_GENERIC ? "T.mk" : "mk_", s->params[i] == T_GENERIC ? "" : suffix(s->params[i]),
                i, s->id, i);
    if (s->self >= 0)
        fprintf(o, "    same(sh_%s(self), sh_%s(mk_%s(s + 30)), %d, 30)\n", suffix(s->self), suffix(s->self),
                suffix(s->self), s->id);
    if (s->error[1]) fprintf(o, "    if s %% 2 == 1 { throw mk_%s(s) }\n", s->error[1] == 1 ? "E2" : suffix(s->error[1]));
    fputs("    return (", o);
    for (int i = 0; i < s->nresults; ++i)
        fprintf(o, "%s%s%s(s + %d)", i ? ", " : "", s->results[i] == T_GENERIC ? "T.mk" : "mk_",
                s->results[i] == T_GENERIC ? "" : suffix(s->results[i]), i + 40);
    fputs(")\n}\n", o);
    declare(o, s, 0);
    fprintf(o, "\n%s", open);

    fprintf(o, "@inline(never) func run_%d%s async {\n    for s in 0..<6 {\n", s->id,
            s->generic ? "<T: Q, U>(_ t: T.Type, _ u: U.Type)" : "()");
    fputs("        do {\n            ", o);
    if (s->nresults) fputs("let r = ", o);
    fprintf(o, "%sawait ", s->error[0] ? "try " : "");
    if (s->self >= 0) fprintf(o, "mk_%s(s + 30).", suffix(s->self));
    fprintf(o, "af_%d(", s->id);
    for (int i = 0; i < s->nparams; ++i)
        fprintf(o, "%s%s(s + %d), ", s->params[i] == T_GENERIC ? "T.mk" : "mk_",
                s->params[i] == T_GENERIC ? "" : suffix(s->params[i]), i);
    fprintf(o, "s%s)\n", s->generic ? ", U.self" : "");
    for (int i = 0; i < s->nresults; ++i) {
        char part[8] = "";
        if (s->nresults > 1) snprintf(part, sizeof(part), ".%d", i);
        fprintf(o, "            same(sh_%s(r%s), sh_%s(%s%s(s + %d)), %d, %d)\n", suffix(s->results[i]), part,
                suffix(s->results[i]), s->results[i] == T_GENERIC ? "T.mk" : "mk_",
                s->results[i] == T_GENERIC ? "" : suffix(s->results[i]), i + 40, s->id, i + 40);
    }
    if (s->error[1]) fprintf(o, "            expect(s %% 2 == 0, %d)\n", s->id);
    fputs("        }", o);
    if (s->error[0])
        fprintf(o, " catch { same(\"\\(error)\", \"\\(mk_%s(s))\", %d, 99) }",
                s->error[1] <= 1 ? "E2" : suffix(s->error[1]), s->id);
    fputs("\n    }\n}\n", o);
}

static int current_part;    /* set before a part runs, in its own process */

/* Error is resilient, so its witness tables are made at run time. */
static void emit_accessors(AfModule *m) {
    MeBuilder *me = &m->mod->me;
    int t = m->text;
    cg_emit_align_text(m->mod);
    me_def_here(me, "_af_any", t, false, false, false);
    af_meta(me, t, 0, (AfMeta){ .kind = AF_META_SYMBOL, .symbol = "_$sypN" });
    me_emit_u32(me, t, 0xD65F03C0u);
    for (int i = T_ERRORS; i < NTYPES; ++i) {
        char symbol[64], conformance[64];
        snprintf(symbol, sizeof(symbol), "_af_error_%s", types[i].swift);
        snprintf(conformance, sizeof(conformance), "_$s6Client2%s%cs5ErrorAAMc", types[i].swift, i == T_EE ? 'O' : 'V');
        cg_emit_align_text(m->mod);
        me_def_here(me, symbol, t, false, false, false);
        me_emit_u32(me, t, 0xA9BF7BFDu);        /* stp x29, x30, [sp, #-16]! */
        me_emit_u32(me, t, 0x910003FDu);
        af_meta(me, t, 1, (AfMeta){ .kind = AF_META_ACCESSOR, .symbol = types[i].metadata });
        af_meta(me, t, 0, (AfMeta){ .kind = AF_META_SYMBOL, .symbol = conformance });
        me_emit_u32(me, t, me_movz_x(2, 0));
        me_emit_bl(me, t, "_swift_getWitnessTable");
        me_emit_u32(me, t, 0xA8C17BFDu);
        me_emit_u32(me, t, 0xD65F03C0u);
    }
}

static void emit_signatures(AfModule *m) {
    emit_accessors(m);
    for (int i = 0; i < PER_PART; ++i) {
        Signature s;
        make_signature(&s, current_part * PER_PART + i);
        emit_signature(m, &s);
    }
}

static void client_signatures(FILE *o) {
    for (int i = 0; i < PER_PART; ++i) {
        Signature s;
        make_signature(&s, current_part * PER_PART + i);
        client_signature(o, &s);
    }
    fputs("func test() async throws {\n", o);
    for (int i = 0; i < PER_PART; ++i) {
        Signature s;
        make_signature(&s, current_part * PER_PART + i);
        if (s.generic)
            fprintf(o, "    await run_%d(S3.self, Int.self); await run_%d(S5.self, String.self); "
                       "await run_%d(Obj.self, Any.self)\n", s.id, s.id, s.id);
        else fprintf(o, "    await run_%d()\n", s.id);
    }
    fputs("}\n", o);
}

/* ---- Dynamic dispatch ---- */

static AfSlotType st(int type) { return slot_type(type, false); }
static AfSlotType owned(int type) { AfSlotType s = st(type); s.owned = true; return s; }
static AfSlotType self(int type) { AfSlotType s = st(type); s.self = true; return s; }

static void emit_dispatch(AfModule *m) {
    MeBuilder *me = &m->mod->me;
    /* func af_wit<P: Worker>(_ p: P, _ x: Int, _ s: String) async throws -> String */
    AfPlan outer, inner;
    AfSlotType string = st(T_STRING);
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_GENERIC), st(T_INT), st(T_STRING) }, .nparams = 3,
                                      .ngenerics = 2, .error = AF_ANY_ERROR }, &outer));
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_INT), st(T_STRING), self(T_GENERIC) }, .nparams = 3,
                                      .nwitness = 2, .error = AF_ANY_ERROR }, &inner));
    AfArgs in;
    AfFunc *f = af_enter_plan(m, &outer, "_af_wit", AF_PUBLIC, &in);
    CHECK(f && in.generics[1].kind == AF_META_MEM);
    AfMem entry = af_slot(f, 8, 8), out = af_slot(f, 16, 8), error = af_slot(f, 8, 8);
    af_witness_entry(me, af_text(f), in.generics[1].mem, 8, entry);
    AfBlock thrown = af_block(f);
    AfValue results = af_value(out), box = af_value(error);
    af_invoke(f, &inner, (AfCallee){ .kind = AF_CALLEE_DESCRIPTOR, .mem = entry },
              &(AfCallArgs){ .params = (AfValue[]){ in.params[1], in.params[2], in.params[0] }, .generics = in.generics,
                             .results = &results, .error = box, .on_error = thrown });
    af_give(f, &outer, &in, &results);
    af_place(f, thrown);
    af_raise(f, &outer, &in, &box);
    CHECK(af_end(f));
    af_args_free(&in);
    af_plan_free(&outer);
    af_plan_free(&inner);

    /* A witness entry of ours for Native: Worker, forwarding to a direct method. */
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_INT), st(T_STRING), self(T_GENERIC) }, .nparams = 3,
                                      .nwitness = 2, .error = AF_ANY_ERROR }, &outer));
    AfSlotType by_address = self(T_S3);
    by_address.indirect = true;
    AfPlan again;
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_INT), st(T_STRING), by_address }, .nparams = 3,
                                      .nwitness = 2, .error = AF_ANY_ERROR }, &again));
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_INT), st(T_STRING), self(T_S3) }, .nparams = 3,
                                      .error = AF_ANY_ERROR }, &inner));
    static const AfSource same[] = { { AF_SOURCE_PARAM, 0, { 0 } }, { AF_SOURCE_PARAM, 1, { 0 } }, { AF_SOURCE_PARAM, 2, { 0 } } };
    CHECK(af_thunk(m, &(AfThunk){ .symbol = "_af_entry", .linkage = AF_PUBLIC, .outer = &again, .inner = &inner,
                                  .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_methodTu" }, .params = same }));
    af_plan_free(&again);
    af_plan_free(&outer);
    af_plan_free(&inner);

    /* func af_dyn(_ x: Int, _ o: Base) async -> String, through the class. */
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_INT), st(T_OBJ) }, .nparams = 2 }, &outer));
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_INT), self(T_OBJ) }, .nparams = 2 }, &inner));
    CHECK(af_thunk(m, &(AfThunk){ .symbol = "_af_dyn", .linkage = AF_PUBLIC, .outer = &outer, .inner = &inner,
                                  .callee = { .kind = AF_CALLEE_DESCRIPTOR }, .vtable_offset = 80, .params = same }));
    af_plan_free(&outer);
    af_plan_free(&inner);

    /* A class method has the class in x20, and a method of a class-bound generic type
     * the object: func af_static(_ x: Int, _ t: Base.Type) and
     * func af_bound<T: Tagged>(_ x: Int, _ t: T), both async -> String. */
    CgAbiType word = { .kind = CG_ABI_POINTER }, object = { .kind = CG_ABI_ANYOBJECT };
    for (int bound = 0; bound < 2; ++bound) {
        AfSlotType receiver = { .type = { .abi = bound ? &object : &word }, .metatype = !bound };
        AfSignature s = { .results = &string, .nresults = 1, .nparams = 2, .ngenerics = bound ? 2 : 0 };
        AfSlotType both[] = { st(T_INT), receiver };
        s.params = both;
        CHECK(af_plan(me, &s, &outer));
        both[1].self = true;
        CHECK(af_plan(me, &s, &inner) && inner.self == 1);
        static const AfSource types_of[] = { { AF_SOURCE_GENERIC, 0, { 0 } }, { AF_SOURCE_GENERIC, 1, { 0 } } };
        CHECK(af_thunk(m, &(AfThunk){ .symbol = bound ? "_af_bound" : "_af_static", .linkage = AF_PUBLIC,
                                      .outer = &outer, .inner = &inner, .params = same, .generics = types_of,
                                      .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = bound ? "_cl_boundTu" : "_cl_staticTu" } }));
        af_plan_free(&outer);
        af_plan_free(&inner);
    }

    /* A typed error that holds a weak reference is moved by its witness, never by bytes:
     * func af_raise(_ n: Int) async throws(EW) */
    CgAbiLayout weak = { .size = 16, .stride = 16, .align = 8, .is_nontrivial = true, .is_non_bitwise_takable = true };
    CgAbiType weak_abi = cg_abi_type_struct_val(&weak);
    CgAbiType class_abi = { .kind = CG_ABI_CLASS };
    AfSlotType number = st(T_INT), typed = { .type = { &weak_abi, { AF_META_ACCESSOR, "_$s6Client2EWVMa", { 0, 0 } } } };
    CHECK(af_plan(me, &(AfSignature){ .params = &number, .nparams = 1, .error = AF_TYPED_ERROR, .error_type = typed }, &outer));
    f = af_enter_plan(m, &outer, "_af_raise", AF_PUBLIC, &in);
    CHECK(f);
    AfCallArgs args = { .params = in.params, .error = af_value(af_slot(f, 16, 8)), .on_error = af_block(f) };
    af_invoke(f, &outer, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_raiseTu" }, &args);
    af_give(f, &outer, &in, NULL);
    af_place(f, args.on_error);
    af_raise(f, &outer, &in, &args.error);
    CHECK(af_end(f));
    af_args_free(&in);
    af_plan_free(&outer);

    /* A typed error that is an NSError stays one as an any Error:
     * func af_widen(_ n: Int) async throws, calling cl_mine(_ n: Int) async throws(Mine) */
    AfSlotType mine = { .type = { &class_abi, { AF_META_ACCESSOR, "_$s6Client4MineCMa", { 0, 0 } } } };
    CHECK(af_plan(me, &(AfSignature){ .params = &number, .nparams = 1, .error = AF_ANY_ERROR }, &outer));
    CHECK(af_plan(me, &(AfSignature){ .params = &number, .nparams = 1, .error = AF_TYPED_ERROR, .error_type = mine }, &inner));
    CHECK(af_thunk(m, &(AfThunk){ .symbol = "_af_widen", .linkage = AF_PUBLIC, .outer = &outer, .inner = &inner,
                                  .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_mineTu" }, .params = same,
                                  .error_witness = { AF_META_ACCESSOR, "_cl_mine_table", { 0, 0 } } }));
    af_plan_free(&outer);
    af_plan_free(&inner);
}

static const char client_dispatch[] =
    "protocol Worker { func work(_ x: Int, _ s: String) async throws -> String }\n"
    "extension S3: Worker { func work(_ x: Int, _ s: String) async throws -> String {\n"
    "    await Task.yield(); if x < 0 { throw E2(m: s, n: x) }; return \"S3 \\(c) \\(x) \\(s)\" } }\n"
    "extension S5: Worker { func work(_ x: Int, _ s: String) async throws -> String { \"S5 \\(a) \\(x) \\(s)\" } }\n"
    "extension Obj: Worker { func work(_ x: Int, _ s: String) async throws -> String { \"Obj \\(n) \\(x) \\(s)\" } }\n"
    "@_silgen_name(\"af_wit\") func af_wit<P: Worker>(_ p: P, _ x: Int, _ s: String) async throws -> String\n"
    "extension S3 { @_silgen_name(\"cl_method\") func method(_ x: Int, _ s: String) async throws -> String {\n"
    "    if x == 7 { throw E1(n: x) }; await Task.yield(); return \"M \\(a) \\(b) \\(c) \\(x) \\(s)\" } }\n"
    "class Base { func go(_ x: Int) async -> String { \"base \\(x)\" }\n    init() {} }\n"
    "extension Base { @_silgen_name(\"cl_static\") @inline(never) final class func make(_ x: Int) async -> String {\n"
    "    await Task.yield(); return self == Base.self ? \"base \\(x)\" : \"derived \\(x)\" } }\n"
    "@_silgen_name(\"af_static\") func af_static(_ x: Int, _ t: Base.Type) async -> String\n"
    "protocol Tagged: AnyObject { var tag: Int { get } }\nextension Obj: Tagged { var tag: Int { n + 100 } }\n"
    "extension Tagged { @_silgen_name(\"cl_bound\") func bound(_ x: Int) async -> String { await Task.yield(); return \"\\(tag) \\(x)\" } }\n"
    "@_silgen_name(\"af_bound\") func af_bound<T: Tagged>(_ x: Int, _ t: T) async -> String\n"
    "public struct EW: Error, @unchecked Sendable { weak var o: NSObject?; var n: Int }\n"
    "final class Holder: @unchecked Sendable { var o: NSObject? = NSObject() }\nlet holder = Holder()\n"
    "@_silgen_name(\"af_raise\") func af_raise(_ n: Int) async throws(EW)\n"
    "@_silgen_name(\"cl_raise\") func cl_raise(_ n: Int) async throws(EW) { await Task.yield(); throw EW(o: holder.o, n: n) }\n"
    /* The memory a weak reference left behind must not be known to the runtime any more. */
    "func weakly(_ f: (Int) async throws(EW) -> Void, _ n: Int, _ part: Int) async {\n"
    "    holder.o = NSObject()\n"
    "    do { try await f(n); expect(false, part) } catch {\n"
    "        expect(error.n == n && error.o === holder.o && error.o != nil, part)\n"
    "        await Task.yield(); holder.o = nil\n"
    "        let fill = (0..<200).map { _ in NSObject() }; await Task.yield()\n"
    "        expect(error.o == nil, part); withExtendedLifetime(fill) {} } }\n"
    "public final class Mine: NSError, @unchecked Sendable { let t = Token(); required init?(coder: NSCoder) { nil }\n"
    "    init(_ n: Int) { super.init(domain: \"mine\", code: n, userInfo: [\"key\": n]) } }\n"
    "nonisolated(unsafe) var last: Mine?\n"
    "@_silgen_name(\"cl_mine\") public func cl_mine(_ n: Int) async throws(Mine) { await Task.yield(); if n >= 0 { let e = Mine(n); last = e; throw e } }\n"
    "@_silgen_name(\"cl_mine_table\") public func cl_mine_table(_ request: Int) -> UnsafeRawPointer {\n"
    "    unsafeBitCast(Mine.self as any Error.Type, to: (UnsafeRawPointer, UnsafeRawPointer).self).1 }\n"
    "@_silgen_name(\"af_widen\") func af_widen(_ n: Int) async throws\n"
    "func widened(_ f: (Int) async throws -> Void, _ n: Int, _ part: Int) async throws {\n"
    "    try await f(-1)\n"
    "    do { try await f(n); expect(false, part) } catch { expect(error as NSError === last && type(of: error) == Mine.self, part) }; last = nil }\n"
    "final class Derived: Base { let t = Token(); override func go(_ x: Int) async -> String { await Task.yield(); return \"derived \\(x + t.one)\" } }\n"
    "@_silgen_name(\"af_dyn\") func af_dyn(_ x: Int, _ o: Base) async -> String\n"
    /* An extension method has the convention of a witness entry: self by address, then Self and its table. */
    "extension Worker { @_silgen_name(\"af_entry\") func entry(_ x: Int, _ s: String) async throws -> String }\n"
    "func test() async throws {\n"
    "    for i in 0..<20 {\n"
    "        same(try await af_wit(mk_S3(i), i, \"x\\(i)\"), \"S3 \\(mk_S3(i).c) \\(i) x\\(i)\", i, 1)\n"
    "        same(try await af_wit(mk_S5(i), i, \"y\"), \"S5 \\(mk_S5(i).a) \\(i) y\", i, 2)\n"
    "        same(try await af_wit(mk_Obj(i), i, \"z\"), \"Obj \\(i) \\(i) z\", i, 3)\n"
    "        do { same(try await mk_S3(i).entry(i, \"e\"), \"M \\(sh_S3(mk_S3(i)).replacingOccurrences(of: \",\", with: \" \")) \\(i) e\", i, 7); expect(i != 7) }\n"
    "        catch { same(\"\\(error)\", \"\\(E1(n: 7))\", i, 8) }\n"
    "        same(await af_dyn(i, Base()), \"base \\(i)\", i, 4)\n"
    "        same(await af_dyn(i, Derived()), \"derived \\(i + 1)\", i, 5)\n"
    "        same(await af_static(i, Base.self), \"base \\(i)\", i, 9); same(await af_static(i, Derived.self), \"derived \\(i)\", i, 10)\n"
    "        same(await af_bound(i, Obj(i)), \"\\(i + 100) \\(i)\", i, 11)\n"
    "        await weakly(cl_raise, i, 12); await weakly(af_raise, i, 13)\n"
    "        try await widened(cl_mine, i, 14); try await widened(af_widen, i, 15)\n"
    "    }\n"
    "    do { _ = try await af_wit(mk_S3(1), -4, \"bad\"); expect(false) } catch { same(\"\\(error)\", \"\\(E2(m: \"bad\", n: -4))\", 0, 6) }\n"
    "}\n";

/* ---- Closures ---- */

static void emit_closures(AfModule *m) {
    MeBuilder *me = &m->mod->me;
    emit_accessors(m);
    AfSlotType string = st(T_STRING), closure = st(T_FN);
    AfPlan make, body, target;

    /* func af_make(_ s: __owned String, _ o: __owned Obj, _ a: __owned Any, _ w: __owned Weak, _ b: __owned S5)
     *     async -> @Sendable (Int) async throws -> String */
    static const int kinds[] = { T_WIDE, T_STRING, T_OBJ, T_ANY, T_WEAK, T_S5, T_INT8 };
    enum { N = sizeof(kinds) / sizeof(kinds[0]) };
    AfCapture captures[N];
    AfSlotType given[N], used[N + 1];
    for (int i = 0; i < N; ++i) {
        captures[i] = (AfCapture){ .type = st(kinds[i]).type };
        given[i] = owned(kinds[i]);
        used[i] = st(kinds[i]);
    }
    used[N] = st(T_INT);
    AfBox box;
    CHECK(af_box_define(m, &box, "_af_box", captures, N) || (fprintf(stderr, "%s\n", me_error(me)), 0));
    AfSlotType number = st(T_INT);
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1, .params = &number, .nparams = 1,
                                      .error = AF_ANY_ERROR, .context = true }, &body));
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1, .params = used, .nparams = N + 1,
                                      .error = AF_ANY_ERROR }, &target));
    AfSource from[N + 1];
    for (int i = 0; i < N; ++i) from[i] = (AfSource){ .kind = AF_SOURCE_CAPTURE, .index = i };
    from[N] = (AfSource){ .kind = AF_SOURCE_PARAM, .index = 0 };
    CHECK(af_thunk(m, &(AfThunk){ .symbol = "_af_body", .outer = &body, .inner = &target, .box = &box,
                                  .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_bodyTu" }, .params = from }));
    CHECK(af_plan(me, &(AfSignature){ .results = &closure, .nresults = 1, .params = given, .nparams = N }, &make));
    AfArgs in;
    AfFunc *f = af_enter_plan(m, &make, "_af_make", AF_PUBLIC, &in);
    AfMem object = af_slot(f, 8, 8), out = af_slot(f, 16, 8);
    AfValue result = af_value(out);
    af_box_make(me, af_text(f), &box, in.params, object);
    af_closure(me, af_text(f), "_af_bodyTu", &object, out);
    af_give(f, &make, &in, &result);
    CHECK(af_end(f));
    af_args_free(&in);
    af_plan_free(&make);
    af_plan_free(&body);
    af_plan_free(&target);
    af_box_free(&box);

    /* func af_generic<T: Q, U>(_ a: __owned T, _ b: __owned U, _ n: Int) async -> @Sendable () async -> String.
     * The captures are T's metadata and witness, U's metadata, n, and two values of unknown layout. */
    AfSlotType pointer = st(T_INT);
    AfCapture dynamic[6] = { { pointer.type, 0 }, { pointer.type, 0 }, { pointer.type, 0 }, { pointer.type, 0 },
                             { { NULL, { 0 } }, 1 }, { { NULL, { 0 } }, 2 } };
    CHECK(af_box_define(m, &box, "_af_dynbox", dynamic, 6) || (fprintf(stderr, "%s\n", me_error(me)), 0));
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1, .context = true }, &body));
    AfSlotType t_owned = st(T_GENERIC);
    t_owned.owned = true;
    CHECK(af_plan(me, &(AfSignature){ .results = &string, .nresults = 1,
                                      .params = (AfSlotType[]){ st(T_GENERIC), st(T_GENERIC), st(T_INT) }, .nparams = 3,
                                      .ngenerics = 3 }, &target));
    static const AfSource values[] = { { AF_SOURCE_CAPTURE, 4, { 0 } }, { AF_SOURCE_CAPTURE, 5, { 0 } }, { AF_SOURCE_CAPTURE, 3, { 0 } } };
    static const AfSource metas[] = { { AF_SOURCE_CAPTURE, 0, { 0 } }, { AF_SOURCE_CAPTURE, 1, { 0 } }, { AF_SOURCE_CAPTURE, 2, { 0 } } };
    CHECK(af_thunk(m, &(AfThunk){ .symbol = "_af_dynbody", .outer = &body, .inner = &target, .box = &box,
                                  .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_genericTu" },
                                  .params = values, .generics = metas }));
    CHECK(af_plan(me, &(AfSignature){ .results = &closure, .nresults = 1,
                                      .params = (AfSlotType[]){ t_owned, t_owned, st(T_INT) }, .nparams = 3,
                                      .ngenerics = 3 }, &make));
    f = af_enter_plan(m, &make, "_af_generic", AF_PUBLIC, &in);
    object = af_slot(f, 8, 8); out = af_slot(f, 16, 8);
    AfValue parts[6] = { af_value(in.generics[0].mem), af_value(in.generics[1].mem), af_value(in.generics[2].mem),
                         in.params[2], in.params[0], in.params[1] };
    af_box_make(me, af_text(f), &box, parts, object);
    af_closure(me, af_text(f), "_af_dynbodyTu", &object, out);
    result = af_value(out);
    af_give(f, &make, &in, &result);
    CHECK(af_end(f) || (fprintf(stderr, "%s\n", me_error(me)), 0));
    af_args_free(&in);
    af_plan_free(&make);
    af_plan_free(&body);
    af_plan_free(&target);
    af_box_free(&box);

    /* Reabstraction of (S2) async throws -> S5 to and from (A) async throws -> B. */
    AfPlan concrete[2], generic[2];
    AfSlotType s2 = st(T_S2), s5 = st(T_S5), a = s2, b = s5;
    a.indirect = b.indirect = true;
    for (int captured = 0; captured < 2; ++captured) {
        CHECK(af_plan(me, &(AfSignature){ .results = &s5, .nresults = 1, .params = &s2, .nparams = 1,
                                          .error = AF_ANY_ERROR, .context = captured }, &concrete[captured]));
        CHECK(af_plan(me, &(AfSignature){ .results = &b, .nresults = 1, .params = &a, .nparams = 1,
                                          .error = AF_ANY_ERROR, .context = captured }, &generic[captured]));
    }
    AfCapture original = { .type = closure.type };
    CHECK(af_box_define(m, &box, "_af_thickbox", &original, 1));
    AfSource first = { .kind = AF_SOURCE_PARAM };
    AfSlotType fn_owned = owned(T_FN);
    CHECK(af_plan(me, &(AfSignature){ .results = &closure, .nresults = 1, .params = &fn_owned, .nparams = 1 }, &make));
    for (int to_generic = 0; to_generic < 2; ++to_generic) {
        const char *thunk = to_generic ? "_af_togeneric" : "_af_toconcrete";
        CHECK(af_thunk(m, &(AfThunk){ .symbol = thunk, .outer = to_generic ? &generic[1] : &concrete[1],
                                      .inner = to_generic ? &concrete[0] : &generic[0], .box = &box,
                                      .callee_capture = 1, .params = &first }));
        f = af_enter_plan(m, &make, to_generic ? "_af_wrap" : "_af_unwrap", AF_PUBLIC, &in);
        object = af_slot(f, 8, 8); out = af_slot(f, 16, 8);
        af_box_make(me, af_text(f), &box, in.params, object);
        af_closure(me, af_text(f), to_generic ? "_af_togenericTu" : "_af_toconcreteTu", &object, out);
        result = af_value(out);
        af_give(f, &make, &in, &result);
        CHECK(af_end(f));
        af_args_free(&in);
    }
    for (int i = 0; i < 2; ++i) { af_plan_free(&concrete[i]); af_plan_free(&generic[i]); }
    af_plan_free(&make);
    af_box_free(&box);
}

static const char client_closures[] =
    "typealias Body = @Sendable (Int) async throws -> String\n"
    "@_silgen_name(\"af_make\") func af_make(_ j: __owned Int128, _ s: __owned String, _ o: __owned Obj, _ a: __owned Any,\n"
    "    _ w: __owned Weak, _ b: __owned S5, _ i: __owned Int8) async -> Body\n"
    "@_silgen_name(\"cl_body\") func cl_body(_ j: Int128, _ s: String, _ o: Obj, _ a: Any, _ w: Weak, _ b: S5, _ i: Int8,\n"
    "    _ n: Int) async throws -> String {\n"
    "    if n % 2 == 1 { throw E2(m: s, n: n) }\n"
    "    if n % 3 == 0 { await Task.yield() }\n"
    "    return \"\\(s) \\(sh_Obj(o)) \\(sh_Any(a)) \\(sh_Weak(w)) \\(sh_S5(b)) \\(i) \\(j) \\(n)\"\n}\n"
    "@_silgen_name(\"af_generic\") func af_generic<T: Q, U>(_ a: __owned T, _ b: __owned U, _ n: Int) async -> @Sendable () async -> String\n"
    "@_silgen_name(\"cl_generic\") func cl_generic<T: Q, U>(_ a: T, _ b: U, _ n: Int) async -> String {\n"
    "    await Task.yield(); return \"\\(sh_T(a)) \\(b) \\(n) \\(T.self) \\(U.self)\"\n}\n"
    "struct Generic<A, B>: @unchecked Sendable { let f: @Sendable (A) async throws -> B }\n"
    "typealias Plain = @Sendable (S2) async throws -> S5\n"
    "@_silgen_name(\"af_wrap\") func af_wrap(_ f: __owned @escaping Plain) async -> Generic<S2, S5>\n"
    "@_silgen_name(\"af_unwrap\") func af_unwrap(_ g: __owned Generic<S2, S5>) async -> Plain\n"
    "@inline(never) func call<A, B>(_ g: Generic<A, B>, _ a: A) async throws -> B { try await g.f(a) }\n"
    "func dynamic<T: Q, U>(_ a: T, _ b: U, _ n: Int) async {\n"
    "    let f = await af_generic(a, b, n), g = f\n"
    "    for _ in 0..<3 { same(await g(), \"\\(sh_T(a)) \\(b) \\(n) \\(T.self) \\(U.self)\", n, 1) }\n}\n"
    "func test() async throws {\n"
    "    for i in 0..<12 {\n"
    "        let keep = mk_Obj(i + 3)\n"
    "        let f = await af_make(Int128(i) << 90, mk_String(i), mk_Obj(i), mk_Any(i), Weak(o: keep), mk_S5(i), Int8(i))\n"
    "        let want = \"\\(mk_String(i)) \\(sh_Obj(mk_Obj(i))) \\(sh_Any(mk_Any(i))) \\(sh_Weak(Weak(o: keep))) \\(sh_S5(mk_S5(i))) \\(i) \\(Int128(i) << 90)\"\n"
    "        do { same(try await f(i), \"\\(want) \\(i)\", i, 2); expect(i % 2 == 0) }\n"
    "        catch { same(\"\\(error)\", \"\\(E2(m: mk_String(i), n: i))\", i, 3) }\n"
    "        async let one = f(2), two = f(6)\n"
    "        let both = try await (one, two); same(both.0, \"\\(want) 2\", i, 4); same(both.1, \"\\(want) 6\", i, 5)\n"
    "        await dynamic(mk_S3(i), mk_Double(i), i); await dynamic(mk_S5(i), mk_String(i), i)\n"
    "        await dynamic(mk_Obj(i), Int8(i), i); await dynamic(mk_S5(i), mk_Any(i), i)\n"
    "        await dynamic(mk_S3(i), SIMD4<Float>(repeating: 2), i); await dynamic(mk_S3(i), Empty(), i)\n"
    "        let plain: Plain = { s in await Task.yield(); if s.n == 5 { throw E1(n: 5) }; return S5(a: s.m, b: mk_Obj(s.n), c: s.n, d: i) }\n"
    "        let wrapped = await af_wrap(plain), back = await af_unwrap(wrapped)\n"
    "        let stock = await af_unwrap(Generic(f: plain))\n"
    "        for n in 0..<8 {\n"
    "            let s = S2(m: \"m\\(n)\", n: n)\n"
    "            do {\n"
    "                let x = try await call(wrapped, s), y = try await back(s), z = try await stock(s), w = sh_S5(try await plain(s))\n"
    "                same(sh_S5(x), w, n, 6); same(sh_S5(y), w, n, 7); same(sh_S5(z), w, n, 8); expect(n != 5)\n"
    "            } catch { expect(n == 5) }\n"
    "        }\n"
    "    }\n"
    "}\n";

/* ---- Completion handlers ---- */

static AfType object_type(void) {
    static const CgAbiType any_object = { .kind = CG_ABI_ANYOBJECT };
    return (AfType){ .abi = &any_object };
}

static AfPlan simple_plan(MeBuilder *me, AfType from, AfType to) {
    AfSlotType param = { .type = from }, result = { .type = to };
    AfPlan p;
    CHECK(af_plan(me, &(AfSignature){ .params = &param, .nparams = 1, .results = &result, .nresults = 1,
                                      .synchronous = true }, &p));
    return p;
}

enum { C_INT = 0, C_BOOL, C_I8, C_I16, C_U16, C_I32, C_FLOAT, C_DOUBLE, C_OBJ, C_BLOCK };
static const AfCArg c_args[] = {
    { AF_C_INTEGER, 8, true }, { AF_C_INTEGER, 1, false }, { AF_C_INTEGER, 1, true }, { AF_C_INTEGER, 2, true },
    { AF_C_INTEGER, 2, false }, { AF_C_INTEGER, 4, true }, { AF_C_FLOAT, 4, false }, { AF_C_FLOAT, 8, false },
    { AF_C_OBJECT, 0, false }, { AF_C_BLOCK, 0, false },
};

/* func af_<name>(_ n: Int) async [throws] -> String { cl_start_<name>(n, block); return cl_cells_<name>(values) } */
static void emit_import(AfModule *m, const char *name, const int *kinds, int count, int error) {
    MeBuilder *me = &m->mod->me;
    AfCArg args[32];
    for (int i = 0; i < count; ++i) args[i] = c_args[kinds[i]];
    char symbol[64], start[64], cells[64];
    snprintf(symbol, sizeof(symbol), "_af_%s", name);
    snprintf(start, sizeof(start), "_cl_start_%s", name);
    snprintf(cells, sizeof(cells), "_cl_cells_%s", name);
    AfCompletion c;
    CHECK(af_completion_define(m, &c, symbol, args, count, error, count % 2 ? NULL : "v@?") ||
          (fprintf(stderr, "%s\n", me_error(me)), 0));
    AfSlotType number = st(T_INT), string = st(T_STRING);
    AfPlan plan, starter, reader = simple_plan(me, st(T_INT).type, st(T_STRING).type);
    CHECK(af_plan(me, &(AfSignature){ .params = &number, .nparams = 1, .results = &string, .nresults = 1,
                                      .error = error ? AF_ANY_ERROR : AF_NO_ERROR }, &plan));
    CHECK(af_plan(me, &(AfSignature){ .params = (AfSlotType[]){ number, number }, .nparams = 2,
                                      .synchronous = true }, &starter));
    AfArgs in;
    AfFunc *f = af_enter_plan(m, &plan, symbol, AF_PUBLIC, &in);
    int t = af_text(f);
    AfCompletionCall call;
    af_completion_begin(f, &c, &call);
    AfMem address = af_slot(f, 8, 8);
    af_address(me, t, 9, call.block);
    af_store(me, t, 9, address, 8);
    AfValue given[] = { in.params[0], af_value(address) };
    af_invoke(f, &starter, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = start }, &(AfCallArgs){ .params = given });
    af_completion_await(f, &c, &call);
    af_address(me, t, 9, call.values);
    af_store(me, t, 9, address, 8);
    AfValue out = af_value(af_slot(f, 16, 8)), pointer = af_value(address);
    af_invoke(f, &reader, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = cells },
              &(AfCallArgs){ .params = &pointer, .results = &out });
    af_give(f, &plan, &in, &out);
    if (error) {
        af_place(f, call.thrown);
        AfValue thrown = af_value(call.error);
        af_raise(f, &plan, &in, &thrown);
    }
    CHECK(af_end(f) || (fprintf(stderr, "%s: %s\n", name, me_error(me)), 0));
    af_args_free(&in);
    af_plan_free(&plan);
    af_plan_free(&starter);
    af_plan_free(&reader);
    af_completion_free(&c);
}

static void emit_imports(AfModule *m) {
    static const int fetch[] = { C_OBJ, C_OBJ }, two[] = { C_OBJ, C_INT, C_BLOCK };
    static const int many[] = { C_INT, C_BOOL, C_FLOAT, C_I8, C_OBJ, C_DOUBLE, C_I32, C_INT, C_INT, C_U16,
                                C_BOOL, C_I16, C_INT, C_FLOAT, C_OBJ };
    emit_import(m, "none", NULL, 0, 0);
    emit_import(m, "fail", fetch, 1, 1);
    emit_import(m, "one", many, 1, 0);
    emit_import(m, "fetch", fetch, 2, 2);
    emit_import(m, "two", two, 3, 1);
    emit_import(m, "many", many, 15, 0);
}

static const char client_imports[] =
    "typealias Raw = UnsafeRawPointer\n"
    "func obj(_ p: Raw, _ i: Int) -> AnyObject? { p.load(fromByteOffset: 8 * i, as: Raw?.self).map { Unmanaged<AnyObject>.fromOpaque($0).takeRetainedValue() } }\n"
    "func at<T>(_ p: Raw, _ i: Int, _ t: T.Type) -> T { p.load(fromByteOffset: 8 * i, as: T.self) }\n"
    "struct Box<T>: @unchecked Sendable { let v: T }\n"
    "func later(_ n: Int, _ f: @escaping () -> Void) {\n"
    "    let b = Box(v: f)\n"
    "    if n % 2 == 0 { f() } else { DispatchQueue.global().asyncAfter(deadline: .now() + .milliseconds(n % 5)) { b.v() } }\n}\n"
    "final class Item: NSObject { let n: Int, t = Token(); init(_ n: Int) { self.n = n } }\n"
    "final class Bad: NSError, @unchecked Sendable { let t = Token()\n"
    "    init(_ n: Int) { super.init(domain: \"bad\", code: n) }\n    required init?(coder: NSCoder) { nil } }\n"
    "@_silgen_name(\"af_none\") func af_none(_ n: Int) async -> String\n"
    "@_silgen_name(\"cl_start_none\") func s1(_ n: Int, _ h: @escaping @convention(block) () -> Void) { later(n) { h() } }\n"
    "@_silgen_name(\"cl_cells_none\") func c1(_ p: Raw) -> String { \"none\" }\n"
    "@_silgen_name(\"af_fail\") func af_fail(_ n: Int) async throws -> String\n"
    "@_silgen_name(\"cl_start_fail\") func s2(_ n: Int, _ h: @escaping @convention(block) (NSError?) -> Void) { later(n) { h(n % 3 == 0 ? Bad(n) : nil) } }\n"
    "@_silgen_name(\"cl_cells_fail\") func c2(_ p: Raw) -> String { \"\\(obj(p, 0) == nil)\" }\n"
    "@_silgen_name(\"af_one\") func af_one(_ n: Int) async -> String\n"
    "@_silgen_name(\"cl_start_one\") func s3(_ n: Int, _ h: @escaping @convention(block) (Int) -> Void) { later(n) { h(n * 3) } }\n"
    "@_silgen_name(\"cl_cells_one\") func c3(_ p: Raw) -> String { \"\\(at(p, 0, Int.self))\" }\n"
    "@_silgen_name(\"af_fetch\") func af_fetch(_ n: Int) async throws -> String\n"
    "@_silgen_name(\"cl_start_fetch\") func s4(_ n: Int, _ h: @escaping @convention(block) (Item?, NSError?) -> Void) {\n"
    "    if n == -1 { h(nil, nil); h(nil, nil); return }\n"
    "    later(n) { n % 3 == 0 ? h(Item(n), Bad(n)) : h(n % 5 == 0 ? nil : Item(n), nil) } }\n"
    "@_silgen_name(\"cl_cells_fetch\") func c4(_ p: Raw) -> String { \"\\((obj(p, 0) as! Item?)?.n ?? -1) \\(obj(p, 1) == nil)\" }\n"
    "@_silgen_name(\"af_two\") func af_two(_ n: Int) async throws -> String\n"
    "typealias Sum = @convention(block) (Int) -> Int\n"
    "@_silgen_name(\"cl_start_two\") func s5(_ n: Int, _ h: @escaping @convention(block) (NSError?, Int, Sum?) -> Void) {\n"
    "    later(n) { let i = Item(n); h(n % 3 == 0 ? Bad(n) : nil, n + 1, { $0 + i.n }) } }\n"
    "@_silgen_name(\"cl_cells_two\") func c5(_ p: Raw) -> String {\n"
    "    let f = unsafeBitCast(obj(p, 2)!, to: Sum.self); return \"\\(obj(p, 0) == nil) \\(at(p, 1, Int.self)) \\(f(100))\" }\n"
    "typealias Many = @convention(block) (Int, Bool, Float, Int8, Item?, Double, Int32, Int, Int, UInt16, Bool, Int16, Int, Float, Item?) -> Void\n"
    "@_silgen_name(\"af_many\") func af_many(_ n: Int) async -> String\n"
    "@_silgen_name(\"cl_start_many\") func s6(_ n: Int, _ h: @escaping Many) {\n"
    "    later(n) { h(n, n % 2 == 0, Float(n) / 2, Int8(-n), Item(n), Double(n) / 4, Int32(-n), 7, 8, UInt16(60000 + n), n % 3 == 0, Int16(-n), 9, -1, n % 4 == 0 ? nil : Item(-n)) } }\n"
    "@_silgen_name(\"cl_cells_many\") func c6(_ p: Raw) -> String {\n"
    "    let a = \"\\(at(p, 0, Int.self)) \\(at(p, 1, Bool.self)) \\(at(p, 2, Float.self)) \\(at(p, 3, Int8.self)) \\((obj(p, 4) as! Item).n) \\(at(p, 5, Double.self))\"\n"
    "    let b = \"\\(at(p, 6, Int32.self)) \\(at(p, 7, Int.self)) \\(at(p, 8, Int.self)) \\(at(p, 9, Int.self)) \\(at(p, 10, UInt64.self)) \\(at(p, 11, Int16.self))\"\n"
    "    return \"\\(a) \\(b) \\(at(p, 12, Int.self)) \\(at(p, 13, Float.self)) \\((obj(p, 14) as! Item?)?.n ?? 0)\" }\n"
    "func attempt(_ n: Int, _ part: Int, _ want: String, _ f: (Int) async throws -> String) async {\n"
    "    do { same(try await f(n), want, n, part); expect(n % 3 != 0) }\n"
    "    catch { same(\"\\(type(of: error)) \\((error as NSError).code)\", n % 3 == 0 ? \"Bad \\(n)\" : \"none\", n, part) }\n}\n"
    "func test() async throws {\n"
    "    if CommandLine.arguments.count > 1 { _ = try await af_fetch(-1) }\n"
    "    for n in 0..<60 {\n"
    "        same(await af_none(n), \"none\", n, 1); same(await af_one(n), \"\\(n * 3)\", n, 2)\n"
    "        await attempt(n, 3, \"true\", af_fail)\n"
    "        await attempt(n, 4, \"\\(n % 5 == 0 ? -1 : n) true\", af_fetch)\n"
    "        await attempt(n, 5, \"true \\(n + 1) \\(n + 100)\", af_two)\n"
    "        let a = \"\\(n) \\(n % 2 == 0) \\(Float(n) / 2) \\(-n) \\(n) \\(Double(n) / 4) \\(-n) 7 8 \\(60000 + n) \\(n % 3 == 0 ? 1 : 0) \\(-n) 9 -1.0 \\(n % 4 == 0 ? 0 : -n)\"\n"
    "        same(await af_many(n), a, n, 6)\n"
    "    }\n"
    "    await withTaskGroup(of: Void.self) { g in for n in 1..<200 { g.addTask { await attempt(n, 7, \"\\(n % 5 == 0 ? -1 : n) true\", af_fetch) } } }\n"
    "}\n";

/* func af_<name>_address() -> Int */
static void emit_address(AfModule *m, const char *name, const char *target) {
    MeBuilder *me = &m->mod->me;
    cg_emit_align_text(m->mod);
    me_def_here(me, name, m->text, true, false, false);
    me_emit_adr_sym(me, m->text, 0, target);
    me_emit_u32(me, m->text, 0xD65F03C0u);
}

static void emit_exports(AfModule *m) {
    MeBuilder *me = &m->mod->me;
    AfSlotType string = st(T_STRING), object = { .type = object_type() }, given = object;
    given.owned = true;
    AfPlan to_string = simple_plan(me, object.type, string.type), to_object = simple_plan(me, string.type, object.type);
    AfBridge in = { "_$sSS10FoundationE36_unconditionallyBridgeFromObjectiveCySSSo8NSStringCSgFZ", &to_string, NULL };
    AfBridge out = { "_$sSS10FoundationE19_bridgeToObjectiveCSo8NSStringCyF", &to_object, NULL };
    AfPlan method;

    /* func cl_send(_ n: Int, _ s: String, _ b: Bool, _ d: Double) async throws -> (String, Int, Bool) in Obj */
    CHECK(af_plan(me, &(AfSignature){ .params = (AfSlotType[]){ st(T_INT), string, st(T_BOOL), st(T_DOUBLE), self(T_OBJ) },
                                      .nparams = 5, .results = (AfSlotType[]){ string, st(T_INT), st(T_BOOL) }, .nresults = 3,
                                      .error = AF_ANY_ERROR }, &method));
    AfExport e = {
        .symbol = "_af_send", .linkage = AF_LOCAL, .method = &method,
        .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_sendTu" }, .has_self = true,
        .args = (AfCArg[]){ c_args[C_INT], c_args[C_OBJ], c_args[C_BOOL], c_args[C_DOUBLE] },
        .arg_bridges = (AfBridge[]){ { 0 }, in, { 0 }, { 0 } },
        .results = (AfCArg[]){ c_args[C_OBJ], c_args[C_INT], c_args[C_BOOL] },
        .result_bridges = (AfBridge[]){ out, { 0 }, { 0 } },
    };
    CHECK(af_export_completion(m, &e) || (fprintf(stderr, "%s\n", me_error(me)), 0));
    emit_address(m, "_af_send_address", "_af_send");
    af_plan_free(&method);

    /* func cl_wide(a..., _ o: __owned Item, _ s: __owned String, tail...) async -> (Item, Int8, Float) */
    enum { WIDE = 13 };
    static const int kinds[WIDE] = { T_INT8, T_FLOAT, T_INT, T_INT, -1, T_STRING, T_INT16, T_BOOL, T_INT32, T_INT8, T_INT, T_DOUBLE, -1 };
    static const int c_kinds[WIDE] = { C_I8, C_FLOAT, C_INT, C_INT, C_OBJ, C_OBJ, C_I16, C_BOOL, C_I32, C_I8, C_INT, C_DOUBLE, C_OBJ };
    AfSlotType params[WIDE];
    AfCArg args[WIDE];
    AfBridge bridges[WIDE] = { 0 };
    for (int i = 0; i < WIDE; ++i) {
        params[i] = kinds[i] < 0 ? i == 4 ? given : object : st(kinds[i]);
        args[i] = c_args[c_kinds[i]];
    }
    params[5].owned = true;
    bridges[5] = in;
    CHECK(af_plan(me, &(AfSignature){ .params = params, .nparams = WIDE, .nresults = 3,
                                      .results = (AfSlotType[]){ object, st(T_INT8), st(T_FLOAT) } }, &method));
    e = (AfExport){ .symbol = "_af_wide", .linkage = AF_PRIVATE_EXTERN, .method = &method,
                    .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_wideTu" }, .args = args, .arg_bridges = bridges,
                    .results = (AfCArg[]){ c_args[C_OBJ], c_args[C_I8], c_args[C_FLOAT] } };
    CHECK(af_export_completion(m, &e) || (fprintf(stderr, "%s\n", me_error(me)), 0));
    emit_address(m, "_af_wide_address", "_af_wide");
    af_plan_free(&method);

    /* func cl_quiet() async throws in Obj */
    AfSlotType me_only = self(T_OBJ);
    CHECK(af_plan(me, &(AfSignature){ .params = &me_only, .nparams = 1, .error = AF_ANY_ERROR }, &method));
    e = (AfExport){ .symbol = "_af_quiet", .method = &method, .has_self = true,
                    .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_cl_quietTu" } };
    CHECK(af_export_completion(m, &e) || (fprintf(stderr, "%s\n", me_error(me)), 0));
    emit_address(m, "_af_quiet_address", "_af_quiet");
    af_plan_free(&method);
    af_plan_free(&to_string);
    af_plan_free(&to_object);
}

static const char client_exports[] =
    "final class Item: NSObject, @unchecked Sendable { let n: Int, t = Token(); init(_ n: Int) { self.n = n } }\n"
    "@_silgen_name(\"af_send_address\") func a1() -> UnsafeRawPointer\n"
    "@_silgen_name(\"af_wide_address\") func a2() -> UnsafeRawPointer\n"
    "@_silgen_name(\"af_quiet_address\") func a3() -> UnsafeRawPointer\n"
    "extension Obj {\n"
    "    @_silgen_name(\"cl_send\") func send(_ n: Int, _ s: String, _ b: Bool, _ d: Double) async throws -> (String, Int, Bool) {\n"
    "        if n % 2 == 0 { await Task.yield() }\n"
    "        if n % 5 == 0 { throw E2(m: s, n: n) }; return (\"\\(s) \\(b) \\(d) \\(self.n)\", n * 2, !b) }\n"
    "    @_silgen_name(\"cl_quiet\") func quiet() async throws { await Task.yield(); if n % 2 == 0 { throw E1(n: n) } }\n"
    "}\n"
    "@_silgen_name(\"cl_wide\") func wide(_ a: Int8, _ b: Float, _ c: Int, _ d: Int, _ o: __owned Item, _ s: __owned String, _ e: Int16,\n"
    "    _ f: Bool, _ g: Int32, _ h: Int8, _ i: Int, _ j: Double, _ k: Item?) async -> (Item, Int8, Float) {\n"
    "    await Task.yield(); same(\"\\(a) \\(b) \\(c) \\(d) \\(s) \\(e) \\(f) \\(g) \\(h) \\(i) \\(j) \\(k?.n ?? 0)\", \"\\(-c) 0.5 \\(c) 2 s\\(c) \\(-c) true \\(-c) -3 4 0.25 \\(c % 2 == 0 ? 0 : 6)\", c, 1)\n"
    "    return (c % 3 == 0 ? Item(-c) : o, a, b) }\n"
    "typealias SendDone = @convention(block) (NSString?, Int, Bool, NSError?) -> Void\n"
    "typealias SendFn = @convention(c) (AnyObject, Int, Int, NSString, Bool, Double, SendDone?) -> Void\n"
    "typealias WideDone = @convention(block) (Item, Int, Float) -> Void\n"
    "typealias WideFn = @convention(c) (Int, Int, Int8, Float, Int, Int, Item, NSString, Int16, Bool, Int32, Int8, Int, Double, Item?, WideDone?) -> Void\n"
    "typealias QuietFn = @convention(c) (AnyObject, Int, (@convention(block) (NSError?) -> Void)?) -> Void\n"
    "func test() async throws {\n"
    "    let f = unsafeBitCast(a1(), to: SendFn.self), g = unsafeBitCast(a2(), to: WideFn.self), h = unsafeBitCast(a3(), to: QuietFn.self)\n"
    "    for n in 0..<40 {\n"
    "        let o = Obj(n)\n"
    "        let got: String = await withCheckedContinuation { c in\n"
    "            f(o, 0, n, \"text number \\(n)\" as NSString, n % 3 == 0, 1.5) { s, i, b, e in c.resume(returning: \"\\(s as String? ?? \"nil\") \\(i) \\(b) \\(e.map { \"\\($0 as Error)\" } ?? \"nil\")\") } }\n"
    "        same(got, n % 5 == 0 ? \"nil 0 false \\(E2(m: \"text number \\(n)\", n: n))\" : \"text number \\(n) \\(n % 3 == 0) 1.5 \\(n) \\(n * 2) \\(n % 3 != 0) nil\", n, 2)\n"
    /* Int instead of Int8 shows whether the argument was extended to 32 bits. */
    "        let w: String = await withCheckedContinuation { c in\n"
    "            g(0, 0, Int8(-n), 0.5, n, 2, Item(n), \"s\\(n)\" as NSString, Int16(-n), true, Int32(-n), -3, 4, 0.25, n % 2 == 0 ? nil : Item(6)) { o, a, b in\n"
    "                c.resume(returning: \"\\(o.n) \\(Int32(truncatingIfNeeded: a)) \\(b)\") } }\n"
    "        same(w, \"\\(n % 3 == 0 ? -n : n) \\(-n) 0.5\", n, 3)\n"
    "        let q: Bool = await withCheckedContinuation { c in h(o, 0) { e in c.resume(returning: e == nil) } }\n"
    "        expect(q == (n % 2 == 1), n)\n"
    "        f(o, 0, n, \"dropped\", true, 1, nil); h(Obj(n), 0, nil)\n"
    "        g(0, 0, Int8(-n), 0.5, n, 2, Item(n), \"s\\(n)\" as NSString, Int16(-n), true, Int32(-n), -3, 4, 0.25, n % 2 == 0 ? nil : Item(6), nil)\n"
    "    }\n"
    "}\n";

/* ---- Pieces and refusals, without a client ---- */

static void test_refusals(void) {
    AfLanes l = {0};
    af_lanes_add(&l, 0, 2, true); af_lanes_add(&l, 2, 1, false); af_lanes_add(&l, 4, 2, false);
    CHECK(!af_lanes_finish(&l));        /* the joined integers would cover the float */
    af_lanes_free(&l);
    af_lanes_add(&l, 4, 2, false); af_lanes_add(&l, 0, 2, false);
    CHECK(!af_lanes_finish(&l));
    af_lanes_free(&l);
    af_lanes_add(&l, 2, 4, false);
    CHECK(!af_lanes_finish(&l));
    af_lanes_free(&l);
    af_lanes_add(&l, 1, 1, false); af_lanes_add(&l, 2, 2, false); af_lanes_add(&l, 8, 4, true);
    CHECK(af_lanes_finish(&l) && l.count == 2 && l.at[0].offset == 0 && l.at[0].size == 4 && l.at[0].bytes == 4);
    af_lanes_free(&l);

    AfSlotType mixed = slot_type(T_SM, true), any_struct = {0}, s = st(T_INT);
    CgAbiType with_any = STRUCT(CG_ABI_ANY);
    any_struct.type.abi = &with_any;
    AfSlotType first_self[] = { self(T_OBJ), s };
    AfSlotType shared[] = { st(T_HALF), st(T_INT16), st(T_INT32) };
    AfSlotType seven[] = { s, s, s, s, s, s, s, st(T_WIDE) };
    /* These would go by address on their own in a list of results, or not at all: a
     * struct { any: Any, n: Int } and an optional existential. Alone they do anyway. */
    CgAbiType any_int = STRUCT(CG_ABI_ANY, CG_ABI_INT), exist = { .kind = CG_ABI_PROTO_EXIST }, maybe;
    CgAbiLayout maybe_layout;
    cg_abi_layout_optional(&exist, &maybe_layout);
    maybe = cg_abi_type_enum_val(&maybe_layout);
    AfSlotType doubt[] = { { .type = { .abi = &any_int } }, s, { .type = { .abi = &maybe } }, s };
    AfLanes far = {0}, open = {0}, right = {0};
    af_lanes_add(&far, 0, 8, false); af_lanes_add(&far, 8, 8, false);
    CHECK(af_lanes_finish(&far));
    CgAbiType pair = STRUCT(CG_ABI_INT8, CG_ABI_INT8);
    af_lanes_add(&open, 0, 1, false); af_lanes_add(&open, 1, 1, false);
    af_lanes_add(&right, 0, 1, false); af_lanes_add(&right, 1, 1, false);
    CHECK(af_lanes_finish(&right));
    AfSlotType beyond = s, unfinished = { .type = { .abi = &pair }, .lanes = &open }, finished = unfinished;
    beyond.lanes = &far;
    finished.lanes = &right;
    const AfSignature good[] = {
        { .results = doubt, .nresults = 1 }, { .params = doubt, .nparams = 1 },
        { .results = doubt + 2, .nresults = 1 }, { .params = &finished, .nparams = 1 },
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); ++i) {
        CgModule *mod = malloc(sizeof(*mod));
        CHECK(mod);
        cg_mod_init(mod, "Good");
        AfPlan p;
        CHECK(af_plan(&mod->me, &good[i], &p) && p.nplaces == 1 && p.places[0].reg == 0);
        af_plan_free(&p);
        cg_mod_free(mod);
        free(mod);
    }
    const AfSignature bad[] = {
        { .results = doubt, .nresults = 2 },
        { .results = doubt + 2, .nresults = 2 },
        { .params = &beyond, .nparams = 1 },
        { .params = &unfinished, .nparams = 1 },
        { .params = &mixed, .nparams = 1 },
        { .params = &any_struct, .nparams = 1 },
        { .params = first_self, .nparams = 2 },
        { .params = first_self, .nparams = 1, .context = true },
        { .nparams = -1 },
        { .params = seven, .nparams = 8 },
        { .results = shared, .nresults = 3 },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        CgModule *mod = malloc(sizeof(*mod));
        CHECK(mod);
        cg_mod_init(mod, "Bad");
        AfPlan p;
        CHECK(!af_plan(&mod->me, &bad[i], &p) && !me_ok(&mod->me));
        af_plan_free(&p);
        cg_mod_free(mod);
        free(mod);
    }
    af_lanes_free(&far); af_lanes_free(&open); af_lanes_free(&right);

    /* An async callee cannot read our native stack, a synchronous one can. */
    for (int i = 0; i < 2; ++i) {
        CgModule *mod = malloc(sizeof(*mod));
        CHECK(mod);
        cg_mod_init(mod, "Native");
        AfModule m;
        af_module_init(&m, mod);
        AfPlan none, takes;
        AfSlotType wide = st(T_S5);
        CHECK(af_plan(&mod->me, &(AfSignature){ 0 }, &none));
        CHECK(af_plan(&mod->me, &(AfSignature){ .params = &wide, .nparams = 1, .synchronous = i }, &takes));
        AfFunc *f = af_begin(&m, &(AfOptions){ .symbol = "_f", .linkage = AF_PUBLIC, .stack_bytes = 64 });
        CHECK(f);
        AfValue native = af_value((AfMem){ 31, 0 });
        af_invoke(f, &takes, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = "_g" }, &(AfCallArgs){ .params = &native });
        CHECK(me_ok(&mod->me) == (i == 1));
        af_return(f);
        CHECK(af_end(f) == (i == 1));
        /* After an error nothing can be entered, and freeing the arguments is safe. */
        if (!i) {
            AfArgs in;
            CHECK(!af_enter_plan(&m, &none, "_h", AF_PUBLIC, &in) && !in.params);
            af_args_free(&in);
        }
        af_plan_free(&none); af_plan_free(&takes);
        af_module_free(&m);
        cg_mod_free(mod);
        free(mod);
    }
    AfPlan typed;
    AfSlotType number = st(T_INT);
    for (int i = 0; i < 8; ++i) {
        CgModule *mod = malloc(sizeof(*mod));
        CHECK(mod);
        cg_mod_init(mod, "Bad");
        AfModule m;
        af_module_init(&m, mod);
        AfCompletion c;
        static const AfCArg odd = { AF_C_INTEGER, 3, false }, half = { AF_C_FLOAT, 2, false };
        bool ok = i < 4 ? af_completion_define(&m, &c, "_bad", i == 0 ? &odd : i == 1 ? &half : c_args,
                                               i == 3 ? 1000 : 1, i == 2, NULL) : false;
        if (i < 4) af_completion_free(&c);
        /* The same name for two boxes or two handlers. */
        for (int k = 0; k < 2 && i == 6; ++k) {
            AfBox box;
            AfCapture word = { st(T_INT).type, 0 };
            ok = af_box_define(&m, &box, "_twice", &word, k);
            CHECK(ok == !k);
            af_box_free(&box);
        }
        for (int k = 0; k < 2 && i == 7; ++k) {
            ok = af_completion_define(&m, &c, "_twice", c_args, k + 1, false, NULL);
            CHECK(ok == !k);
            af_completion_free(&c);
        }
        if (i == 4 || i == 5) {
            /* A typed error, and a string without its bridge. */
            AfSlotType error = st(T_E1), string = st(T_STRING);
            CHECK(af_plan(&mod->me, &(AfSignature){ .params = &number, .nparams = 1, .results = &string, .nresults = i == 5,
                                                    .error = i == 4 ? AF_TYPED_ERROR : AF_NO_ERROR, .error_type = error }, &typed));
            ok = af_export_completion(&m, &(AfExport){ .symbol = "_bad", .method = &typed, .args = c_args,
                .callee = { .kind = AF_CALLEE_SYMBOL, .symbol = "_xTu" }, .results = &c_args[C_OBJ] });
            af_plan_free(&typed);
        }
        CHECK(!ok && !me_ok(&mod->me));
        CHECK(i != 6 || strstr(me_error(&mod->me), "already defined"));
        CHECK(i != 7 || strstr(me_error(&mod->me), "already defined"));
        af_module_free(&m);
        cg_mod_free(mod);
        free(mod);
    }
    puts("refusals: passed");
}

/* ---- Harness ---- */

static const char prelude[] =
    "import Foundation\n"
    "nonisolated(unsafe) var alive = 0\n"
    "let lock = NSLock()\n"
    "final class Token: Sendable {\n"
    "    let one = 1\n"
    "    init() { lock.withLock { alive += 1 } }\n"
    "    deinit { lock.withLock { alive -= 1 } }\n"
    "}\n"
    "func expect(_ ok: Bool, _ tag: Int = 0, line: Int = #line) {\n"
    "    if !ok { print(\"failed at line \\(line), tag \\(tag)\"); exit(1) }\n"
    "}\n"
    "func same(_ a: String, _ b: String, _ id: Int, _ part: Int, line: Int = #line) {\n"
    "    if a != b { print(\"failed at line \\(line), case \\(id), part \\(part): got \\(a), want \\(b)\"); exit(1) }\n"
    "}\n"
    "protocol Q { static func mk(_ s: Int) -> Self; var sh: String { get } }\n"
    "func sh_T<T: Q>(_ t: T) -> String { t.sh }\n"
    "public final class Obj: Q, @unchecked Sendable { let n: Int, t = Token(); init(_ n: Int) { self.n = n }\n"
    "    static func mk(_ s: Int) -> Self { Self(s) }; var sh: String { \"o\\(n)\" } }\n"
    "public struct S3: Q { var a: Int8, b: Int16, c: Int32; static func mk(_ s: Int) -> S3 { mk_S3(s) }; var sh: String { sh_S3(self) } }\n"
    "public struct SM { var a: Int, b: Double, c: Float }\n"
    "public struct SF { var a: Float, b: Int8, c: Int8, d: Double }\n"
    "public struct S2 { var m: String, n: Int }\n"
    "public struct S5: Q { var a: String, b: Obj, c: Int, d: Int; static func mk(_ s: Int) -> S5 { mk_S5(s) }; var sh: String { sh_S5(self) } }\n"
    "public struct V3 { var x: Float, y: Float, z: Float }\n"
    "public enum EN { case s(String), i(Int) }\n"
    "public struct Empty {}\n"
    "public struct Weak { weak var o: Obj?; var n = 7 }\n"
    "public struct E1: Error { var n: Int }\n"
    "public struct E2: Error { var m: String, n: Int }\n"
    "public struct ED: Error { var d: Double }\n"
    "public struct E5: Error { var m: String, a: Int, b: Int, c: Int }\n"
    "public enum EE: Error { case a, b, c }\n"
    "func mk_Int(_ s: Int) -> Int { s &* 0x123456789ABCDEF }\nfunc sh_Int(_ v: Int) -> String { \"\\(v)\" }\n"
    "func mk_Int8(_ s: Int) -> Int8 { Int8(truncatingIfNeeded: s * 37 - 60) }\nfunc sh_Int8(_ v: Int8) -> String { \"\\(v)\" }\n"
    "func mk_Int16(_ s: Int) -> Int16 { Int16(truncatingIfNeeded: s * 3001 - 30000) }\nfunc sh_Int16(_ v: Int16) -> String { \"\\(v)\" }\n"
    "func mk_Int32(_ s: Int) -> Int32 { Int32(truncatingIfNeeded: s &* 0x7654321) }\nfunc sh_Int32(_ v: Int32) -> String { \"\\(v)\" }\n"
    "func mk_Bool(_ s: Int) -> Bool { s % 2 == 0 }\nfunc sh_Bool(_ v: Bool) -> String { \"\\(v)\" }\n"
    "func mk_Float(_ s: Int) -> Float { Float(s) * 1.5 }\nfunc sh_Float(_ v: Float) -> String { \"\\(v)\" }\n"
    "func mk_Double(_ s: Int) -> Double { Double(s) / 3 }\nfunc sh_Double(_ v: Double) -> String { \"\\(v)\" }\n"
    "func mk_String(_ s: Int) -> String { String(repeating: \"é\\(s)\", count: s % 9) }\nfunc sh_String(_ v: String) -> String { v }\n"
    "func mk_Obj(_ s: Int) -> Obj { Obj(s) }\nfunc sh_Obj(_ v: Obj) -> String { \"o\\(v.n)\" }\n"
    "func mk_Array(_ s: Int) -> [Int] { Array(0..<(s % 7)) }\nfunc sh_Array(_ v: [Int]) -> String { \"\\(v)\" }\n"
    "func mk_Opt(_ s: Int) -> Double? { s % 3 == 0 ? nil : Double(s) }\nfunc sh_Opt(_ v: Double?) -> String { \"\\(v as Any)\" }\n"
    "func mk_S3(_ s: Int) -> S3 { S3(a: mk_Int8(s), b: mk_Int16(s), c: mk_Int32(s)) }\nfunc sh_S3(_ v: S3) -> String { \"\\(v.a),\\(v.b),\\(v.c)\" }\n"
    "func mk_SM(_ s: Int) -> SM { SM(a: mk_Int(s), b: mk_Double(s), c: mk_Float(s)) }\nfunc sh_SM(_ v: SM) -> String { \"\\(v)\" }\n"
    "func mk_SF(_ s: Int) -> SF { SF(a: mk_Float(s), b: mk_Int8(s), c: mk_Int8(s + 1), d: mk_Double(s)) }\nfunc sh_SF(_ v: SF) -> String { \"\\(v)\" }\n"
    "func mk_S2(_ s: Int) -> S2 { S2(m: mk_String(s), n: s) }\nfunc sh_S2(_ v: S2) -> String { \"\\(v)\" }\n"
    "func mk_S5(_ s: Int) -> S5 { S5(a: mk_String(s), b: Obj(s), c: s, d: -s) }\nfunc sh_S5(_ v: S5) -> String { \"\\(v.a),\\(v.b.n),\\(v.c),\\(v.d)\" }\n"
    "func mk_V3(_ s: Int) -> V3 { V3(x: Float(s), y: 2, z: -1) }\nfunc sh_V3(_ v: V3) -> String { \"\\(v)\" }\n"
    "func mk_EN(_ s: Int) -> EN { s % 2 == 0 ? .s(mk_String(s)) : .i(s) }\nfunc sh_EN(_ v: EN) -> String { \"\\(v)\" }\n"
    "func mk_Any(_ s: Int) -> Any { s % 2 == 0 ? mk_S2(s) : s }\nfunc sh_Any(_ v: Any) -> String { \"\\(v)\" }\n"
    "func mk_Fn(_ s: Int) -> @Sendable (Int) -> Int { let o = Obj(s); return { $0 + o.n } }\nfunc sh_Fn(_ v: @Sendable (Int) -> Int) -> String { \"\\(v(5))\" }\n"
    "func mk_Empty(_ s: Int) -> Empty { Empty() }\nfunc sh_Empty(_ v: Empty) -> String { \"e\" }\n"
    "func mk_Int128(_ s: Int) -> Int128 { Int128(s) << 77 + Int128(s) }\nfunc sh_Int128(_ v: Int128) -> String { \"\\(v)\" }\n"
    "func mk_Simd(_ s: Int) -> SIMD4<Float> { SIMD4(Float(s), 1, 2, 3) }\nfunc sh_Simd(_ v: SIMD4<Float>) -> String { \"\\(v)\" }\n"
    "func mk_Float16(_ s: Int) -> Float16 { Float16(s) / 2 }\nfunc sh_Float16(_ v: Float16) -> String { \"\\(v)\" }\n"
    "let pinned = Obj(1)\n"
    "func mk_Weak(_ s: Int) -> Weak { Weak(o: s % 2 == 0 ? pinned : nil, n: s) }\nfunc sh_Weak(_ v: Weak) -> String { \"\\(v.o.map { $0.n } ?? -1),\\(v.n)\" }\n"
    "func mk_E1(_ s: Int) -> E1 { E1(n: s) }\nfunc mk_E2(_ s: Int) -> E2 { E2(m: mk_String(s), n: s) }\n"
    "func mk_ED(_ s: Int) -> ED { ED(d: Double(s)) }\nfunc mk_E5(_ s: Int) -> E5 { E5(m: mk_String(s), a: s, b: 2, c: 3) }\n"
    "func mk_EE(_ s: Int) -> EE { [EE.a, .b, .c][s % 3] }\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        _ = pinned\n"
    "        try await test()\n"
    "        for _ in 0..<100 where lock.withLock({ alive }) != 1 { try await Task.sleep(nanoseconds: 1_000_000) }\n"
    "        expect(lock.withLock { alive } == 1, alive)\n"
    "        print(\"client passed\")\n"
    "    }\n"
    "}\n";

typedef struct {
    const char *name;
    int index;
    void (*emit)(AfModule *);
    const char *client;
    void (*extra)(FILE *);
} Part;

static const Part parts[] = {
    { "signatures0", 0, emit_signatures, "", client_signatures },
    { "signatures1", 1, emit_signatures, "", client_signatures },
    { "signatures2", 2, emit_signatures, "", client_signatures },
    { "signatures3", 3, emit_signatures, "", client_signatures },
    { "signatures4", 4, emit_signatures, "", client_signatures },
    { "dispatch", 0, emit_dispatch, client_dispatch, NULL },
    { "closures", 0, emit_closures, client_closures, NULL },
    { "imports", 0, emit_imports, client_imports, NULL },
    { "exports", 0, emit_exports, client_exports, NULL },
};
enum { NPARTS = sizeof(parts) / sizeof(parts[0]), JOBS = 6 };

static void write_object(const Part *part, bool poison, const char *path) {
    CgModule *mod = malloc(sizeof(*mod));
    assert(mod);
    cg_mod_init(mod, "Native");
    AfModule m;
    af_module_init(&m, mod);
    m.poison = poison;
    part->emit(&m);
    af_task_support(&m);
    af_module_finish(&m);
    if (!me_ok(&mod->me)) fprintf(stderr, "%s: %s\n", part->name, me_error(&mod->me));
    CHECK(me_ok(&mod->me) && cg_mod_write_obj(mod, path, CG_PLAT_MACOS));
    af_module_free(&m);
    cg_mod_free(mod);
    free(mod);
}

static void shell(const char *command) {
    if (system(command) == 0) return;
    fprintf(stderr, "failed: %s\n", command);
    system("grep -E '^Client.*error:|failed|Fatal|leaks for|^Undef|^  \"' log | head -8 1>&2 || tail -8 log 1>&2");
    exit(1);
}

static void run_part(const Part *part, bool emit_only) {
    char dir[64];
    snprintf(dir, sizeof(dir), "async_call.%s.XXXXXX", part->name);
    CHECK(mkdtemp(dir) && !chdir(dir));
    current_part = part->index;
    write_object(part, false, "plain.o");
    write_object(part, true, "poison.o");
    FILE *out = fopen("Client.swift", "w");
    CHECK(out && fputs(prelude, out) >= 0 && fputs(part->client, out) >= 0);
    if (part->extra) part->extra(out);
    CHECK(!fclose(out));
    if (emit_only) { printf("%s: %s\n", part->name, dir); return; }
    static const char *const levels[] = { "-Onone", "-O" }, *const objects[] = { "plain", "poison" };
    for (int i = 0; i < 2; ++i) {
        char command[512];
        snprintf(command, sizeof(command), "swiftc -swift-version 6 -module-name Client -parse-as-library %s -c "
                 "Client.swift -o client%d.o > log 2>&1", levels[i], i);
        shell(command);
        for (int j = 0; j < 2; ++j) {
            snprintf(command, sizeof(command), "swiftc client%d.o %s.o %s -o run > log 2>&1", i, objects[j],
                     j ? "-Xlinker -dead_strip" : "");
            shell(command);
            shell("perl -e 'alarm 60; exec @ARGV' leaks -quiet -atExit -- ./run > log 2>&1; "
                  "r=$?; [ $r = 0 ] || echo failed with status $r >> log; "
                  "grep -q 'client passed' log && grep -q ' 0 leaks for 0 total leaked bytes' log");
        }
        /* A handler that is called twice must stop the program. */
        if (part->emit == emit_imports)
            shell("! (perl -e 'alarm 20; exec @ARGV' ./run twice; exit $?) > log 2>&1 && grep -q 'CONTINUATION MISUSE: "
                  "_createCheckedThrowingContinuation(_:) tried to resume its continuation more than once' log");
        printf("%s %s: passed, plain and poisoned, 0 leaks\n", part->name, levels[i]);
    }
    char command[96];
    CHECK(!chdir(".."));
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    shell(command);
}

int main(int argc, char **argv) {
    bool emit_only = false, wanted[NPARTS] = { false }, any = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--emit-only")) { emit_only = true; continue; }
        int k = 0;
        while (k < NPARTS && strcmp(parts[k].name, argv[i])) ++k;
        if (k == NPARTS) { fprintf(stderr, "unknown part %s\n", argv[i]); return 2; }
        wanted[k] = any = true;
    }
    make_types();
    if (!any && !emit_only) test_refusals();
    int running = 0, failed = 0;
    for (int i = 0; i <= NPARTS; ++i) {
        int status;
        while (running && (running == JOBS || i == NPARTS)) {
            CHECK(wait(&status) > 0);
            running--;
            failed += status != 0;
        }
        if (i == NPARTS || (any && !wanted[i])) continue;
        fflush(NULL);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) { run_part(&parts[i], emit_only); fflush(NULL); _exit(0); }
        running++;
    }
    for (int i = 0; i < NTYPES; ++i) af_lanes_free(&types[i].lanes);
    puts(failed ? "async call tests FAILED" : "async call tests passed");
    return failed != 0;
}
