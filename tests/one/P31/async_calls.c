/*
 * Async functions against the stock compiler.
 *
 *   async_calls lib|client|work|relay SEED COUNT      Swift sources, on stdout: the library, the program, and the two
 *                                                     sides of each call
 *   async_calls callee|caller SEED COUNT OUT.o [lines|time]   the two sides from us, with poisoned registers and
 *                                                     checked by gate_check; or with line numbers; or how long it takes
 *
 * relay_k calls work_k twice, with its own parameters in reverse. In between and in work_k the task is suspended.
 * Every function writes down what it got, so the output is the same whoever wrote relay_k and work_k.
 */
#include "../P27/ir_fixture.h"
#include "dcl_in.h"
#include "em_internal.h"
#include "gate.h"
#include "gate_expected.h"
#include "tl.h"
#include <time.h>

enum { MAX_FIELDS = 8, MAX_PARAMS = 14, MAX_RESULTS = 3, MAX_KINDS = 60, MAX_CALLS = 400 };

/* ---- What is passed ---- */

static const struct { char code; const char *swift, *builtin; uint32_t size; } codes[] = {
    {'i', "Int64", "Int64", 8}, {'w', "Int32", "Int32", 4}, {'h', "Int16", "Int16", 2}, {'b', "Int8", "Int8", 1},
    {'B', "Bool", "Int1", 1}, {'f', "Float", "FPIEEE32", 4}, {'d', "Double", "FPIEEE64", 8},
    {'q', "UInt128", "Int128", 16}, {'v', "SIMD4<Float>", "Vec4xFPIEEE32", 16},
};
enum { CODES = sizeof(codes) / sizeof(codes[0]), BOOL = 4,
       OBJECT = 100, GENERIC, INOUT };     /* a class reference; T by address; inout Int64 */
typedef struct Kind { char fields[MAX_FIELDS + 1]; uint32_t size, align; const Ty *ty; } Kind;
static Kind kinds[MAX_KINDS];               /* the first ones are the scalars themselves */
enum { KINDS = 40 };

typedef enum { NO_ERROR, ANY_ERROR, TYPED_ERROR, GENERIC_ERROR } Fails;
typedef struct Call {
    uint32_t param[MAX_PARAMS], params, result[MAX_RESULTS], results;   /* a result is the number of a parameter */
    Fails fails;
    uint32_t error;                         /* its kind */
    bool generic;
} Call;
static Call calls[MAX_CALLS];
static uint32_t call_count, state;

static uint32_t rnd(uint32_t n) {
    state = state * 1103515245u + 12345u;
    return (state >> 16) % n;
}
static uint32_t up(uint32_t n, uint32_t align) { return (n + align - 1) & ~(align - 1); }
static uint32_t code_of(char c) {
    for (uint32_t i = 0; i < CODES; ++i)
        if (codes[i].code == c) return i;
    exit(3);
}

/* swiftc -Onone stores the halves of an Int128 that goes on the stack of an async call 16 bytes apart and reads them, as
 * at -O, 8 bytes apart. So with NO_SPLIT=1 a call that may need the stack has none. */
static uint32_t words(uint32_t kind, bool *split) {
    if (kind >= KINDS) return kind == GENERIC ? 3 : 1;
    if (strchr(kinds[kind].fields, 'q')) *split = true;
    return (uint32_t)strlen(kinds[kind].fields) * 2;
}
static void without_split(Call *c) {
    bool split = false;
    uint32_t n = 5;
    for (uint32_t i = 0; i < c->params; ++i) n += words(c->param[i], &split);
    if (c->fails == TYPED_ERROR) n += words(c->error, &split);
    if (!split || n <= 8) return;
    for (uint32_t i = 0; i < c->params; ++i) if (c->param[i] < KINDS && strchr(kinds[c->param[i]].fields, 'q')) c->param[i] = 0;
    if (strchr(kinds[c->error].fields, 'q')) c->error = CODES;
}

static void make(uint32_t seed, uint32_t count) {
    static const char *const fixed[] = {
        "ii", "iiii", "iiiii", "ddd", "ddddd", "idid", "bbbbbbbb", "Bhw", "", "vvvvv", "iq", "Bbh", "b", "f", "dqi", "iidd",
    };
    state = seed;
    for (uint32_t k = 0; k < KINDS; ++k) {
        Kind *t = &kinds[k];
        if (k < CODES) t->fields[0] = codes[k].code;
        else if (k - CODES < sizeof(fixed) / sizeof(fixed[0])) strcpy(t->fields, fixed[k - CODES]);
        else for (uint32_t i = 0, n = 1 + rnd(MAX_FIELDS); i < n; ++i) t->fields[i] = codes[rnd(CODES)].code;
        t->align = 1;
        for (const char *c = t->fields; *c; ++c) {
            uint32_t size = codes[code_of(*c)].size;
            t->size = up(t->size, size) + size;
            if (size > t->align) t->align = size;
        }
    }
    call_count = count;
    for (uint32_t k = 0; k < count; ++k) {
        Call *c = &calls[k];
        if (k < 3) {                        /* integers only, then more than there are registers */
            c->params = k == 2 ? 12 : k + 1;
            c->results = 1;
            continue;
        }
        c->params = rnd(k % 7 ? 6 : MAX_PARAMS + 1);
        c->fails = (Fails)rnd(4);
        c->error = CODES + rnd(KINDS - CODES);
        for (uint32_t i = 0; i < c->params; ++i) {
            uint32_t r = rnd(12);
            c->param[i] = r < 4 ? rnd(CODES) : r < 8 ? CODES + rnd(KINDS - CODES) : r == 8 ? OBJECT : r == 9 ? INOUT : r == 10 ? GENERIC : 0;
            c->generic |= c->param[i] == GENERIC;
        }
        for (uint32_t i = 0, n = c->params ? rnd(MAX_RESULTS + 1) : 0; i < n; ++i) {
            uint32_t r = rnd(c->params);
            if (c->param[r] != INOUT) c->result[c->results++] = r;
        }
        if (getenv("NO_SPLIT")) without_split(c);
    }
}

/* ---- The Swift sources ---- */

static const char *shape_of(uint32_t k) { return k % 3 == 0 ? "Small" : k % 3 == 1 ? "Boxed" : "Large"; }

static void type_name(uint32_t kind, char *out) {
    if (kind < CODES) strcpy(out, codes[kind].swift);
    else if (kind < KINDS) snprintf(out, 32, "T%u", kind);
    else strcpy(out, kind == OBJECT ? "Node" : kind == GENERIC ? "T" : "inout Int64");
}

static void scalar_text(uint32_t code, uint32_t n) {
    switch (codes[code].code) {
    case 'i': printf("%llu", 0x0102030405060708ull + n * 0x1111111111ull); break;
    case 'w': printf("-%u", 70000 + n); break;
    case 'h': printf("-%u", 300 + n); break;
    case 'b': printf("-%u", n % 100 + 1); break;
    case 'B': printf("%s", n & 1 ? "true" : "false"); break;
    case 'f': case 'd': printf("%u.25", n); break;
    case 'q': printf("(UInt128(%u) << 65 | %u)", n + 1, n); break;
    default: printf("[%u, %u.5, 3, -%u]", n, n, n + 1);
    }
}

static void value_text(uint32_t kind, uint32_t k, uint32_t n) {
    if (kind == OBJECT) printf("Node(%u)", n);
    else if (kind == GENERIC) printf("%s(%u)", shape_of(k), n);
    else if (kind == INOUT) printf("&io%u", n);
    else if (kind < CODES) scalar_text(kind, n);
    else {
        printf("T%u(", kind);
        for (uint32_t i = 0; kinds[kind].fields[i]; ++i) {
            printf("%s", i ? ", " : "");
            scalar_text(code_of(kinds[kind].fields[i]), n + 5 * i);
        }
        printf(")");
    }
}

static void write_library(void) {
    printf("nonisolated(unsafe) var entries: [String] = []\n"
           "public func taken() -> [String] { defer { entries = [] }; return entries }\n"
           "nonisolated(unsafe) public var nodes = 0\n"
           "public final class Node: CustomStringConvertible, @unchecked Sendable {\n"
           "    let n: Int\n    public init(_ n: Int) { self.n = n; nodes += 1 }\n    deinit { nodes -= 1 }\n"
           "    public var description: String { \"Node \\(n)\" }\n}\n"
           "public protocol Shape { var name: String { get } }\n"
           "public struct Small: Shape { let n: Int32; public init(_ n: Int32) { self.n = n }; public var name: String { \"small \\(n)\" } }\n"
           "public final class Boxed: Shape { let n: Node; public init(_ n: Int) { self.n = Node(n) }; public var name: String { \"boxed \\(n)\" } }\n"
           "public struct Large: Shape { let a, b, c, d: Int; let n: Node, m: Node\n"
           "    public init(_ n: Int) { (a, b, c, d) = (n, n + 1, n + 2, n + 3); self.n = Node(n); m = Node(n + 1) }\n"
           "    public var name: String { \"large \\(a) \\(b) \\(c) \\(d) \\(n) \\(m)\" } }\n"
           "public struct Plain: Error { let n: Int64 }\n"
           "public actor Other { var n = 0; public init() {}; func next() -> Int { n += 1; return n } }\n"
           "let other = Other()\n"
           "@_silgen_name(\"m_pause\") public func pause(_ n: Int64) async {\n"
           "    if n %% 3 == 0 { await Task.yield() } else if n %% 3 == 1 { _ = await other.next() }\n"
           "    entries.append(\"pause \\(n)\")\n}\n"
           "@_silgen_name(\"m_error\") public func makeError(_ n: Int64) -> any Error { Plain(n: n) }\n"
           "@_silgen_name(\"m_node\") public func note(_ x: Node) { entries.append(\"\\(x)\") }\n"
           "@_silgen_name(\"m_shape\") public func note<T: Shape>(_ x: T) { entries.append(x.name) }\n"
           "@_silgen_name(\"m_bump\") public func bump(_ x: inout Int64) { x += 1; entries.append(\"io \\(x)\") }\n"
           "@_silgen_name(\"m_many\") public func many(_ a: Int64, _ b: Int64, _ c: Int64, _ d: Int64, _ e: Int64, _ f: Int64, _ g: Int64, _ h: Int64, _ i: Int64, _ j: Int64, _ k: Int64) {\n"
           "    entries.append(\"\\([a, b, c, d, e, f, g, h, i, j, k])\")\n}\n"
           "@_silgen_name(\"m_room\") public func room(_ p: UnsafeRawPointer, _ x: Int64) {\n"
           "    entries.append(\"\\(Int(bitPattern: p) %% 64) \\(p.load(as: Int64.self) == x)\")\n}\n");
    for (uint32_t k = 0; k < KINDS; ++k) {
        char name[32];
        type_name(k, name);
        if (k >= CODES) {
            printf("public struct T%u: Error {\n", k);
            for (uint32_t i = 0; kinds[k].fields[i]; ++i) printf("    public var f%u: %s\n", i, codes[code_of(kinds[k].fields[i])].swift);
            printf("    public init(");
            for (uint32_t i = 0; kinds[k].fields[i]; ++i) printf("%s_ f%u: %s", i ? ", " : "", i, codes[code_of(kinds[k].fields[i])].swift);
            printf(") {");
            for (uint32_t i = 0; kinds[k].fields[i]; ++i) printf(" self.f%u = f%u;", i, i);
            printf(" }\n}\n");
        }
        printf("@_silgen_name(\"m_note%u\") public func note(_ x: %s) { entries.append(\"\\(x)\") }\n", k, name);
    }
}

/* `func work3<T: Shape>(...) async throws -> R`, for the relay with the parameters in reverse. */
static void signature(uint32_t k, bool relay) {
    const Call *c = &calls[k];
    char name[32], error[32];
    type_name(c->error, error);
    printf("@_silgen_name(\"%s_%u\") %sfunc %s%u", relay ? "relay" : "work", k, relay ? "public " : "public ", relay ? "relay" : "work", k);
    if (c->generic || c->fails == GENERIC_ERROR)
        printf("<%s%s%s>", c->generic ? "T: Shape" : "", c->generic && c->fails == GENERIC_ERROR ? ", " : "", c->fails == GENERIC_ERROR ? "E: Error" : "");
    printf("(");
    uint32_t n = c->params + 2;
    for (uint32_t at = 0, printed = 0; at < n; ++at) {
        uint32_t i = relay ? n - 1 - at : at;
        if (i == c->params) {
            if (c->fails < TYPED_ERROR) continue;
            printf("%s_ e: %s", printed++ ? ", " : "", c->fails == TYPED_ERROR ? error : "E");
        } else if (i > c->params) printf("%s_ fail: Bool", printed++ ? ", " : "");
        else {
            type_name(c->param[i], name);
            printf("%s_ a%u: %s", printed++ ? ", " : "", i, name);
        }
    }
    printf(") async");
    if (c->fails == ANY_ERROR) printf(" throws");
    if (c->fails >= TYPED_ERROR) printf(" throws(%s)", c->fails == TYPED_ERROR ? error : "E");
    if (c->results) printf(" -> ");
    if (c->results > 1) printf("(");
    for (uint32_t i = 0; i < c->results; ++i) {
        type_name(c->param[c->result[i]], name);
        printf("%s%s", i ? ", " : "", name);
    }
    if (c->results > 1) printf(")");
}

static void write_work(void) {
    printf("import M\n");
    for (uint32_t k = 0; k < call_count; ++k) {
        const Call *c = &calls[k];
        signature(k, false);
        printf(" {\n    await pause(%u)\n", k);
        for (uint32_t i = 0; i < c->params; ++i) printf(c->param[i] == INOUT ? "    bump(&a%u)\n" : "    note(a%u)\n", i);
        printf("    note(fail)\n");
        if (k % 3 == 0) {
            printf("    many(");
            for (uint32_t i = 0; i < 11; ++i) printf("%s%u", i ? ", " : "", k + i);
            printf(")\n");
        }
        if (c->fails) printf(c->fails == ANY_ERROR ? "    if fail { throw makeError(%u) }\n" : "    if fail { throw e }\n", k);
        if (c->results) {
            printf("    return (");
            for (uint32_t i = 0; i < c->results; ++i) printf("%sa%u", i ? ", " : "", c->result[i]);
            printf(")\n");
        }
        printf("}\n");
    }
}

static void call_text(uint32_t k, const char *fail) {
    const Call *c = &calls[k];
    printf("%sawait work%u(", c->fails ? "try " : "", k);
    for (uint32_t i = 0; i < c->params; ++i) printf(c->param[i] == INOUT ? "&a%u, " : "a%u, ", i);
    printf("%s%s)", c->fails >= TYPED_ERROR ? "e, " : "", fail);
}

static void write_relay(void) {
    printf("import M\n");
    for (uint32_t k = 0; k < call_count; ++k) {
        const Call *c = &calls[k];
        signature(k, false);
        printf("\n");
        signature(k, true);
        printf(" {\n    %s", c->results ? "let r = " : "");
        call_text(k, "false");
        for (uint32_t i = 0; i < c->results; ++i) printf(c->results > 1 ? "\n    note(r.%u)" : "\n    note(r)", i);
        printf("\n    await pause(%u)\n", k + 1);
        if (k % 4 == 1) printf("    var x: Int64 = %u\n    withUnsafeTemporaryAllocation(byteCount: 128, alignment: 64) { $0.storeBytes(of: x, as: Int64.self); room($0.baseAddress!, x) }\n    x += 1\n", k);
        printf("    return ");
        call_text(k, "fail");
        printf("\n}\n");
    }
}

static void write_client(void) {
    printf("import M\n@inline(never) func show<T>(_ x: T) { if let s = x as? any Shape { print(s.name) } else { print(x) } }\n"
           "@inline(never) func done(_ k: Int) { print(k, taken()) }\n");
    for (uint32_t k = 0; k < call_count; ++k) {
        const Call *c = &calls[k];
        signature(k, true);
        printf("\n@inline(never) func run%u(_ fail: Bool) async {\n", k);
        for (uint32_t i = 0; i < c->params; ++i) if (c->param[i] == INOUT) printf("    var io%u: Int64 = %u\n", k + 3 * i, 1000 * k + i);
        printf("    %s%sawait relay%u(fail, ", c->fails ? "do { " : "", c->results ? "let r = try " : "try ", k);
        if (c->fails >= TYPED_ERROR) {
            value_text(c->error, k, k + 50);
            printf(", ");
        }
        for (uint32_t i = c->params; i-- > 0;) {
            value_text(c->param[i], k, k + 3 * i);
            if (i) printf(", ");
        }
        printf(")\n");
        for (uint32_t i = 0; i < c->results; ++i) printf(c->results > 1 ? "    show(r.%u)\n" : "    show(r)\n", i);
        if (c->fails) printf("    } catch { print(\"caught\", error) }\n");
        for (uint32_t i = 0; i < c->params; ++i) if (c->param[i] == INOUT) printf("    show(io%u)\n", k + 3 * i);
        printf("    done(%u)\n}\n", k);
    }
    printf("@main enum Main { static func main() async {\n    for fail in [false, true, false] {\n");
    for (uint32_t k = 0; k < call_count; ++k) printf("        await run%u(fail)\n", k);
    printf("    }\n    print(\"nodes\", nodes)\n} }\n");
}

/* ---- Our objects ---- */

static OneCx *cx;
static IrModule ir;
static const Ty *word, *bit, *object, *failure, *t_param;
static const Dcl *shape, *error_proto;
static IrFunc *pause_func, *error_func, *node_func, *shape_func, *bump_func, *room_func, *many_func, *note_func[KINDS];

/* Until em_meta.c is there: the metadata of a parameter is what the caller passed. */
bool em_metadata(EmFn *e, int reg, const Ty *type) __attribute__((weak));
bool em_metadata(EmFn *e, int reg, const Ty *type) {
    for (uint32_t i = 0; i < e->abi->generic_count; ++i) {
        const AbiGeneric *key = &e->abi->generics[i];
        if (key->kind == ABI_ARG_METADATA && key->type == type) return em_recover(e, reg, key);
    }
    return false;
}
bool em_size_align(EmFn *e, int size_reg, int align_reg, const Ty *type) __attribute__((weak));
bool em_size_align(EmFn *e, int size_reg, int align_reg, const Ty *type) {
    if (!em_metadata(e, 9, type)) return false;
    em_load(e, 9, (EmMem){9, -8}, 8);
    em_load(e, size_reg, (EmMem){9, 64}, 8);
    em_load(e, align_reg, (EmMem){9, 80}, 1);
    em_word(e, 0x91000400u | (uint32_t)align_reg << 5 | (uint32_t)align_reg);
    return true;
}

/* The library of the test: the object check accepts an undefined symbol only from a declaration that lies elsewhere. */
static DclRec library_func = {.d = {.kind = DCL_FUNC, .file = ONE_NO_FILE}};
DclReach dcl_reach(OneCx *in, const Dcl *d) { (void)in; return d == &library_func.d ? DCL_EXTERNAL : DCL_SIBLING; }

static IrFunc *external(const char *symbol, const IrSig *sig) {
    IrFunc *f = ONE_NEW(cx->arena, IrFunc);
    *f = (IrFunc){.module = &ir, .symbol = symbol, .decl = &library_func.d, .linkage = IR_EXTERNAL, .sig = sig, .is_declaration = true, .id = ir.funcs.count};
    *ONE_PUSH(cx->arena, &ir.funcs) = f;
    return f;
}

static const IrSig *simple(const Ty *in, IrConv conv, const IrSlotTy *out, const GenSig *gen, bool async) {
    IrSlotTy param = {.ty = in, .conv = conv};
    return fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .async = async, .generics = gen, .params = &param, .param_count = 1,
                               .results = out, .result_count = out != NULL});
}

static IrValue *more(IrBlock *b, const Ty *ty, IrInst *def) {          /* one more result */
    IrValue *v = value(b, ty, NULL);
    --b->params.count;
    IrValue **all = ONE_NEW_N(cx->arena, IrValue *, def->result_count + 1);
    for (uint32_t i = 0; i < def->result_count; ++i) all[i] = def->results[i];
    all[def->result_count] = v;
    v->def = def;
    v->index = def->result_count++;
    def->results = all;
    return v;
}

static const GenSig *generics_of(const Call *c) {
    static const GenSig *made[4];
    bool fails = c->fails == GENERIC_ERROR;
    uint32_t which = c->generic + 2u * fails;
    if (!which || made[which]) return made[which];
    uint32_t n = c->generic + (uint32_t)fails;
    GenReq reqs[2] = {{.kind = GEN_CONFORMS, .subject = t_param, .proto = shape}, {.kind = GEN_CONFORMS, .subject = ty_param(cx, 0, c->generic, false), .proto = error_proto}};
    GenParam params[2] = {{0}};
    return made[which] = fx_gen(cx, &(GenSig){.params = params, .param_count = n, .depth_counts = &n, .depth_count = 1,
                                              .reqs = c->generic ? reqs : reqs + 1, .req_count = n, .conf_count = n});
}

static const Ty *type_of(uint32_t kind) { return kind < KINDS ? kinds[kind].ty : kind == OBJECT ? object : kind == GENERIC ? t_param : word; }
static IrConv conv_of(uint32_t kind) {
    return kind == OBJECT ? IR_IN_GUARANTEED : kind == GENERIC ? IR_INDIRECT_IN_GUARANTEED : kind == INOUT ? IR_INDIRECT_INOUT : IR_IN_TRIVIAL;
}

static const IrSig *sig_of(const Call *c, bool relay) {
    IrSlotTy params[MAX_PARAMS + 2], results[MAX_RESULTS], error = {.ty = failure, .conv = IR_OUT_OWNED};
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->params; ++i) params[n++] = (IrSlotTy){.ty = type_of(c->param[i]), .conv = conv_of(c->param[i])};
    if (c->fails == TYPED_ERROR) {
        error = (IrSlotTy){.ty = type_of(c->error), .conv = IR_OUT_TRIVIAL};
        params[n++] = (IrSlotTy){.ty = type_of(c->error), .conv = IR_IN_TRIVIAL};
    } else if (c->fails == GENERIC_ERROR) {
        const Ty *e = ty_param(cx, 0, c->generic, false);
        error = (IrSlotTy){.ty = e, .conv = IR_INDIRECT_OUT};
        params[n++] = (IrSlotTy){.ty = e, .conv = IR_INDIRECT_IN_GUARANTEED};
    }
    params[n++] = (IrSlotTy){.ty = bit, .conv = IR_IN_TRIVIAL};
    for (uint32_t i = 0; relay && i < n / 2; ++i) {
        IrSlotTy t = params[i];
        params[i] = params[n - 1 - i];
        params[n - 1 - i] = t;
    }
    for (uint32_t i = 0; i < c->results; ++i) {
        uint32_t kind = c->param[c->result[i]];
        results[i] = (IrSlotTy){.ty = type_of(kind), .conv = kind == OBJECT ? IR_OUT_OWNED : kind == GENERIC ? IR_INDIRECT_OUT : IR_OUT_TRIVIAL};
    }
    return fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .async = true, .generics = generics_of(c), .params = params, .param_count = n,
                               .results = results, .result_count = c->results, .error = c->fails ? &error : NULL});
}

/* The operands of a call: the function, then the arguments. */
static IrInst *apply(IrBlock *b, IrOp op, IrFunc *f, IrValue *const *args, uint32_t count, const Substs *subs) {
    IrInst *ref = append(b, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = f;
    IrValue **in = ONE_NEW_N(cx->arena, IrValue *, count + 1);
    in[0] = value(b, fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = f->sig}, fx_fixed(8, 8)), ref);
    for (uint32_t i = 0; i < count; ++i) in[i + 1] = args[i];
    IrInst *i = append(b, op, in, count + 1);
    i->at.subs = subs;
    if (f->sig->async) i->at.flags = IR_F_AWAIT;
    return i;
}

static const Substs *one_type(const Ty *t) {
    const Substs *same = ty_substs_identity(cx, shape_func->sig->generics);
    CHECK(same->types[0] == t);
    return same;
}

static void note(IrBlock *b, uint32_t kind, IrValue *v) {
    IrFunc *f = kind == OBJECT ? node_func : kind == GENERIC ? shape_func : kind == INOUT ? bump_func : note_func[kind];
    apply(b, IR_APPLY_OP, f, &v, 1, kind == GENERIC ? one_type(v->ty) : NULL);
}

static IrValue *number(IrBlock *b, const Ty *ty, uint32_t n) { return literal(b, ty, one_printf(cx->arena, "%u", n)); }
static void pause_at(IrBlock *b, uint32_t n) { IrValue *v = number(b, word, n); apply(b, IR_APPLY_OP, pause_func, &v, 1, NULL); }
static void on_address(IrBlock *b, IrOp op, IrValue *v) { append(b, op, &v, 1); }
static void copy_address(IrBlock *b, IrValue *from, IrValue *to) { append(b, IR_COPY_ADDR_OP, (IrValue *[]){from, to}, 2)->at.flags = IR_F_INIT; }

static void split(IrInst *term, IrBlock *yes, IrBlock *no) {
    term->at.succ_count = 2;
    term->at.succs = ONE_NEW_N(cx->arena, IrSucc, 2);
    for (uint32_t i = 0; i < 2; ++i) {
        IrBlock *to = i ? no : yes;
        *ONE_PUSH(cx->arena, &to->preds) = term->block;
        term->at.succs[i] = (IrSucc){.block = to, .first = term->operand_count};
    }
}

/* Where the parameters of the source stand: [results by address] [error address] then in order or in reverse. */
static IrValue *param(IrBlock *entry, const Call *c, bool relay, uint32_t i) {
    uint32_t total = c->params + (c->fails >= TYPED_ERROR) + 1, first = entry->params.count - total;
    return entry->params.items[first + (relay ? total - 1 - i : i)];
}

static void work(uint32_t k) {
    const Call *c = &calls[k];
    IrBlock *b = function(&ir, one_printf(cx->arena, "work_%u", k), sig_of(c, false)), *entry = b;
    IrValue *fail = param(b, c, false, c->params + (c->fails >= TYPED_ERROR));
    pause_at(b, k);
    for (uint32_t i = 0; i < c->params; ++i) note(b, c->param[i], param(entry, c, false, i));
    note(b, BOOL, fail);
    if (k % 3 == 0) {                       /* on the stack of the piece, in an async function */
        IrValue *args[11];
        for (uint32_t i = 0; i < 11; ++i) args[i] = number(b, word, k + i);
        apply(b, IR_APPLY_OP, many_func, args, 11, NULL);
    }
    if (c->fails) {
        IrBlock *bad = block(b->func), *good = block(b->func);
        split(append(b, IR_COND_BR_OP, &fail, 1), bad, good);
        if (c->fails == GENERIC_ERROR) {
            copy_address(bad, param(entry, c, false, c->params), entry->params.items[ir_sig_indirect_results(b->func->sig)]);
            append(bad, IR_THROW_OP, NULL, 0);
        } else {
            IrValue *e = c->fails == TYPED_ERROR ? param(entry, c, false, c->params) : NULL;
            if (!e) {
                IrValue *n = number(bad, word, k);
                e = value(bad, failure, apply(bad, IR_APPLY_OP, error_func, &n, 1, NULL));
            }
            append(bad, IR_THROW_OP, &e, 1);
        }
        b = good;
    }
    IrValue *out[MAX_RESULTS];
    uint32_t direct = 0, indirect = 0;
    for (uint32_t i = 0; i < c->results; ++i) {
        IrValue *v = param(entry, c, false, c->result[i]);
        if (v->is_addr) copy_address(b, v, entry->params.items[indirect++]);
        else out[direct++] = v->ty == object ? value(b, object, append(b, IR_COPY_VALUE_OP, &v, 1)) : v;
    }
    append(b, IR_RETURN_OP, out, direct);
}

typedef struct Relay { const Call *c; IrBlock *entry, *b; IrFunc *work; IrValue *room; } Relay;

/* The call. Afterwards r->b is where it goes on. Its direct results are in `out`, and an error leaves through `bad`. */
static void step(Relay *r, IrValue *const *places, IrValue *error_place, IrValue *fail, IrValue **out, IrBlock *bad) {
    const Call *c = r->c;
    const IrSig *sig = r->work->sig;
    IrValue *args[MAX_RESULTS + MAX_PARAMS + 3];
    uint32_t n = 0, direct = 0;
    for (uint32_t i = 0; i < ir_sig_indirect_results(sig); ++i) args[n++] = places[i];
    if (error_place) args[n++] = error_place;
    for (uint32_t i = 0; i < c->params + (c->fails >= TYPED_ERROR); ++i) args[n++] = param(r->entry, c, true, i);
    args[n++] = fail;
    const Substs *subs = sig->generics ? ty_substs_identity(cx, sig->generics) : NULL;
    IrInst *call = apply(r->b, c->fails ? IR_TRY_APPLY_OP : IR_APPLY_OP, r->work, args, n, subs);
    IrBlock *next = c->fails ? block(r->b->func) : NULL;
    for (uint32_t i = 0; i < c->results; ++i) {
        const Ty *ty = sig->results[i].ty;
        if (ir_conv_is_addr(sig->results[i].conv)) continue;
        out[direct++] = next ? value(next, ty, NULL) : more(r->b, ty, call);
    }
    if (!next) return;
    split(call, next, bad);
    r->b = next;
}

static void relay(uint32_t k) {
    const Call *c = &calls[k];
    Relay r = {.c = c, .work = external(one_printf(cx->arena, "work_%u", k), sig_of(c, false))};
    r.entry = r.b = function(&ir, one_printf(cx->arena, "relay_%u", k), sig_of(c, true));
    IrFunc *f = r.b->func;
    bool wide = k % 4 == 1, by_address = c->fails == GENERIC_ERROR;
    uint32_t indirect = ir_sig_indirect_results(f->sig);
    IrValue *error_place = by_address ? r.entry->params.items[indirect] : NULL, *room = NULL, *places[MAX_RESULTS], *out[MAX_RESULTS];
    if (wide) {
        room = stack_slot(r.b, fx_record(cx, fx_decl(cx, DCL_STRUCT, "Room", 0, NULL), NULL, 0, NULL, NULL, 0, 128, 64));
        IrValue *at = value(r.b, word, append(r.b, IR_INDEX_ADDR_OP, (IrValue *[]){room, number(r.b, word, 0)}, 2));
        at->is_addr = true;
        append(r.b, IR_STORE_OP, (IrValue *[]){number(r.b, word, k), at}, 2)->at.flags = IR_F_TRIVIAL;
    }
    for (uint32_t i = 0; i < indirect; ++i) places[i] = stack_slot(r.b, t_param);
    IrBlock *bad[2] = {NULL, NULL};
    for (uint32_t i = 0; c->fails && i < 2; ++i) {
        bad[i] = block(f);
        IrValue *e = by_address ? NULL : value(bad[i], f->sig->error->ty, NULL);
        for (uint32_t n = indirect; !i && n-- > 0;) on_address(bad[i], IR_DEALLOC_STACK_OP, places[n]);
        if (wide) on_address(bad[i], IR_DEALLOC_STACK_OP, room);
        append(bad[i], IR_THROW_OP, &e, !by_address);
    }
    step(&r, places, error_place, number(r.b, bit, 0), out, bad[0]);
    for (uint32_t i = 0, direct = 0, memory = 0; i < c->results; ++i) {
        uint32_t kind = c->param[c->result[i]];
        IrValue *v = kind == GENERIC ? places[memory++] : out[direct++];
        note(r.b, kind, v);
        if (kind == GENERIC) on_address(r.b, IR_DESTROY_ADDR_OP, v);
        if (kind == OBJECT) append(r.b, IR_DESTROY_VALUE_OP, &v, 1);
    }
    for (uint32_t n = indirect; n-- > 0;) on_address(r.b, IR_DEALLOC_STACK_OP, places[n]);
    pause_at(r.b, k + 1);
    if (wide) apply(r.b, IR_APPLY_OP, room_func, (IrValue *[]){room, number(r.b, word, k)}, 2, NULL);
    step(&r, r.entry->params.items, error_place, param(r.entry, c, true, c->params + (c->fails >= TYPED_ERROR)), out, bad[1]);
    if (wide) on_address(r.b, IR_DEALLOC_STACK_OP, room);
    append(r.b, IR_RETURN_OP, out, c->results - indirect);
}

static void make_types(void) {
    const Ty *scalar[CODES];
    for (uint32_t i = 0; i < CODES; ++i) {
        scalar[i] = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(codes[i].builtin)}, fx_fixed(codes[i].size, codes[i].size));
        kinds[i].ty = scalar[i];
    }
    word = scalar[0];
    bit = scalar[BOOL];
    for (uint32_t k = CODES; k < KINDS; ++k) {
        const Ty *fields[MAX_FIELDS];
        uint32_t offsets[MAX_FIELDS], n = 0, at = 0;
        for (; kinds[k].fields[n]; ++n) {
            uint32_t c = code_of(kinds[k].fields[n]);
            fields[n] = scalar[c];
            offsets[n] = up(at, codes[c].size);
            at = offsets[n] + codes[c].size;
        }
        kinds[k].ty = fx_record(cx, fx_decl(cx, DCL_STRUCT, "T", 0, NULL), NULL, 0, fields, offsets, n, kinds[k].size, kinds[k].align);
    }
    TlInfo info = fx_fixed(8, 8);
    info.is.single_ref = true;
    info.is.trivial = false;
    object = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr("NativeObject")}, info);
    error_proto = dcl_known(cx, DCL_K_ERROR);
    failure = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {.protos = &error_proto, .proto_count = 1}}, info);
    shape = fx_decl(cx, DCL_PROTOCOL, "Shape", 0, NULL);
    t_param = ty_param(cx, 0, 0, false);
}

static void make_library(void) {
    pause_func = external("m_pause", simple(word, IR_IN_TRIVIAL, NULL, NULL, true));
    error_func = external("m_error", simple(word, IR_IN_TRIVIAL, &(IrSlotTy){.ty = failure, .conv = IR_OUT_OWNED}, NULL, false));
    node_func = external("m_node", simple(object, IR_IN_GUARANTEED, NULL, NULL, false));
    shape_func = external("m_shape", simple(t_param, IR_INDIRECT_IN_GUARANTEED, NULL, generics_of(&(Call){.generic = true}), false));
    bump_func = external("m_bump", simple(word, IR_INDIRECT_INOUT, NULL, NULL, false));
    IrSlotTy room[] = {{.ty = word, .conv = IR_INDIRECT_IN_GUARANTEED}, {.ty = word, .conv = IR_IN_TRIVIAL}};
    room_func = external("m_room", fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = room, .param_count = 2}));
    IrSlotTy many[11];
    for (uint32_t i = 0; i < 11; ++i) many[i] = (IrSlotTy){.ty = word, .conv = IR_IN_TRIVIAL};
    many_func = external("m_many", fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = many, .param_count = 11}));
    for (uint32_t k = 0; k < KINDS; ++k)
        note_func[k] = external(one_printf(cx->arena, "m_note%u", k), simple(kinds[k].ty, IR_IN_TRIVIAL, NULL, NULL, false));
}

/* Lines for every instruction, one more after each call, so that the pieces of a function have tables of their own. */
static void number_lines(void) {
    for (uint32_t n = 0, line = 0; n < ir.funcs.count; ++n)
        for (uint32_t b = 0; b < ir.funcs.items[n]->blocks.count; ++b)
            for (IrInst *i = ir.funcs.items[n]->blocks.items[b]->first; i; i = i->next)
                i->loc = (SrcLoc){.line = line += i->op == IR_APPLY_OP || !i->prev, .col = 1};
}

/* The library of this test is lib.swift: it has what the test calls in it, with the context size (Tu) of what is async, and
 * nothing says what more. */
GateExport gate_library_symbol(OneCx *in, const char *symbol, uint32_t *introduced) {
    (void)in;
    *introduced = 0;
    for (uint32_t n = 0; n < ir.funcs.count; ++n) {
        const IrFunc *f = ir.funcs.items[n];
        const size_t length = strlen(f->symbol);
        if (!f->is_declaration || strncmp(f->symbol, symbol, length)) continue;
        if (!symbol[length] || (f->sig->async && !strcmp(symbol + length, "Tu"))) return GATE_EXPORT_YES;
    }
    return GATE_EXPORT_UNKNOWN;
}

/* Ranges, code and records. What other files expect of the symbols cannot be asked here: the fixture has no source files. */
static bool passes_gate(EmModule *em) {
    if (gate_check(em)) return true;
    bool ok = cx->refusals.count == 1 && strstr(cx->refusals.items[0].place, "gate_expected.c");
    if (ok) cx->refusals.count = 0;
    return ok;
}

static bool write_object(bool callee, const char *path, const char *how) {
    bool checked = !how, timed = how && !strcmp(how, "time");
    cx = one_test_cx("M");
    OneOptions options = *cx->options;
    options.debug_lines = options.debug_variables = !checked && !timed;
    cx->options = &options;
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "M");
    ir.cx = cx;
    make_types();
    make_library();
    for (uint32_t k = 0; k < call_count; ++k) (callee ? work : relay)(k);
    number_lines();
    EmModule *em = em_module_new(cx, &ir, cg);
    struct timespec start, end;
    timespec_get(&start, TIME_UTC);
    bool ok = em != NULL;
    if (ok) em_async_module(em)->poison = checked;
    for (uint32_t n = 0; ok && n < ir.funcs.count; ++n) {
        ok = em_function(em, ir.funcs.items[n]);
        if (!ok) fprintf(stderr, "refused: %s\n", ir.funcs.items[n]->symbol);
    }
    timespec_get(&end, TIME_UTC);
    if (timed) printf("%.2f ms for 1000 functions, %u ranges\n", (1e3 * (double)(end.tv_sec - start.tv_sec) + 1e-6 * (double)(end.tv_nsec - start.tv_nsec)) * 1000 / call_count, em->ranges.count);
    ok = ok && em_finish(em) && !cx->refusals.count && (!checked || passes_gate(em)) && cg_mod_write_obj(cg, path, CG_PLAT_MACOS);
    for (uint32_t n = 0; n < cx->refusals.count; ++n)
        fprintf(stderr, "%s %s\n", cx->refusals.items[n].place, cx->refusals.items[n].text);
    if (!ok && me_error(&cg->me)) fprintf(stderr, "%s\n", me_error(&cg->me));
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    CHECK(atoi(argv[3]) > 0 && atoi(argv[3]) <= MAX_CALLS);
    make((uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]));
    if (!strcmp(argv[1], "lib")) write_library();
    else if (!strcmp(argv[1], "client")) write_client();
    else if (!strcmp(argv[1], "work")) write_work();
    else if (!strcmp(argv[1], "relay")) write_relay();
    else if (argc >= 5) return write_object(!strcmp(argv[1], "callee"), argv[4], argc < 6 ? NULL : argv[5]) ? 0 : 1;
    else return 2;
    return 0;
}
