#include "../compiler/async_frame.h"
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>

/* Differential tests of the async frame emitters. Every part writes an object and
 * a Swift client, which call each other in both directions. Parts are independent
 * and run side by side, each at -Onone and -O, with and without the poison mode.
 *
 *   test_ext_async_frame                 run everything
 *   test_ext_async_frame calls stack     run some parts
 *   test_ext_async_frame --emit-only     leave the objects and clients behind */

#define SLOT(f) af_slot(f, 8, 8)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static void w(AfFunc *f, uint32_t word) { me_emit_u32(af_builder(f), af_text(f), word); }
static void ld(AfFunc *f, int reg, AfMem m) { af_load(af_builder(f), af_text(f), reg, m, 8); }
static void st(AfFunc *f, int reg, AfMem m) { af_store(af_builder(f), af_text(f), reg, m, 8); }
static void ldd(AfFunc *f, int reg, AfMem m) { af_load_fp(af_builder(f), af_text(f), reg, m, 8); }
static void std(AfFunc *f, int reg, AfMem m) { af_store_fp(af_builder(f), af_text(f), reg, m, 8); }
static void imm(AfFunc *f, int reg, uint64_t v) { me_emit_mov_imm64(af_builder(f), af_text(f), reg, v); }
static void mov(AfFunc *f, int d, int s) { w(f, me_mov_x(d, s)); }
static void add(AfFunc *f, int d, int a, int b) { w(f, 0x8B000000u | (uint32_t)(b << 16 | a << 5 | d)); }
static void cmp(AfFunc *f, int a, int b) { w(f, 0xEB00001Fu | (uint32_t)(b << 16 | a << 5)); }
static void bl(AfFunc *f, const char *s) { me_emit_bl(af_builder(f), af_text(f), s); }
static void addto(AfFunc *f, AfMem slot, int reg) { ld(f, 9, slot); add(f, 9, 9, reg); st(f, 9, slot); }

static AfFunc *fn(AfModule *m, const char *symbol, bool throws) {
    return af_begin(m, &(AfOptions){ .symbol = symbol, .linkage = AF_PUBLIC, .throws = throws });
}
static AfCallee sym(const char *symbol, bool throws, uint16_t results) {
    return (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = symbol, .throws = throws, .results = results };
}
/* One-argument call of an integer function. */
static void call1(AfFunc *f, const char *tu, bool throws, AfMem arg) {
    AfCall c;
    af_call_begin(f, &c, sym(tu, throws, AF_RESULTS(1, 0)));
    ld(f, 0, arg);
    af_call_end(f, &c);
}

/* ---- calls ---- */

static void emit_calls(AfModule *m) {
    AfFunc *f = fn(m, "_af_one", false);
    AfMem x = SLOT(f);
    st(f, 0, x);
    call1(f, "_cl_leafTu", false, x);
    ld(f, 1, x);
    add(f, 0, 0, 1);
    af_return(f);
    af_end(f);

    /* for i in 0..<n { s += try await cl_try(i) } */
    f = fn(m, "_af_sum", true);
    AfMem n = SLOT(f), s = SLOT(f), i = SLOT(f), e = SLOT(f);
    st(f, 0, n); st(f, 31, s); st(f, 31, i);
    AfBlock head = af_block(f), done = af_block(f), fail = af_block(f);
    af_place(f, head);
    ld(f, 0, i); ld(f, 1, n);
    cmp(f, 0, 1);
    af_branch_cond(f, 10, done);    /* ge */
    call1(f, "_cl_tryTu", true, i);
    st(f, 20, e);
    af_branch_zero(f, 20, true, false, fail);
    addto(f, s, 0);
    imm(f, 0, 1);
    addto(f, i, 0);
    af_jump(f, head);
    af_place(f, done);
    ld(f, 0, s);
    af_return(f);
    af_place(f, fail);
    ld(f, 20, e);
    af_throw(f);
    af_end(f);

    /* All result registers pass through without being mentioned. */
    static const char *const pass[] = { "four", "doubles", "simd", "mixed" };
    for (unsigned k = 0; k < 4; ++k) {
        char name[32], callee[32];
        snprintf(name, sizeof(name), "_af_%s", pass[k]);
        snprintf(callee, sizeof(callee), "_cl_%sTu", pass[k]);
        f = fn(m, name, false);
        AfMem gp = SLOT(f), fp = af_slot(f, 16, 16);
        st(f, 0, gp);
        af_store_fp(af_builder(f), af_text(f), 0, fp, 16);
        AfCall c;
        af_call_begin(f, &c, sym(callee, false, 0));
        ld(f, 0, gp);
        af_load_fp(af_builder(f), af_text(f), 0, fp, 16);
        af_call_end(f, &c);
        af_return(f);
        af_end(f);
    }

    f = fn(m, "_af_fib", false);
    x = SLOT(f); s = SLOT(f);
    st(f, 0, x);
    AfBlock small = af_block(f);
    w(f, 0xF100081Fu);              /* cmp x0, #2 */
    af_branch_cond(f, 11, small);   /* lt */
    w(f, me_sub_imm(0, 0, 1)); st(f, 0, x);
    call1(f, "_af_fibTu", false, x);
    st(f, 0, s);
    ld(f, 0, x); w(f, me_sub_imm(0, 0, 1)); st(f, 0, x);
    call1(f, "_af_fibTu", false, x);
    ld(f, 1, s);
    add(f, 0, 0, 1);
    af_return(f);
    af_place(f, small);
    ld(f, 0, x);
    af_return(f);
    af_end(f);

    /* The closure is read from a slot, through a temporary register and from sp. */
    for (int k = 0; k < 3; ++k) {
        char name[32];
        snprintf(name, sizeof(name), "_af_apply%d", k);
        f = af_begin(m, &(AfOptions){ .symbol = name, .linkage = AF_PUBLIC, .throws = true, .stack_bytes = 24 });
        AfMem fnp = af_slot(f, 16, 8);
        x = SLOT(f); s = SLOT(f);
        st(f, 0, fnp); st(f, 1, af_at(fnp, 8)); st(f, 2, x); st(f, 31, s);
        for (int r = 0; r < 3; ++r) {
            AfMem where = fnp;
            if (k == 1) {
                af_address(af_builder(f), af_text(f), 9 + r, fnp);
                where = (AfMem){ (uint8_t)(9 + r), 0 };
            } else if (k == 2) {
                where = (AfMem){ 31, 8 };
                ld(f, 0, fnp); st(f, 0, where);
                ld(f, 0, af_at(fnp, 8)); st(f, 0, af_at(where, 8));
            }
            AfCall c;
            af_call_begin(f, &c, (AfCallee){ AF_CALLEE_CLOSURE, NULL, where, true, AF_RESULTS(1, 0) });
            ld(f, 0, x);
            af_call_end(f, &c);
            AfBlock ok = af_block(f);
            af_branch_zero(f, 20, true, true, ok);
            af_throw(f);
            af_place(f, ok);
            /* The result is gone at the start of a block, so call for it again. */
            AfCall again;
            af_call_begin(f, &again, (AfCallee){ AF_CALLEE_CLOSURE, NULL, fnp, true, 0 });
            ld(f, 0, x);
            af_call_end(f, &again);
            addto(f, s, 0);
            w(f, me_add_imm(0, 0, 1)); st(f, 0, x);
        }
        ld(f, 0, s);
        af_return(f);
        af_end(f);
    }

    /* func af_witness<T: Worker>(_ t: T, _ x: Int) async -> Int */
    f = fn(m, "_af_witness", false);
    AfMem a[4];
    for (int k = 0; k < 4; ++k) { a[k] = SLOT(f); st(f, k, a[k]); }
    AfCall c;
    af_call_begin(f, &c, (AfCallee){ .kind = AF_CALLEE_DESCRIPTOR, .mem = { 3, 8 } });
    ld(f, 20, a[0]); ld(f, 0, a[1]); ld(f, 1, a[2]); ld(f, 2, a[3]);
    af_call_end(f, &c);
    af_return(f);
    af_end(f);

    /* No result, no argument, nothing kept. */
    f = fn(m, "_af_nothing", false);
    af_call_begin(f, &c, sym("_cl_nothingTu", false, AF_RESULTS(0, 0)));
    af_call_end(f, &c);
    af_return(f);
    af_end(f);
}

static const char client_calls[] =
    "@_silgen_name(\"cl_leaf\") public func clLeaf(_ x: Int) async -> Int { await Task.yield(); return x &* 3 }\n"
    "struct Fail: Error { let code: Int; let token = Token() }\n"
    "@_silgen_name(\"cl_try\") public func clTry(_ x: Int) async throws -> Int {\n"
    "    if x % 3 == 0 { await Task.yield() }\n"
    "    if x == 13 { throw Fail(code: x) }\n"
    "    return x\n"
    "}\n"
    "@_silgen_name(\"cl_four\") public func clFour(_ x: Int) async -> (Int, Int, Int, Int) { await Task.yield(); return (x, x + 1, x + 2, x + 3) }\n"
    "@_silgen_name(\"cl_doubles\") public func clDoubles(_ x: Double) async -> (Double, Double, Double, Double) { await Task.yield(); return (x, x + 1, x + 2, x + 3) }\n"
    "@_silgen_name(\"cl_simd\") public func clSimd(_ x: SIMD4<Float>) async -> SIMD4<Float> { await Task.yield(); return x + 1 }\n"
    "@_silgen_name(\"cl_mixed\") public func clMixed(_ x: Int, _ y: Float) async -> (Float, Int, Double, Bool) { await Task.yield(); return (y, x, Double(y) * 2, true) }\n"
    "@_silgen_name(\"cl_nothing\") public func clNothing() async { await Task.yield(); touched += 1 }\n"
    "nonisolated(unsafe) var touched = 0\n"
    "@_silgen_name(\"af_one\") func afOne(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_sum\") func afSum(_ x: Int) async throws -> Int\n"
    "@_silgen_name(\"af_four\") func afFour(_ x: Int) async -> (Int, Int, Int, Int)\n"
    "@_silgen_name(\"af_doubles\") func afDoubles(_ x: Double) async -> (Double, Double, Double, Double)\n"
    "@_silgen_name(\"af_simd\") func afSimd(_ x: SIMD4<Float>) async -> SIMD4<Float>\n"
    "@_silgen_name(\"af_mixed\") func afMixed(_ x: Int, _ y: Float) async -> (Float, Int, Double, Bool)\n"
    "@_silgen_name(\"af_fib\") func afFib(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_apply0\") func afApply0(_ f: (Int) async throws -> Int, _ x: Int) async throws -> Int\n"
    "@_silgen_name(\"af_apply1\") func afApply1(_ f: (Int) async throws -> Int, _ x: Int) async throws -> Int\n"
    "@_silgen_name(\"af_apply2\") func afApply2(_ f: (Int) async throws -> Int, _ x: Int) async throws -> Int\n"
    "public protocol Worker { func work(_ x: Int) async -> Int }\n"
    "struct Wide: Worker { var a = 1, b = 2, c = 3, d = 4, e = 5; func work(_ x: Int) async -> Int { await Task.yield(); return a + b + c + d + e + x } }\n"
    "final class Boxed: Worker { let t = Token(); func work(_ x: Int) async -> Int { await Task.yield(); return x &* 2 } }\n"
    "@_silgen_name(\"af_witness\") func afWitness<T: Worker>(_ t: T, _ x: Int) async -> Int\n"
    "@_silgen_name(\"af_nothing\") func afNothing() async\n"
    "func test() async throws {\n"
    "    for i in 0..<50 {\n"
    "        expect(await afOne(i) == i * 4)\n"
    "        let four = await afFour(i); expect(four == (i, i + 1, i + 2, i + 3))\n"
    "        let d = await afDoubles(Double(i)); expect(d == (Double(i), Double(i + 1), Double(i + 2), Double(i + 3)))\n"
    "        let v = SIMD4<Float>(1, 2, 3, Float(i)); expect(await afSimd(v) == v + 1)\n"
    "        let x = await afMixed(i, 2.5); expect(x == (2.5, i, 5.0, true))\n"
    "        expect(try await afSum(i % 14) == (i % 14) * (i % 14 - 1) / 2)\n"
    "        do { _ = try await afSum(14 + i); expect(false) } catch let e as Fail { expect(e.code == 13) }\n"
    "        let token = Token()\n"
    "        let good: (Int) async throws -> Int = { x in await Task.yield(); return x + token.one }\n"
    "        let sum = 3 * i + 9\n"
    "        expect(try await afApply0(good, i) == sum)\n"
    "        expect(try await afApply1(good, i) == sum)\n"
    "        expect(try await afApply2(good, i) == sum)\n"
    "        for f in [afApply0, afApply1, afApply2] {\n"
    "            do { _ = try await f({ x in await Task.yield(); if x > i { throw Fail(code: token.one) }; return x }, i); expect(false) }\n"
    "            catch let e as Fail { expect(e.code == 1) }\n"
    "        }\n"
    "        expect(await afWitness(Wide(), i) == 15 + i)\n"
    "        expect(await afWitness(Boxed(), i) == 2 * i)\n"
    "        await afNothing()\n"
    "    }\n"
    "    expect(touched == 50)\n"
    "    expect(await afFib(17) == 1597)\n"
    "    let all = await withTaskGroup(of: Int.self) { g in\n"
    "        for i in 0..<64 { g.addTask { await afOne(i) + (await afFib(i % 11)) } }\n"
    "        return await g.reduce(0, +)\n"
    "    }\n"
    "    var fibs = 0; for i in 0..<64 { fibs += await afFib(i % 11) }\n"
    "    expect(all == 63 * 32 * 4 + fibs)\n"
    "}\n";

/* ---- stack ---- */

/* The incoming area holds words 9, 10, two bytes and a double: 8 GP arguments come
 * first. Forward them in another order, with a larger, equal and smaller area. */
static void emit_stack(AfModule *m) {
    AfFunc *f = af_begin(m, &(AfOptions){ .symbol = "_af_grow", .linkage = AF_PUBLIC });
    AfMem x = SLOT(f);
    st(f, 0, x);
    for (int r = 0; r < 2; ++r) {
        AfCall c;
        af_call_begin(f, &c, sym("_cl_twelveTu", false, AF_RESULTS(1, 0)));
        for (int i = 0; i < 8; ++i) ld(f, i, x);
        for (uint32_t i = 0; i < 4; ++i) af_call_stack(f, &c, 8 * i, x, 8);
        af_call_end(f, &c);
        st(f, 0, x);
    }
    ld(f, 0, x);
    af_return(f);
    af_end(f);

    f = af_begin(m, &(AfOptions){ .symbol = "_af_shrink", .linkage = AF_PUBLIC, .incoming_bytes = 32 });
    AfMem in[12];
    for (int i = 0; i < 8; ++i) { in[i] = SLOT(f); st(f, i, in[i]); }
    for (uint32_t i = 0; i < 4; ++i) in[8 + i] = af_incoming_slot(f, 8 * i, 8);
    AfMem sum = SLOT(f);
    st(f, 31, sum);
    for (int i = 0; i < 12; ++i) {
        call1(f, i & 1 ? "_cl_echoTu" : "_cl_lateTu", false, in[i]);
        imm(f, 1, (uint64_t)i + 1);
        w(f, 0x9B017C00u);          /* mul x0, x0, x1 */
        addto(f, sum, 0);
    }
    af_incoming(f, 1, 24, 8);       /* still readable here */
    ld(f, 0, sum);
    add(f, 0, 0, 1);
    af_return(f);
    af_end(f);

    /* func (Int x 8, Int, Int8, Int8, Double, Float) async -> Double: the bytes sit at
     * 8 and 9. All eight FP registers are free, so the FP arguments use d0 and d1. */
    f = af_begin(m, &(AfOptions){ .symbol = "_af_bytes", .linkage = AF_PUBLIC, .incoming_bytes = 10 });
    AfMem gp[8], d = SLOT(f), s = SLOT(f);
    for (int i = 0; i < 8; ++i) { gp[i] = SLOT(f); st(f, i, gp[i]); }
    std(f, 0, d);
    af_store_fp(af_builder(f), af_text(f), 1, s, 4);
    AfCall c;
    af_call_begin(f, &c, sym("_cl_bytesTu", false, AF_RESULTS(0, 1)));
    for (int i = 0; i < 8; ++i) ld(f, i, gp[7 - i]);
    ldd(f, 0, d);
    af_load_fp(af_builder(f), af_text(f), 1, s, 4);
    af_call_stack(f, &c, 0, af_incoming_slot(f, 0, 8), 8);
    af_call_stack(f, &c, 8, af_incoming_slot(f, 9, 1), 1);
    af_call_stack(f, &c, 9, af_incoming_slot(f, 8, 1), 1);
    af_call_end(f, &c);
    af_return(f);
    af_end(f);

    /* Ten FP arguments, two of them on the stack. */
    f = af_begin(m, &(AfOptions){ .symbol = "_af_doubles10", .linkage = AF_PUBLIC, .incoming_bytes = 16 });
    AfMem fp[8];
    for (int i = 0; i < 8; ++i) { fp[i] = SLOT(f); std(f, i, fp[i]); }
    af_call_begin(f, &c, sym("_cl_doubles10Tu", false, AF_RESULTS(0, 1)));
    ldd(f, 0, af_incoming_slot(f, 8, 8));
    ldd(f, 1, af_incoming_slot(f, 0, 8));
    for (int i = 2; i < 8; ++i) ldd(f, i, fp[9 - i]);
    af_call_stack(f, &c, 0, fp[1], 8);
    af_call_stack(f, &c, 8, fp[0], 8);
    af_call_end(f, &c);
    af_return(f);
    af_end(f);

    /* A stack area larger than a page and slots out of reach of one stp: 8 registers
     * and 640 words, forwarded as one block. */
    f = af_begin(m, &(AfOptions){ .symbol = "_af_many", .linkage = AF_PUBLIC, .incoming_bytes = 640 * 8 });
    for (int i = 0; i < 8; ++i) { gp[i] = SLOT(f); st(f, i, gp[i]); }
    af_call_begin(f, &c, sym("_cl_manyTu", false, AF_RESULTS(1, 0)));
    for (int i = 0; i < 8; ++i) ld(f, i, gp[i]);
    af_call_stack(f, &c, 0, af_incoming_slot(f, 0, 640 * 8), 640 * 8);
    af_call_end(f, &c);
    af_return(f);
    af_end(f);
}

static void client_many(FILE *out) {
    fputs("@_silgen_name(\"cl_many\") public func clMany(", out);
    for (int i = 0; i < 648; ++i) fprintf(out, "%s_ a%d: Int", i ? ", " : "", i);
    fputs(") async -> Int {\n    await Task.yield()\n    var s = 0\n", out);
    for (int i = 0; i < 648; ++i) fprintf(out, "    s = s &* 31 &+ a%d\n", i);
    fputs("    return s\n}\n@_silgen_name(\"af_many\") func afMany(", out);
    for (int i = 0; i < 648; ++i) fprintf(out, "%s_ a%d: Int", i ? ", " : "", i);
    fputs(") async -> Int\nfunc testMany(_ b: Int) async {\n    var s = 0\n"
          "    for i in 0..<648 { s = s &* 31 &+ (b + i) }\n    let r = await afMany(", out);
    for (int i = 0; i < 648; ++i) fprintf(out, "%sb + %d", i ? ", " : "", i);
    fputs(")\n    expect(r == s)\n}\n", out);
}

static const char client_stack[] =
    "@_silgen_name(\"cl_twelve\") public func clTwelve(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int, _ k: Int, _ l: Int) async -> Int {\n"
    "    if a & 1 == 1 { await Task.yield() }\n"
    "    let x = a &+ b &+ c &+ d &+ e &+ f\n"
    "    return x &+ g &+ h &+ i &* 2 &+ j &* 3 &+ k &* 4 &+ l &* 5\n"
    "}\n"
    "@_silgen_name(\"cl_echo\") public func clEcho(_ x: Int) async -> Int { x }\n"
    "@_silgen_name(\"cl_late\") public func clLate(_ x: Int) async -> Int { await Task.yield(); return x }\n"
    "@_silgen_name(\"cl_bytes\") public func clBytes(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int8, _ k: Int8, _ l: Double, _ m: Float) async -> Double {\n"
    "    let order = (a, b, c, d, e, f), rest = (g, h, i, j, k)\n"
    "    await Task.yield()\n"
    "    expect(order == (8, 7, 6, 5, 4, 3) && rest == (2, 1, 9, 11, -10))\n"
    "    return l + Double(m)\n"
    "}\n"
    "@_silgen_name(\"cl_doubles10\") public func clDoubles10(_ a: Double, _ b: Double, _ c: Double, _ d: Double, _ e: Double, _ f: Double, _ g: Double, _ h: Double, _ i: Double, _ j: Double) async -> Double {\n"
    "    await Task.yield()\n"
    "    let list = [a, b, c, d, e, f, g, h, i, j]\n"
    "    return list.reduce(0) { $0 * 10 + $1 }\n"
    "}\n"
    "@_silgen_name(\"af_grow\") func afGrow(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_shrink\") func afShrink(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int, _ k: Int, _ l: Int) async -> Int\n"
    "@_silgen_name(\"af_bytes\") func afBytes(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int8, _ k: Int8, _ l: Double, _ m: Float) async -> Double\n"
    "@_silgen_name(\"af_doubles10\") func afDoubles10(_ a: Double, _ b: Double, _ c: Double, _ d: Double, _ e: Double, _ f: Double, _ g: Double, _ h: Double, _ i: Double, _ j: Double) async -> Double\n"
    "func test() async throws {\n"
    "    for i in 0..<100 {\n"
    "        expect(await afGrow(i) == i * 22 * 22)\n"
    "        expect(await afShrink(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, i) == 506 + 13 * i)\n"
    "        expect(await afBytes(1, 2, 3, 4, 5, 6, 7, 8, 9, -10, 11, 1.5, 2.25) == 3.75)\n"
    "        expect(await afDoubles10(0, 1, 2, 3, 4, 5, 6, 7, 8, 9) == 9876543210)\n"
    "        await testMany(i)\n"
    "    }\n"
    "    /* None of these calls suspends, so a wrong stack pointer adds up. */\n"
    "    for i in 0..<100_000 { expect(await afGrow(2 * i) == 968 * i) }\n"
    "}\n";

/* ---- blocks: random control flow, compared with an interpreter ---- */

static uint32_t rng_state;
static uint32_t rnd(uint32_t n) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return (rng_state >> 12) % n;
}
static uint64_t mix(uint64_t s) { return (s ^ (s >> 7)) * 31 + 1; }

enum { PROGRAMS = 160, MAX_BLOCKS = 24, MAX_OPS = 5 };
typedef struct { int kind; uint32_t k; } Op;
typedef struct { Op ops[MAX_OPS]; int nops, bit, form, yes, no; } Node;
typedef struct { Node node[MAX_BLOCKS]; int count, order[MAX_BLOCKS]; } Program;

static void make_program(Program *p, uint32_t seed) {
    rng_state = seed * 7919u + 17u;
    p->count = 2 + (int)rnd(MAX_BLOCKS - 2);
    for (int i = 0; i < p->count; ++i) {
        Node *n = &p->node[i];
        n->nops = (int)rnd(MAX_OPS + 1);
        for (int j = 0; j < n->nops; ++j) n->ops[j] = (Op){ (int)rnd(7), 1 + rnd(60000) };
        n->bit = (int)rnd(40);
        n->form = (int)rnd(4);
        n->yes = (int)rnd((uint32_t)p->count);
        n->no = (int)rnd((uint32_t)p->count);
        p->order[i] = i;
    }
    for (int i = p->count - 1; i > 0; --i) {
        int j = (int)rnd((uint32_t)i + 1), t = p->order[i];
        p->order[i] = p->order[j];
        p->order[j] = t;
    }
}

static uint64_t run_program(const Program *p, uint64_t s) {
    int at = 0;
    for (int fuel = 60; --fuel;) {
        const Node *n = &p->node[at];
        for (int i = 0; i < n->nops; ++i) {
            switch (n->ops[i].kind) {
                case 0: case 1: s = s * n->ops[i].k + n->ops[i].k; break;
                case 2: case 3: s = mix(s); break;
                case 4: break;
                default: s += s >> n->ops[i].k % 30 & 1 ? 5 : 9; break;
            }
        }
        at = s >> n->bit & 1 ? n->yes : n->no;
    }
    return s;
}

static void test_bit(AfFunc *f, AfMem s, uint32_t bit) {
    ld(f, 0, s);
    w(f, 0xD340FC09u | bit << 16);  /* lsr x9, x0, #bit */
    w(f, 0x92400129u);              /* and x9, x9, #1 */
}

static void emit_program(AfModule *m, const Program *p, int index) {
    char name[32];
    snprintf(name, sizeof(name), "_af_flow%d", index);
    AfFunc *f = af_begin(m, &(AfOptions){ .symbol = name, .linkage = AF_PUBLIC, .stack_bytes = (uint32_t)(index % 3) * 48 });
    AfMem s = SLOT(f), fuel = SLOT(f), generic = af_slot(f, 16, 8);
    AfBlock block[MAX_BLOCKS], out = af_block(f);
    for (int i = 0; i < p->count; ++i) block[i] = af_block(f);
    st(f, 0, s); st(f, 31, generic); st(f, 31, af_at(generic, 8));
    imm(f, 0, 60);
    st(f, 0, fuel);
    if (p->order[0]) af_jump(f, block[0]);
    for (int o = 0; o < p->count; ++o) {
        int id = p->order[o];
        const Node *n = &p->node[id];
        af_place(f, block[id]);
        ld(f, 0, fuel);
        w(f, me_sub_imm(0, 0, 1));
        st(f, 0, fuel);
        af_branch_zero(f, 0, index & 1, true, out);
        for (int i = 0; i < n->nops; ++i) {
            Op op = n->ops[i];
            if (op.kind < 2) {
                ld(f, 0, s);
                imm(f, 1, op.k);
                w(f, 0x9B010400u);  /* madd x0, x0, x1, x1 */
                st(f, 0, s);
            } else if (op.kind < 4) {
                call1(f, op.kind == 2 ? "_cl_mixTu" : "_cl_mix_nowTu", false, s);
                st(f, 0, s);
            } else if (op.kind == 4) {
                af_hop(f, generic);
            } else {
                /* A small diamond, with a suspension on one side for kind 6. */
                AfBlock other = af_block(f), join = af_block(f);
                test_bit(f, s, op.k % 30);
                af_branch_zero(f, 9, true, true, other);
                if (op.kind == 6) af_hop(f, generic);
                imm(f, 0, 5);
                addto(f, s, 0);
                af_jump(f, join);
                af_place(f, other);
                imm(f, 0, 9);
                addto(f, s, 0);
                af_place(f, join);
            }
        }
        test_bit(f, s, (uint32_t)n->bit);
        if (n->form == 0) {
            af_branch_zero(f, 9, true, false, block[n->yes]);
            af_jump(f, block[n->no]);
        } else if (n->form == 1) {
            af_branch_zero(f, 9, false, true, block[n->no]);
            af_jump(f, block[n->yes]);
        } else {
            w(f, 0xF100053Fu);      /* cmp x9, #1 */
            af_branch_cond(f, n->form == 2 ? 0 : 1, block[n->form == 2 ? n->yes : n->no]);
            bool next = o + 1 < p->count && p->order[o + 1] == (n->form == 2 ? n->no : n->yes);
            if (!next) af_jump(f, block[n->form == 2 ? n->no : n->yes]);
        }
    }
    af_place(f, out);
    ld(f, 0, s);
    af_return(f);
    af_end(f);
}

static void emit_blocks(AfModule *m) {
    static Program p;
    for (int i = 0; i < PROGRAMS; ++i) {
        make_program(&p, (uint32_t)i + 1);
        emit_program(m, &p, i);
    }
}

static void client_flow(FILE *out) {
    static Program p;
    for (int i = 0; i < PROGRAMS; ++i)
        fprintf(out, "@_silgen_name(\"af_flow%d\") func afFlow%d(_ x: UInt64) async -> UInt64\n", i, i);
    for (int i = 0; i < PROGRAMS; ++i) {
        make_program(&p, (uint32_t)i + 1);
        fprintf(out, "func flow%d() async {\n", i);
        for (uint64_t s = 1; s < 5; ++s) {
            uint64_t seed = s * 0x9E3779B97F4A7C15u;
            fprintf(out, "    expect(await afFlow%d(%llu) == %llu, %d)\n", i,
                    (unsigned long long)seed, (unsigned long long)run_program(&p, seed), i);
        }
        fputs("}\n", out);
    }
    fputs("func test() async throws {\n    await withTaskGroup(of: Void.self) { g in\n", out);
    for (int i = 0; i < PROGRAMS; ++i)
        fprintf(out, "        g.addTask { for _ in 0..<4 { await flow%d() } }\n", i);
    fputs("    }\n}\n", out);
}

static const char client_blocks[] =
    "@_silgen_name(\"cl_mix\") public func clMix(_ s: UInt64) async -> UInt64 { await Task.yield(); return (s ^ (s >> 7)) &* 31 &+ 1 }\n"
    "@_silgen_name(\"cl_mix_now\") public func clMixNow(_ s: UInt64) async -> UInt64 { (s ^ (s >> 7)) &* 31 &+ 1 }\n";

/* ---- frames: large contexts, many slots and suspensions, far branches ---- */

static void emit_frames(AfModule *m) {
    /* The first call comes after the large slot, so its own slots are far away. */
    static const uint32_t sizes[] = { 40000, 17u << 20 };
    static const char *const names[] = { "_af_big", "_af_huge" };
    for (int k = 0; k < 2; ++k) {
        AfFunc *f = fn(m, names[k], false);
        AfMem a = SLOT(f), big = af_slot(f, sizes[k], 16), b = SLOT(f), v = af_slot(f, 16, 16);
        AfMem last = af_at(big, sizes[k] - 8);
        st(f, 0, a);
        w(f, me_add_imm(0, 0, 1)); st(f, 0, b);
        w(f, me_add_imm(0, 0, 1)); st(f, 0, last);
        st(f, 0, v); st(f, 0, af_at(v, 8));
        af_load_fp(af_builder(f), af_text(f), 3, v, 16);
        af_store_fp(af_builder(f), af_text(f), 3, v, 16);
        call1(f, "_cl_leafTu", false, b);
        addto(f, a, 0);
        call1(f, "_cl_leafTu", false, last);
        addto(f, a, 0);
        ld(f, 0, a); ld(f, 1, b); add(f, 0, 0, 1);
        ld(f, 1, last); add(f, 0, 0, 1);
        ld(f, 1, af_at(v, 8)); add(f, 0, 0, 1);
        af_return(f);
        af_end(f);
    }

    AfFunc *f = fn(m, "_af_slots", false);
    enum { SLOTS = 2000, CALLS = 400 };
    AfMem x = SLOT(f), sum = SLOT(f), *slot = malloc((SLOTS + CALLS) * sizeof(*slot));
    assert(slot);
    st(f, 0, x);
    for (int i = 0; i < SLOTS; ++i) {
        slot[i] = SLOT(f);
        if (i % 16 == 0) ld(f, 0, x);
        w(f, me_add_imm(0, 0, 1));
        st(f, 0, slot[i]);
    }
    for (int i = 0; i < CALLS; ++i) {
        slot[SLOTS + i] = SLOT(f);
        call1(f, i & 1 ? "_cl_leafTu" : "_cl_quickTu", false, slot[i * 5]);
        st(f, 0, slot[SLOTS + i]);
    }
    st(f, 31, sum);
    for (int i = 0; i < SLOTS + CALLS; ++i) { ld(f, 0, slot[i]); addto(f, sum, 0); }
    ld(f, 0, sum);
    af_return(f);
    af_end(f);
    free(slot);

    /* Native scratch over several pages, used within each funclet. */
    f = af_begin(m, &(AfOptions){ .symbol = "_af_scratch", .linkage = AF_PUBLIC, .stack_bytes = 70000 });
    x = SLOT(f);
    st(f, 0, x);
    for (int i = 0; i < 4; ++i) {
        AfMem low = { 31, 0 }, high = { 31, 69992 };
        ld(f, 0, x); st(f, 0, low); st(f, 0, high);
        ld(f, 1, low); ld(f, 2, high);
        add(f, 0, 1, 2);
        st(f, 0, x);
        call1(f, "_cl_leafTu", false, x);
        st(f, 0, x);
    }
    ld(f, 0, x);
    af_return(f);
    af_end(f);

    /* Conditional branches over more than a megabyte in both directions. */
    f = fn(m, "_af_far", false);
    x = SLOT(f);
    AfMem count = SLOT(f);
    st(f, 0, x); st(f, 31, count);
    AfBlock top = af_block(f), end = af_block(f), end2 = af_block(f);
    af_place(f, top);
    ld(f, 0, x);
    af_branch_zero(f, 0, true, true, end);
    af_branch_zero(f, 0, false, true, end);
    w(f, 0xF100041Fu);              /* cmp x0, #1 */
    af_branch_cond(f, 0, end2);
    for (int i = 0; i < 12; ++i) {
        AfBlock skip = af_block(f);
        af_jump(f, skip);
        for (int n = 0; n < 32768; ++n) w(f, 0xD503201Fu);
        af_place(f, skip);
    }
    imm(f, 1, 1); addto(f, count, 1);
    ld(f, 0, x); w(f, me_sub_imm(0, 0, 1)); st(f, 0, x);
    w(f, 0xF100001Fu);              /* cmp x0, #0 */
    af_branch_cond(f, 1, top);
    af_branch_zero(f, 0, true, false, top);
    af_place(f, end);
    ld(f, 0, count);
    af_return(f);
    af_place(f, end2);
    ld(f, 0, count); w(f, me_add_imm(0, 0, 100));
    af_return(f);
    af_end(f);

    /* Every linkage, called before and after its definition. */
    static const AfLinkage link[] = { AF_LOCAL, AF_PRIVATE_EXTERN, AF_WEAK_PRIVATE_EXTERN };
    for (int pass = 0; pass < 2; ++pass) {
        f = fn(m, pass ? "_af_after" : "_af_before", false);
        x = SLOT(f);
        st(f, 0, x);
        for (int i = 0; i < 3; ++i) {
            char tu[32];
            snprintf(tu, sizeof(tu), "_af_linkage%dTu", i);
            call1(f, tu, false, x);
            st(f, 0, x);
        }
        ld(f, 0, x);
        af_return(f);
        af_end(f);
        for (int i = 0; i < 3 && !pass; ++i) {
            char name[32];
            snprintf(name, sizeof(name), "_af_linkage%d", i);
            f = af_begin(m, &(AfOptions){ .symbol = name, .linkage = link[i] });
            x = SLOT(f);
            st(f, 0, x);
            call1(f, "_cl_leafTu", false, x);
            w(f, me_add_imm(0, 0, 1));
            af_return(f);
            af_end(f);
        }
    }
}

static const char client_frames[] =
    "@_silgen_name(\"cl_leaf\") public func clLeaf(_ x: Int) async -> Int { await Task.yield(); return x &* 3 }\n"
    "@_silgen_name(\"cl_quick\") public func clQuick(_ x: Int) async -> Int { x &* 3 }\n"
    "@_silgen_name(\"af_big\") func afBig(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_huge\") func afHuge(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_slots\") func afSlots(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_scratch\") func afScratch(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_far\") func afFar(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_before\") func afBefore(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_after\") func afAfter(_ x: Int) async -> Int\n"
    "func test() async throws {\n"
    "    for x in 0..<20 {\n"
    "        let big = x + 3 * (x + 1) + 3 * (x + 2) + (x + 1) + 2 * (x + 2)\n"
    "        expect(await afBig(x) == big)\n"
    "        if x < 3 { expect(await afHuge(x) == big) }\n"
    "        var sum = 0\n"
    "        for i in 0..<2000 { let v = x + i % 16 + 1; sum += v; if i % 5 == 0 { sum += 3 * v } }\n"
    "        expect(await afSlots(x) == sum)\n"
    "        expect(await afScratch(x) == x * 1296)\n"
    "        expect(await afFar(x) == (x == 0 ? 0 : x + 99))\n"
    "        let linked = ((x * 3 + 1) * 3 + 1) * 3 + 1\n"
    "        expect(await afBefore(x) == linked)\n"
    "        expect(await afAfter(x) == linked)\n"
    "    }\n"
    "    await withTaskGroup(of: Void.self) { g in\n"
    "        for x in 0..<32 { g.addTask { expect(await afScratch(x) == x * 1296); expect(await afBig(x) == 10 * x + 14) } }\n"
    "    }\n"
    "}\n";

/* ---- suspend: executors, runtime entries, continuations ---- */

static void emit_suspend(AfModule *m) {
    /* func (main: executor, own: executor, actor) async */
    AfFunc *f = fn(m, "_af_hops", false);
    AfMem home = af_slot(f, 16, 8), own = af_slot(f, 16, 8), actor = SLOT(f), none = af_slot(f, 16, 8);
    st(f, 0, home); st(f, 1, af_at(home, 8));
    st(f, 2, own); st(f, 3, af_at(own, 8));
    st(f, 4, actor);
    st(f, 31, none); st(f, 31, af_at(none, 8));
    for (int i = 0; i < 3; ++i) {
        af_hop(f, home);
        bl(f, "_cl_on_main");
        af_address(af_builder(f), af_text(f), i, own);  /* x0, x1 and x2 as the base */
        af_hop(f, (AfMem){ (uint8_t)i, 0 });
        ld(f, 0, actor);
        bl(f, "_cl_on_actor");
        af_hop(f, none);
        bl(f, "_cl_on_pool");
    }
    af_return(f);
    af_end(f);

    /* func (Task<Int, any Error>) async throws -> Int */
    f = fn(m, "_af_value", true);
    AfMem result = SLOT(f), wait = af_slot(f, 40, 8), error = SLOT(f);
    mov(f, 1, 0);
    af_address(af_builder(f), af_text(f), 0, result);
    af_address(af_builder(f), af_text(f), 3, wait);
    af_suspend(f, &(AfSuspend){ "_swift_task_future_wait_throwing", 2, -1, false, -1 });
    AfBlock failed = af_block(f);
    st(f, 20, error);
    af_branch_zero(f, 20, true, false, failed);
    ld(f, 0, result);
    af_return(f);
    af_place(f, failed);
    ld(f, 20, error);
    af_throw(f);
    af_end(f);

    /* func ((UnsafeContinuation<Int, Never>) -> Void) async -> Int, three times */
    f = fn(m, "_af_continue", false);
    AfMem body = af_slot(f, 16, 8), sum = SLOT(f), context = af_slot(f, 64, 16);
    result = SLOT(f);
    st(f, 0, body); st(f, 1, af_at(body, 8)); st(f, 31, sum);
    for (int i = 0; i < 3; ++i) {
        AfResume point = af_resume_point(f);
        st(f, 22, context);
        af_resume_address(f, 8, point);
        st(f, 8, af_at(context, 8));
        af_address(af_builder(f), af_text(f), 8, result);
        st(f, 8, af_at(context, 40));
        af_address(af_builder(f), af_text(f), 0, context);
        imm(f, 1, 0);
        bl(f, "_swift_continuation_init");
        ld(f, 8, body); ld(f, 20, af_at(body, 8));
        w(f, 0xD63F0100u);          /* blr x8 */
        af_address(af_builder(f), af_text(f), 0, context);
        af_suspend(f, &(AfSuspend){ "_swift_continuation_await", -1, -1, true, point });
        ld(f, 0, result);
        addto(f, sum, 0);
    }
    ld(f, 0, sum);
    af_return(f);
    af_end(f);
}

static const char client_suspend[] =
    "@_silgen_name(\"cl_on_main\") public func clOnMain() { expect(pthread_main_np() == 1); MainActor.preconditionIsolated() }\n"
    "@_silgen_name(\"cl_on_pool\") public func clOnPool() { expect(pthread_main_np() == 0) }\n"
    "@_silgen_name(\"cl_on_actor\") public func clOnActor(_ a: Counter) { a.preconditionIsolated(); a.assumeIsolated { $0.hits += 1 } }\n"
    "public actor Counter { var hits = 0 }\n"
    "@_silgen_name(\"af_hops\") func afHops(_ m: UnownedSerialExecutor, _ o: UnownedSerialExecutor, _ a: Counter) async\n"
    "@_silgen_name(\"af_value\") func afValue(_ t: Task<Int, any Error>) async throws -> Int\n"
    "@_silgen_name(\"af_continue\") func afContinue(_ f: (UnsafeContinuation<Int, Never>) -> Void) async -> Int\n"
    "struct Fail: Error { let token = Token() }\n"
    "func test() async throws {\n"
    "    let counter = Counter()\n"
    "    await withTaskGroup(of: Void.self) { g in\n"
    "        for _ in 0..<8 { g.addTask {\n"
    "            for _ in 0..<50 { await afHops(MainActor.sharedUnownedExecutor, counter.unownedExecutor, counter) }\n"
    "        } }\n"
    "    }\n"
    "    expect(await counter.hits == 1200)\n"
    "    for i in 0..<100 {\n"
    "        expect(try await afValue(Task { i }) == i)\n"
    "        expect(try await afValue(Task { try await Task.sleep(nanoseconds: 1000); return i }) == i)\n"
    "        do { _ = try await afValue(Task { await Task.yield(); throw Fail() }); expect(false) } catch is Fail {}\n"
    "        let sleeper = Task<Int, any Error> { try await Task.sleep(nanoseconds: 60_000_000_000); return 1 }\n"
    "        sleeper.cancel()\n"
    "        do { _ = try await afValue(sleeper); expect(false) } catch is CancellationError {}\n"
    "        expect(await afContinue { $0.resume(returning: i) } == 3 * i)\n"
    "        expect(await afContinue { c in Task.detached { await Task.yield(); c.resume(returning: i) } } == 3 * i)\n"
    "    }\n"
    "}\n";

/* ---- moves: every size at offsets around each encoding limit ---- */

static const uint32_t offsets[] = {
    0, 24, 255, 256, 257, 4094, 4096, 4099, 8190, 16380, 16384, 32760, 32768, 40001, 65520, 65536,
    0xFFFFE0, 0x1000000, 0x1000011
};
enum { NOFFSETS = sizeof(offsets) / sizeof(offsets[0]) };

static void emit_moves(AfModule *m) {
    MeBuilder *b = &m->mod->me;
    int t = m->text;
    cg_emit_align_text(m->mod);
    /* func (source, target): copy 1, 2, 4, 8 and 16 bytes, 32 apart */
    me_def_here(b, "_af_moves", t, true, false, false);
    for (int i = 0; i < NOFFSETS; ++i) {
        uint32_t size = 1u << i % 4;
        AfMem from = { 0, offsets[i] }, to = { 1, offsets[i] };
        af_load(b, t, 3, from, size);
        af_store(b, t, 3, to, size);
        size = 2u << i % 4;
        af_load_fp(b, t, 31, af_at(from, 32), size);
        af_store_fp(b, t, 31, af_at(to, 32), size);
        af_load(b, t, 16, af_at(from, 64), 8);  /* x16 itself can be loaded anywhere */
        me_emit_u32(b, t, me_mov_x(4, 16));
        af_store(b, t, 4, af_at(to, 64), 8);
    }
    me_emit_u32(b, t, 0xD65F03C0u);
    /* func (base, out): store base + offset, computed in place and elsewhere */
    me_def_here(b, "_af_addresses", t, true, false, false);
    for (int i = 0; i < NOFFSETS; ++i) {
        af_address(b, t, 2, (AfMem){ 0, offsets[i] });
        me_emit_u32(b, t, me_mov_x(3, 0));
        af_address(b, t, 3, (AfMem){ 3, offsets[i] });
        af_store(b, t, 2, (AfMem){ 1, 16 * (uint32_t)i }, 8);
        af_store(b, t, 3, (AfMem){ 1, 16 * (uint32_t)i + 8 }, 8);
    }
    me_emit_u32(b, t, 0xD65F03C0u);
    /* func (UnsafePointer<Any.Type>) -> (Any.Type, Any.Type, Any.Type) */
    me_def_here(b, "_af_metas", t, true, false, false);
    me_emit_u32(b, t, 0xA9BE7BFDu);     /* stp x29, x30, [sp, #-32]! */
    me_emit_u32(b, t, me_add_imm(29, 31, 0));
    af_store(b, t, 0, (AfMem){ 31, 16 }, 8);
    af_meta(b, t, 1, (AfMeta){ AF_META_ACCESSOR, "_$sScMMa", { 0, 0 } });
    af_load(b, t, 2, (AfMem){ 31, 16 }, 8);
    af_meta(b, t, 2, (AfMeta){ AF_META_MEM, NULL, { 2, 0 } });
    af_meta(b, t, 0, (AfMeta){ AF_META_SYMBOL, "_$sSiN", { 0, 0 } });
    me_emit_u32(b, t, 0xA8C27BFDu);     /* ldp x29, x30, [sp], #32 */
    me_emit_u32(b, t, 0xD65F03C0u);
}

static void client_moves(FILE *out) {
    fputs("let offsets = [", out);
    for (int i = 0; i < NOFFSETS; ++i) fprintf(out, "%s%u", i ? ", " : "", offsets[i]);
    fputs("]\n", out);
}

static const char text_moves[] =
    "@_silgen_name(\"af_moves\") func afMoves(_ a: UnsafeMutableRawPointer, _ b: UnsafeMutableRawPointer)\n"
    "@_silgen_name(\"af_addresses\") func afAddresses(_ a: Int, _ b: UnsafeMutablePointer<Int>)\n"
    "@_silgen_name(\"af_metas\") func afMetas(_ p: UnsafePointer<Any.Type>) -> (Any.Type, Any.Type, Any.Type)\n"
    "func test() async throws {\n"
    "    let size = 0x1000100\n"
    "    let a = UnsafeMutableRawPointer.allocate(byteCount: size, alignment: 16)\n"
    "    let b = UnsafeMutableRawPointer.allocate(byteCount: size, alignment: 16)\n"
    "    let c = UnsafeMutableRawPointer.allocate(byteCount: size, alignment: 16)\n"
    "    for i in stride(from: 0, to: size, by: 8) { a.storeBytes(of: UInt64(i) &* 0x9E3779B97F4A7C15 | 1, toByteOffset: i, as: UInt64.self) }\n"
    "    memset(b, 0, size); memset(c, 0, size)\n"
    "    for (i, o) in offsets.enumerated() {\n"
    "        memcpy(c + o, a + o, 1 << (i % 4)); memcpy(c + o + 32, a + o + 32, 2 << (i % 4)); memcpy(c + o + 64, a + o + 64, 8)\n"
    "    }\n"
    "    afMoves(a, b)\n"
    "    expect(memcmp(b, c, size) == 0)\n"
    "    a.deallocate(); b.deallocate(); c.deallocate()\n"
    "    let list = UnsafeMutablePointer<Int>.allocate(capacity: 2 * offsets.count)\n"
    "    afAddresses(1000, list)\n"
    "    for (i, o) in offsets.enumerated() { expect(list[2 * i] == 1000 + o && list[2 * i + 1] == 1000 + o, i) }\n"
    "    list.deallocate()\n"
    "    var type: Any.Type = Token.self\n"
    "    let metas = afMetas(&type)\n"
    "    expect(metas.0 == Int.self && metas.1 == MainActor.self && metas.2 == Token.self)\n"
    "}\n";

/* ---- trace: async backtraces look like those through swiftc's code ---- */

static void emit_trace(AfModule *m) {
    /* The reference function in the client has the same shape. */
    AfFunc *f = fn(m, "_af_traced", false);
    AfMem x = SLOT(f);
    st(f, 0, x);
    AfBlock again = af_block(f), other = af_block(f), out = af_block(f);
    af_jump(f, again);
    af_place(f, other);
    bl(f, "_cl_trace");             /* a block that is a funclet of its own */
    af_jump(f, out);
    af_place(f, again);
    bl(f, "_cl_trace");             /* the first funclet */
    call1(f, "_cl_leafTu", false, x);
    bl(f, "_cl_trace");             /* after a call */
    af_jump(f, other);
    af_place(f, out);
    af_return(f);
    af_end(f);
}

static const char client_trace[] =
    "@_silgen_name(\"cl_leaf\") public func clLeaf(_ x: Int) async -> Int { await Task.yield(); return x }\n"
    "nonisolated(unsafe) var traces: [[String]] = []\n"
    "@_silgen_name(\"backtrace_async\") func backtraceAsync(_ p: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ n: Int, _ id: UnsafeMutablePointer<UInt32>?) -> Int\n"
    "@_silgen_name(\"cl_trace\") @inline(never) public func clTrace() {\n"
    "    var pcs = [UnsafeMutableRawPointer?](repeating: nil, count: 64)\n"
    "    let n = backtraceAsync(&pcs, 64, nil)\n"
    "    traces.append(pcs[0..<n].map { pc in\n"
    "        var info = Dl_info()\n"
    "        guard dladdr(pc! - 1, &info) != 0, let name = info.dli_sname else { return \"?\" }\n"
    "        /* Parts of one function are numbered differently. */\n"
    "        return String(cString: name).replacingOccurrences(of: \"T[QY][0-9]+_$\", with: \"\", options: .regularExpression)\n"
    "    })\n"
    "}\n"
    "@_silgen_name(\"af_traced\") func afTraced(_ x: Int) async\n"
    "@_silgen_name(\"re_traced\") @_optimize(none) @inline(never) public func reTraced(_ x: Int) async { clTrace(); _ = await clLeaf(x); clTrace(); clTrace() }\n"
    "@_silgen_name(\"af_middle\") @_optimize(none) @inline(never) public func afMiddle(_ x: Int) async -> Int { await afTraced(x); return x + 1 }\n"
    "@_silgen_name(\"re_middle\") @_optimize(none) @inline(never) public func reMiddle(_ x: Int) async -> Int { await reTraced(x); return x + 1 }\n"
    "@_silgen_name(\"cl_outer\") @_optimize(none) @inline(never) public func clOuter(_ native: Bool) async -> Int {\n"
    "    let r: Int\n"
    "    if native { r = await afMiddle(1) } else { r = await reMiddle(1) }\n"
    "    return r + 1\n"
    "}\n"
    "func test() async throws {\n"
    "    for _ in 0..<10 {\n"
    "        traces = []\n"
    "        expect(await Task.detached { await clOuter(false) }.value == 3)\n"
    "        let reference = traces.map { $0.map { $0.replacingOccurrences(of: \"re_\", with: \"af_\") } }\n"
    "        traces = []\n"
    "        expect(await Task.detached { await clOuter(true) }.value == 3)\n"
    "        expect(traces.count == 3 && reference.count == 3)\n"
    "        for i in 0..<3 {\n"
    "            let a = traces[i], b = reference[i]\n"
    "            guard let j = a.firstIndex(of: \"af_traced\"), let k = b.firstIndex(of: \"af_traced\"),\n"
    "                  a.count > j + 2, a[j + 1] == \"af_middle\", a[j + 2] == \"cl_outer\" else { print(a, b); expect(false, i); continue }\n"
    "            /* The closures of the two detached tasks have different names. */\n"
    "            if a[j...].count != b[k...].count || a[j...(j + 2)] != b[k...(k + 2)] { print(a, b); expect(false, i) }\n"
    "        }\n"
    "    }\n"
    "}\n";

/* ---- library: descriptors whose code belongs to another image ---- */

static const char library[] =
    "public protocol Remote: Sendable { func ask(_ x: Int) async throws -> Int }\n"
    "public struct RemoteError: Error { public let code: Int }\n"
    "struct Hidden: Remote { let bias: Int; func ask(_ x: Int) async throws -> Int { await Task.yield(); if x == 7 { throw RemoteError(code: bias) }; return x + bias } }\n"
    "public func makeRemote(_ bias: Int) -> any Remote { Hidden(bias: bias) }\n"
    "public func makeClosure(_ bias: Int) -> @Sendable (Int) async throws -> Int { let r = Hidden(bias: bias); return { try await r.ask($0) } }\n"
    "public func leaf(_ x: Int) async -> Int { await Task.yield(); return x * 5 }\n";

static void emit_library(AfModule *m) {
    AfFunc *f = fn(m, "_af_remote_leaf", false);
    AfMem x = SLOT(f);
    st(f, 0, x);
    call1(f, "_$s5AfLib4leafyS2iYaFTu", false, x);
    af_return(f);
    af_end(f);

    f = fn(m, "_af_remote_ask", true);
    AfMem a[4], e = SLOT(f);
    for (int k = 0; k < 4; ++k) { a[k] = SLOT(f); st(f, k, a[k]); }
    AfCall c;
    af_call_begin(f, &c, (AfCallee){ AF_CALLEE_DESCRIPTOR, NULL, { 3, 8 }, true, AF_RESULTS(1, 0) });
    ld(f, 20, a[0]); ld(f, 0, a[1]); ld(f, 1, a[2]); ld(f, 2, a[3]);
    af_call_end(f, &c);
    AfBlock failed = af_block(f);
    st(f, 20, e);
    af_branch_zero(f, 20, true, false, failed);
    af_return(f);
    af_place(f, failed);
    ld(f, 20, e);
    af_throw(f);
    af_end(f);

    f = fn(m, "_af_remote_apply", true);
    AfMem body = af_slot(f, 16, 8);
    x = SLOT(f);
    st(f, 0, body); st(f, 1, af_at(body, 8)); st(f, 2, x);
    af_call_begin(f, &c, (AfCallee){ AF_CALLEE_CLOSURE, NULL, body, true, 0 });
    ld(f, 0, x);
    af_call_end(f, &c);
    failed = af_block(f);
    af_branch_zero(f, 20, true, false, failed);
    af_return(f);
    af_place(f, failed);
    af_unreachable(f);
    af_end(f);
}

static const char client_library[] =
    "import AfLib\n"
    "@_silgen_name(\"af_remote_leaf\") func afRemoteLeaf(_ x: Int) async -> Int\n"
    "@_silgen_name(\"af_remote_ask\") func afRemoteAsk<T: Remote>(_ t: T, _ x: Int) async throws -> Int\n"
    "@_silgen_name(\"af_remote_apply\") func afRemoteApply(_ f: (Int) async throws -> Int, _ x: Int) async throws -> Int\n"
    "func ask(_ r: some Remote, _ x: Int) async throws -> Int { try await afRemoteAsk(r, x) }\n"
    "func test() async throws {\n"
    "    let remote = makeRemote(100), closure = makeClosure(200)\n"
    "    for i in 8..<60 {\n"
    "        expect(await afRemoteLeaf(i) == 5 * i)\n"
    "        expect(try await ask(remote, i) == i + 100)\n"
    "        expect(try await afRemoteApply(closure, i) == i + 200)\n"
    "        do { _ = try await ask(remote, 7); expect(false) } catch let e as RemoteError { expect(e.code == 100) }\n"
    "    }\n"
    "}\n";

/* ---- Refusals: the object must become unwritable, with a reason ---- */

static void bad_open_block(AfFunc *f) { af_block(f); af_return(f); }
static void bad_twice(AfFunc *f) { AfBlock b = af_block(f); af_place(f, b); af_place(f, b); af_return(f); }
static void bad_fall(AfFunc *f) { (void)f; }
static void bad_throw(AfFunc *f) { af_throw(f); }
static void bad_align(AfFunc *f) { af_slot(f, 32, 32); af_return(f); }
static void bad_size(AfFunc *f) { af_slot(f, INT32_MAX - 40, 8); af_slot(f, 64, 8); af_return(f); }
static void bad_register(AfFunc *f) { ld(f, 18, SLOT(f)); af_return(f); }
static void bad_store(AfFunc *f) { st(f, 16, (AfMem){ 22, 1 << 20 }); af_return(f); }
static void bad_move(AfFunc *f) { af_load(af_builder(f), af_text(f), 0, SLOT(f), 3); af_return(f); }
static void bad_block(AfFunc *f) { af_jump(f, 5); }
static void bad_cond(AfFunc *f) { AfBlock b = af_block(f); af_branch_cond(f, 14, b); af_place(f, b); af_return(f); }
static void bad_incoming(AfFunc *f) { af_incoming(f, 0, 8, 8); af_return(f); }
static void bad_meta(AfFunc *f) { af_meta(af_builder(f), af_text(f), 0, (AfMeta){ .kind = AF_META_SYMBOL }); af_return(f); }
static void bad_open_call(AfFunc *f) { AfCall c; af_call_begin(f, &c, sym("_xTu", false, 0)); af_return(f); }
static void bad_jump_in_call(AfFunc *f) {
    AfCall c;
    AfBlock b = af_block(f);
    af_call_begin(f, &c, sym("_xTu", false, 0));
    af_branch_zero(f, 0, true, true, b);
    af_call_end(f, &c);
    af_place(f, b);
    af_return(f);
}
static void bad_nested(AfFunc *f) { AfCall a, b; af_call_begin(f, &a, sym("_xTu", false, 0)); af_call_begin(f, &b, sym("_xTu", false, 0)); }
static void bad_end(AfFunc *f) { AfCall c = {0}; af_call_end(f, &c); af_return(f); }
static void bad_callee(AfFunc *f) { AfCall c; af_call_begin(f, &c, sym(NULL, false, 0)); af_call_end(f, &c); af_return(f); }
static void bad_stack(AfFunc *f) {
    AfCall c;
    af_call_begin(f, &c, sym("_xTu", false, 0));
    af_call_stack(f, &c, 0, (AfMem){ 31, 0 }, 8);
    af_call_end(f, &c);
    af_return(f);
}
static void bad_no_resume(AfFunc *f) { af_suspend(f, &(AfSuspend){ "_x", -1, -1, false, -1 }); af_return(f); }
static void bad_untaken(AfFunc *f) { af_suspend(f, &(AfSuspend){ "_x", -1, -1, false, af_resume_point(f) }); af_return(f); }
static void bad_unused(AfFunc *f) { af_resume_address(f, 0, af_resume_point(f)); af_return(f); }
static void bad_reused(AfFunc *f) {
    AfResume p = af_resume_point(f);
    af_suspend(f, &(AfSuspend){ "_x", 0, -1, false, p });
    af_suspend(f, &(AfSuspend){ "_x", 0, -1, false, p });
    af_return(f);
}

static void test_refusals(void) {
    void (*const bad[])(AfFunc *) = {
        bad_open_block, bad_twice, bad_fall, bad_throw, bad_align, bad_size, bad_register, bad_store, bad_move,
        bad_block, bad_cond, bad_incoming, bad_meta, bad_open_call, bad_jump_in_call, bad_nested, bad_end,
        bad_callee, bad_stack, bad_no_resume, bad_untaken, bad_unused, bad_reused,
    };
    CgModule *mod = malloc(sizeof(*mod));
    assert(mod);
    AfModule m;
    int count = sizeof(bad) / sizeof(bad[0]);
    for (int i = 0; i < count; ++i) {
        cg_mod_init(mod, "Native");
        af_module_init(&m, mod);
        AfFunc *f = fn(&m, "_f", false);
        CHECK(f && me_ok(&mod->me));
        bad[i](f);
        bool ok = af_end(f);
        if (ok || me_ok(&mod->me)) { fprintf(stderr, "case %d was accepted\n", i); exit(1); }
        CHECK(!strncmp(me_error(&mod->me), "async frame: ", 13));
        CHECK(!af_begin(&m, &(AfOptions){ .symbol = "_g" }));
        af_module_finish(&m);
        af_module_free(&m);
        cg_mod_free(mod);
    }
    const AfOptions options[] = {
        { .symbol = "" }, { .symbol = "_f" }, { .symbol = "_g", .stack_bytes = 1 << 20 },
        { .symbol = "_g", .incoming_bytes = UINT32_MAX }, { .symbol = "_g", .linkage = (AfLinkage)9 },
    };
    for (int i = 0; i < 6; ++i) {
        cg_mod_init(mod, "Native");
        af_module_init(&m, mod);
        AfFunc *f = fn(&m, "_f", false);
        if (i < 5) {                /* the last case leaves _f open */
            af_return(f);
            CHECK(af_end(f) && m.nentries == 1);
        }
        AfFunc *g = af_begin(&m, &options[i < 5 ? i : 4]);
        af_end(g);
        CHECK(!me_ok(&mod->me));
        if (i == 5) af_end(f);
        af_module_free(&m);
        cg_mod_free(mod);
    }

    /* Tables: one entry per function, one return per call, and a second emitter
     * that adds to the same section keeps the base. */
    cg_mod_init(mod, "Native");
    for (int round = 0; round < 2; ++round) {
        af_module_init(&m, mod);
        for (int i = 0; i < 40; ++i) {
            char name[16];
            snprintf(name, sizeof(name), "_f%d_%d", round, i);
            AfFunc *f = fn(&m, name, false);
            AfMem x = SLOT(f);
            call1(f, "_xTu", false, x);
            af_hop(f, af_slot(f, 16, 8));
            call1(f, "_xTu", false, x);
            af_return(f);
            CHECK(af_end(f));
        }
        CHECK(m.nentries == 40 && m.nreturns == 80 && m.ncontinuations == 40);
        af_module_finish(&m);
        af_module_free(&m);
    }
    static const struct { const char *base; size_t bytes; } tables[] = {
        { "___swift_async_entry_functlets", 320 }, { "___swift_async_ret_functlets", 640 },
        { "___swift_async_cont_functlets", 320 },
    };
    for (int i = 0; i < 3; ++i) {
        int base = me_find_sym(&mod->me, tables[i].base);
        CHECK(base >= 0 && !mod->me.syms[base].sec_off);
        const MeSec *s = &mod->me.secs[mod->me.syms[base].sec_idx];
        CHECK(s->len == tables[i].bytes);
        for (size_t off = 0; off < s->len; off += 4) {
            int32_t addend;
            memcpy(&addend, s->data + off, 4);
            CHECK(addend == -(int32_t)off);
        }
    }
    CHECK(me_ok(&mod->me));
    cg_mod_free(mod);
    free(mod);
    printf("refusals: %d misuses rejected, tables checked\n", count + 6);
}

/* ---- Driver ---- */

typedef struct {
    const char *name;
    void (*emit)(AfModule *);
    const char *client;
    void (*extra)(FILE *);
} Part;

static const Part parts[] = {
    { "calls", emit_calls, client_calls, NULL },
    { "stack", emit_stack, client_stack, client_many },
    { "blocks", emit_blocks, client_blocks, client_flow },
    { "frames", emit_frames, client_frames, NULL },
    { "suspend", emit_suspend, client_suspend, NULL },
    { "moves", emit_moves, text_moves, client_moves },
    { "trace", emit_trace, client_trace, NULL },
    { "library", emit_library, client_library, NULL },
};
enum { NPARTS = sizeof(parts) / sizeof(parts[0]), JOBS = 6 };

static const char prelude[] =
    "import Foundation\n"
    "nonisolated(unsafe) var alive = 0\n"
    "let lock = NSLock()\n"
    "public final class Token: Sendable {\n"
    "    let one = 1\n"
    "    init() { lock.withLock { alive += 1 } }\n"
    "    deinit { lock.withLock { alive -= 1 } }\n"
    "}\n"
    "func expect(_ ok: Bool, _ tag: Int = 0, line: Int = #line) {\n"
    "    if !ok { print(\"failed at line \\(line), tag \\(tag)\"); exit(1) }\n"
    "}\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        try await test()\n"
    "        for _ in 0..<100 where lock.withLock({ alive }) != 0 { try await Task.sleep(nanoseconds: 1_000_000) }\n"
    "        expect(lock.withLock { alive } == 0)\n"
    "        print(\"client passed\")\n"
    "    }\n"
    "}\n";

/* The scheduler expects x19, x23-x28 and d8-d15 back, and x18 belongs to the system.
 * No instruction we emit may name one of them as its (second) data register. */
static void check_registers(const MeBuilder *m, int text) {
    const MeSec *s = &m->secs[text];
    for (size_t off = 0; off < s->len; off += 4) {
        uint32_t word;
        memcpy(&word, s->data + off, 4);
        if ((word & 0x7C000000u) == 0x14000000u || word >> 24 == 0x54 || (word & 0x7E000000u) == 0x34000000u ||
            word >> 24 >= 0xD4) {
            /* Branches and system instructions, but 0xF8 and up are moves again. */
            if (word >> 24 < 0xD8 || word >> 24 == 0x54) continue;
        }
        bool pair = (word & 0x3A000000u) == 0x28000000u;
        bool fp = (pair || (word & 0x3A000000u) == 0x38000000u) ? word >> 26 & 1 : (word & 0xFFFFFC00u) == 0x9E670000u;
        for (int i = 0; i <= pair; ++i) {
            uint32_t reg = (i ? word >> 10 : word) & 31;
            CHECK(fp ? reg < 8 || reg > 15 : reg != 18 && reg != 19 && (reg < 23 || reg > 28));
        }
    }
}

static void write_object(const Part *part, bool poison, const char *path) {
    CgModule *mod = malloc(sizeof(*mod));
    assert(mod);
    cg_mod_init(mod, "Native");
    AfModule m;
    af_module_init(&m, mod);
    m.poison = poison;
    part->emit(&m);
    af_module_finish(&m);
    if (!me_ok(&mod->me)) fprintf(stderr, "%s: %s\n", part->name, me_error(&mod->me));
    check_registers(&mod->me, m.text);
    CHECK(me_ok(&mod->me) && cg_mod_write_obj(mod, path, CG_PLAT_MACOS));
    af_module_free(&m);
    cg_mod_free(mod);
    free(mod);
}

static void shell(const char *command) {
    if (system(command) == 0) return;
    fprintf(stderr, "failed: %s\n", command);
    system("tail -30 log 1>&2");
    exit(1);
}

static void run_part(const Part *part, bool emit_only) {
    char dir[64];
    snprintf(dir, sizeof(dir), "async_frame.%s.XXXXXX", part->name);
    CHECK(mkdtemp(dir) && !chdir(dir));
    write_object(part, false, "plain.o");
    write_object(part, true, "poison.o");
    FILE *out = fopen("Client.swift", "w");
    CHECK(out && fputs(prelude, out) >= 0 && fputs(part->client, out) >= 0);
    bool linked = part->emit == emit_library;
    if (linked) {
        FILE *lib = fopen("AfLib.swift", "w");
        CHECK(lib && fputs(library, lib) >= 0 && !fclose(lib));
    }
    if (part->extra) part->extra(out);
    CHECK(!fclose(out));
    if (emit_only) { printf("%s: %s\n", part->name, dir); return; }
    if (linked)
        shell("swiftc -swift-version 6 -parse-as-library -O -emit-library -emit-module -module-name AfLib "
              "AfLib.swift -o libAfLib.dylib -Xlinker -install_name -Xlinker @rpath/libAfLib.dylib > log 2>&1");
    static const char *const levels[] = { "-Onone", "-O" }, *const objects[] = { "plain", "poison" };
    for (int i = 0; i < 2; ++i) {
        char command[512];
        snprintf(command, sizeof(command), "swiftc -swift-version 6 -parse-as-library %s -I . -c Client.swift "
                 "-o client%d.o > log 2>&1", levels[i], i);
        shell(command);
        for (int j = 0; j < 2; ++j) {
            snprintf(command, sizeof(command), "swiftc client%d.o %s.o %s %s -o run > log 2>&1", i, objects[j],
                     j ? "-Xlinker -dead_strip" : "", linked ? "-L . -lAfLib -Xlinker -rpath -Xlinker @executable_path" : "");
            shell(command);
            shell("perl -e 'alarm 60; exec @ARGV' leaks -quiet -atExit -- ./run > log 2>&1 && "
                  "grep -q 'client passed' log && grep -q ' 0 leaks for 0 total leaked bytes' log");
        }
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
    if (!any) test_refusals();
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
    puts(failed ? "async frame tests FAILED" : "async frame tests passed");
    return failed != 0;
}
