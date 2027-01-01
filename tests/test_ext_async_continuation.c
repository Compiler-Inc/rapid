/* Continuations from async_continuation.c against swiftc: every kind, results of all
 * shapes, both directions, resumed at once, from other threads and from other tasks.
 *
 *   test_ext_async_continuation [part ...]
 *   test_ext_async_continuation --emit-only   leave the objects and clients behind
 */
#include "../compiler/async_continuation.h"
#include <assert.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* ---- Types ---- */

typedef struct {
    const char *name, *swift;
    AfMeta meta;
    const char *make, *ok;      /* Swift expressions over i, and over v and i */
    CgAbiType abi;
    bool generic;
} Type;

#define SYM(s) { .kind = AF_META_SYMBOL, .symbol = s }
#define ACC(s) { .kind = AF_META_ACCESSOR, .symbol = s }

static Type types[] = {
    { "int", "Int", SYM("_$sSiN"), "i", "v == i", {0}, false },
    { "double", "Double", SYM("_$sSdN"), "Double(i) + 0.5", "v == Double(i) + 0.5", {0}, false },
    { "string", "String", SYM("_$sSSN"), "\"a string too long to be stored inline \\(i)\"",
      "v == \"a string too long to be stored inline \\(i)\"", {0}, false },
    { "void", "Void", SYM("_$sytN"), "()", "v == ()", {0}, false },
    { "empty", "Empty", ACC("_$s6Client5EmptyVMa"), "Empty()", "type(of: v) == Empty.self", {0}, false },
    { "token", "Token", ACC("_$s6Client5TokenCMa"), "Token(i)", "v.id == i", {0}, false },
    { "small", "Small", ACC("_$s6Client5SmallVMa"), "Small(i)", "v == Small(i)", {0}, false },
    { "big", "Big", ACC("_$s6Client3BigVMa"), "Big(i)", "v.ok(i)", {0}, false },
    { "weak", "Weak", ACC("_$s6Client4WeakVMa"), "Weak(i)", "v.ok(i)", {0}, false },
    { "gen", "T", {0}, "", "", {0}, true },
};
enum { NTYPES = sizeof(types) / sizeof(types[0]) };

static void init_types(void) {
    CgAbiType word = cg_abi_type_prim(CG_ABI_INT), string = cg_abi_type_prim(CG_ABI_STRING);
    CgAbiType object = cg_abi_type_prim(CG_ABI_CLASS);
    CgAbiLayout l;
    types[0].abi = word;
    types[1].abi = cg_abi_type_prim(CG_ABI_DOUBLE);
    types[2].abi = string;
    memset(&l, 0, sizeof(l));
    cg_abi_layout_struct(NULL, 0, &l);
    types[3].abi = types[4].abi = cg_abi_type_struct_val(&l);
    types[5].abi = object;
    /* Seven bytes: 4 + 2 + 1. */
    CgAbiType small[] = { cg_abi_type_prim(CG_ABI_INT32), cg_abi_type_prim(CG_ABI_INT16),
                          cg_abi_type_prim(CG_ABI_INT8) };
    cg_abi_layout_struct(small, 3, &l);
    types[6].abi = cg_abi_type_struct_val(&l);
    /* Ten words, more than fit in registers. */
    CgAbiType big[] = { word, string, object, word, string, object, word };
    cg_abi_layout_struct(big, 7, &l);
    CHECK(l.size == 72);
    types[7].abi = cg_abi_type_struct_val(&l);
    CgAbiType weak[] = { word, word };
    cg_abi_layout_struct(weak, 2, &l);
    l.is_nontrivial = l.is_non_bitwise_takable = true;
    types[8].abi = cg_abi_type_struct_val(&l);
}

/* ---- Emitted code ---- */

static AfMem at(uint8_t base, uint32_t off) { return (AfMem){ .base = base, .off = off }; }
static AfMeta in(AfMem mem) { return (AfMeta){ .kind = AF_META_MEM, .mem = mem }; }

static void copy(AfFunc *f, AfMem from, AfMem to, uint32_t size) {
    for (uint32_t i = 0, n; i < size; i += n) {
        n = size - i >= 8 ? 8 : 1;
        af_load(af_builder(f), af_text(f), 10, af_at(from, i), n);
        af_store(af_builder(f), af_text(f), 10, af_at(to, i), n);
    }
}

/* An async function (out, a, b) whose first arguments and metadata are in slots. */
typedef struct {
    AfFunc *f;
    AfMem out, a, b, meta;
    AfContinuation c;
} Fn;

static void open_fn(Fn *fn, AfModule *m, const char *kind, const char *key, const Type *type,
                    AfContinuationType ct, const char *function) {
    char name[96];
    snprintf(name, sizeof(name), "_%s_%s", kind, key);
    AfFunc *f = fn->f = af_begin(m, &(AfOptions){ .symbol = name, .linkage = AF_PUBLIC, .throws = ct.throwing });
    MeBuilder *b = af_builder(f);
    int t = af_text(f);
    AfMem *slots[] = { &fn->out, &fn->a, &fn->b, &fn->meta };
    bool closure = !strcmp(kind, "with");
    for (int i = 0; i < 4; ++i) *slots[i] = af_slot(f, 8, 8);
    af_store(b, t, 0, fn->out, 8);
    af_store(b, t, 1, fn->a, 8);
    af_store(b, t, 2, fn->b, 8);
    if (type->generic) af_store(b, t, closure ? 3 : 2, fn->meta, 8);
    else { af_meta(b, t, 0, type->meta); af_store(b, t, 0, fn->meta, 8); }
    if (type->generic) ct.result.meta = in(fn->meta);
    fn->c = (AfContinuation){ .type = ct, .function = function, .result = fn->out };
    if (!type->generic) fn->c.result = af_slot(f, type->abi.layout.size ? type->abi.layout.size : 8, 16);
    if (ct.throwing) {
        fn->c.thrown = af_block(f);
        fn->c.error = af_slot(f, 8, 8);
    }
}

static void close_fn(Fn *fn, const Type *type) {
    AfFunc *f = fn->f;
    MeBuilder *b = af_builder(f);
    int t = af_text(f);
    if (!type->generic) {
        af_load(b, t, 0, fn->out, 8);
        afq_take(b, t, (AfType){ &type->abi, in(fn->meta) }, fn->c.result);
    }
    af_return(f);
    if (fn->c.type.throwing) {
        af_place(f, fn->c.thrown);
        af_load(b, t, 20, fn->c.error, 8);
        af_throw(f);
    }
    CHECK(af_end(f) || !me_ok(b));
}

/* A synchronous function (handle, pointer, metadata). The words are at sp, and x19 is
 * the pointer. */
static void sync_open(AfModule *m, const char *kind, const char *key) {
    MeBuilder *b = &m->mod->me;
    char name[96];
    snprintf(name, sizeof(name), "_%s_%s", kind, key);
    me_align(b, m->text, 2);
    me_def_here(b, name, m->text, true, false, false);
    static const uint32_t code[] = { 0xa9bf7bfd, 0x910003fd, 0xa9bf53f3, 0xa9bf5bf5, 0xd100c3ff,
                                     0xa90007e0, 0xf9000be2, 0xaa0103f3 };
    for (size_t i = 0; i < sizeof(code) / 4; ++i) me_emit_u32(b, m->text, code[i]);
}
static void sync_close(AfModule *m) {
    static const uint32_t code[] = { 0x9100c3ff, 0xa8c15bf5, 0xa8c153f3, 0xa8c17bfd, 0xd65f03c0 };
    for (size_t i = 0; i < sizeof(code) / 4; ++i) me_emit_u32(&m->mod->me, m->text, code[i]);
}

static void emit_kind(AfModule *m, bool checked, bool throwing) {
    MeBuilder *b = &m->mod->me;
    int t = m->text;
    for (int i = 0; i < NTYPES; ++i) {
        const Type *type = &types[i];
        const char *key = type->name;
        AfContinuationType ct = { .result = { type->generic ? NULL : &type->abi, type->meta },
                                  .throwing = throwing, .checked = checked };
        Fn fn;
        open_fn(&fn, m, "with", key, type, ct, "with()");
        af_continuation_begin(fn.f, &fn.c);
        af_continuation_call(fn.f, &fn.c, fn.a);
        af_continuation_await(fn.f, &fn.c);
        close_fn(&fn, type);

        /* Resumed in the body, by our own code. */
        open_fn(&fn, m, "inline", key, type, ct, "a function with a long name(_:)");
        AfMem value = fn.a;
        if (!type->generic && type->abi.layout.is_non_bitwise_takable) {
            /* Not movable by a copy: take it into a slot. */
            value = af_slot(fn.f, type->abi.layout.size, 16);
            af_address(b, t, 0, value);
            af_load(b, t, 1, fn.a, 8);
            af_load(b, t, 2, fn.meta, 8);
            afq_witness(b, t, 2, AFQ_TAKE);
        } else if (!type->generic) {
            value = af_slot(fn.f, type->abi.layout.size ? type->abi.layout.size : 8, 16);
            af_load(b, t, 9, fn.a, 8);
            copy(fn.f, at(9, 0), value, type->abi.layout.size);
        }
        af_continuation_begin(fn.f, &fn.c);
        af_resume_returning(b, t, fn.c.type, fn.c.handle,
                            !type->generic && !type->abi.layout.size ? NULL : &value);
        af_continuation_await(fn.f, &fn.c);
        close_fn(&fn, type);

        if (type->generic) ct.result.meta = in(at(31, 16));
        AfContinuationType named = ct;
        if (type->generic) named.result.meta = in(at(31, 0));
        sync_open(m, "type", key);
        af_continuation_metadata(b, t, named);
        sync_close(m);
        sync_open(m, "ret", key);
        AfMem pointed = type->generic ? at(31, 8) : at(19, 0);
        af_resume_returning(b, t, ct, at(31, 0), &pointed);
        sync_close(m);
        sync_open(m, "res", key);
        af_resume_with(b, t, ct, at(31, 0), at(31, 8));
        sync_close(m);
        if (!throwing) continue;
        sync_open(m, "thr", key);
        af_resume_throwing(b, t, ct, at(31, 0), at(19, 0));
        sync_close(m);
    }
}

static void emit_unsafe(AfModule *m) { emit_kind(m, false, false); }
static void emit_unsafe_throwing(AfModule *m) { emit_kind(m, false, true); }
static void emit_checked(AfModule *m) { emit_kind(m, true, false); }
static void emit_checked_throwing(AfModule *m) { emit_kind(m, true, true); }

/* Three waits in one function, back on the caller's executor after each, and code
 * between them. Arguments: executor pair in x0 and x1, closure in x2 and x3. */
static void emit_executor(AfModule *m) {
    const Type *type = &types[2];
    AfFunc *f = af_begin(m, &(AfOptions){ .symbol = "_on_executor", .linkage = AF_PUBLIC, .throws = true });
    MeBuilder *b = af_builder(f);
    int t = af_text(f);
    AfMem executor = af_slot(f, 16, 8), body = af_slot(f, 16, 8), value = af_slot(f, 16, 8);
    AfMem error = af_slot(f, 8, 8);
    af_store(b, t, 0, executor, 8);
    af_store(b, t, 1, af_at(executor, 8), 8);
    af_store(b, t, 2, body, 8);
    af_store(b, t, 3, af_at(body, 8), 8);
    AfBlock thrown = af_block(f);
    af_hop(f, executor);
    for (int i = 0; i < 3; ++i) {
        AfContinuation c = { .type = { .result = { &type->abi, type->meta }, .throwing = true, .checked = i != 1 },
                             .function = i ? "naïve(function:)" : "", .result = value, .has_executor = true,
                             .executor = executor, .thrown = thrown, .error = error };
        af_continuation_begin(f, &c);
        /* Inline: hand the continuation to a function of the client. */
        af_load(b, t, 0, c.handle, 8);
        af_load(b, t, 20, af_at(body, 8), 8);
        me_emit_bl(b, t, c.type.checked ? "_client_checked" : "_client_unsafe");
        af_continuation_await(f, &c);
        af_load(b, t, 0, value, 8);
        af_load(b, t, 1, af_at(value, 8), 8);
        me_emit_bl(b, t, "_client_resumed");
        af_load(b, t, 0, af_at(value, 8), 8);
        me_emit_bl(b, t, "_swift_bridgeObjectRelease");
    }
    af_return(f);
    af_place(f, thrown);
    me_emit_bl(b, t, "_client_caught");
    af_load(b, t, 20, error, 8);
    af_throw(f);
    af_end(f);
}

static void emit_misuse(AfModule *m) {
    emit_kind(m, true, true);
}

/* ---- Clients ---- */

static const char prelude[] =
    "import Foundation\n"
    "nonisolated(unsafe) var alive = 0\n"
    "let lock = NSLock()\n"
    "public struct Empty: Sendable { public init() {} }\n"
    "public final class Token: Sendable {\n"
    "    public let id: Int\n"
    "    public init(_ i: Int) { id = i; lock.withLock { alive += 1 } }\n"
    "    deinit { lock.withLock { alive -= 1 } }\n"
    "}\n"
    "public struct Small: Sendable, Equatable {\n"
    "    var a: Int32, b: Int16, c: Int8\n"
    "    public init(_ i: Int) { a = Int32(i) * 100_003; b = Int16(i) * 7; c = Int8(i & 63) }\n"
    "}\n"
    "public struct Big: Sendable {\n"
    "    var a: Int, s: String, t: Token, b: Int, u: String, v: Token, c: Int\n"
    "    public init(_ i: Int) {\n"
    "        a = i; s = \"first string that is not inline \\(i)\"; t = Token(i); b = -i\n"
    "        u = \"u\\(i)\"; v = Token(i + 1); c = i * 3\n"
    "    }\n"
    "    func ok(_ i: Int) -> Bool {\n"
    "        a == i && s == \"first string that is not inline \\(i)\" && t.id == i && b == -i\n"
    "            && u == \"u\\(i)\" && v.id == i + 1 && c == i * 3\n"
    "    }\n"
    "}\n"
    "/* Released before the leak check, which cannot follow an object to its weak table. */\n"
    "nonisolated(unsafe) var anchor: Anchor! = Anchor()\n"
    "public final class Anchor: Sendable {}\n"
    "public struct Weak: @unchecked Sendable {\n"
    "    weak var t: Anchor?\n"
    "    var n: Int\n"
    "    public init(_ i: Int) { t = anchor; n = i }\n"
    "    func ok(_ i: Int) -> Bool { t === anchor && n == i }\n"
    "}\n"
    "struct Failed: Error { let id: Int, token: Token }\n"
    "func expect(_ ok: Bool, _ tag: Int = 0, line: Int = #line) {\n"
    "    if !ok { print(\"failed at line \\(line), tag \\(tag)\"); exit(1) }\n"
    "}\n"
    "/* Pass initialized memory whose value the callee consumes. */\n"
    "func give<V>(_ value: V, _ body: (UnsafeMutablePointer<V>) -> Void) {\n"
    "    let p = UnsafeMutablePointer<V>.allocate(capacity: 1)\n"
    "    p.initialize(to: value)\n"
    "    body(p)\n"
    "    p.deallocate()\n"
    "}\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        try await test()\n"
    "        for _ in 0..<500 where lock.withLock({ alive }) != 0 { try await Task.sleep(nanoseconds: 1_000_000) }\n"
    "        expect(lock.withLock { alive } == 0)\n"
    "        anchor = nil\n"
    "        print(\"client passed\")\n"
    "    }\n"
    "}\n";

static void client_declare(FILE *out, bool checked, bool throwing) {
    const char *kind = checked ? "CheckedContinuation" : "UnsafeContinuation";
    const char *failure = throwing ? "any Error" : "Never";
    for (int i = 0; i < NTYPES; ++i) {
        const char *n = types[i].name, *s = types[i].swift, *g = types[i].generic ? "<T: Sendable>" : "";
        /* Conformance to a marker protocol adds no argument. */
        char handle[96];
        snprintf(handle, sizeof(handle), checked ? "UnsafePointer<%s<%s, %s>>" : "%s<%s, %s>", kind, s, failure);
        fprintf(out, "@_silgen_name(\"with_%s\") func with_%s%s(_ out: UnsafeMutablePointer<%s>, "
                     "_ body: (%s<%s, %s>) -> Void) async%s\n",
                n, n, g, s, kind, s, failure, throwing ? " throws" : "");
        fprintf(out, "@_silgen_name(\"inline_%s\") func inline_%s%s(_ out: UnsafeMutablePointer<%s>, "
                     "_ value: UnsafeMutablePointer<%s>) async%s\n", n, n, g, s, s, throwing ? " throws" : "");
        fprintf(out, "@_silgen_name(\"ret_%s\") func ret_%s%s(_ c: %s, _ value: UnsafeMutablePointer<%s>)\n",
                n, n, g, handle, s);
        fprintf(out, "@_silgen_name(\"type_%s\") func type_%s%s() -> %s<%s, %s>.Type\n", n, n, g, kind, s, failure);
        fprintf(out, "@_silgen_name(\"res_%s\") func res_%s%s(_ c: %s, _ value: UnsafeMutablePointer<Result<%s, %s>>)\n",
                n, n, g, handle, s, failure);
        if (throwing)
            fprintf(out, "@_silgen_name(\"thr_%s\") func thr_%s%s(_ c: %s, _ value: UnsafeMutablePointer<any Error>)\n",
                    n, n, g, handle);
    }
}

static void client_kind(FILE *out, bool checked, bool throwing) {
    const char *kind = checked ? "CheckedContinuation" : "UnsafeContinuation";
    const char *failure = throwing ? "any Error" : "Never";
    client_declare(out, checked, throwing);
    const char *open = checked ? "withUnsafePointer(to: c) { c in " : "do { ";
    for (int i = 0; i < NTYPES; ++i) {
        const Type *type = &types[i];
        const char *n = type->name, *s = type->swift, *try = throwing ? "try " : "";
        fprintf(out,
            "func one_%s%s(_ i: Int, _ mode: Int, _ make: @escaping @Sendable (Int) -> %s) async throws -> %s {\n"
            "    let out = UnsafeMutablePointer<%s>.allocate(capacity: 1)\n"
            "    defer { out.deallocate() }\n"
            "    if mode == 5 {\n"
            "        let v = UnsafeMutablePointer<%s>.allocate(capacity: 1)\n"
            "        v.initialize(to: make(i))\n"
            "        defer { v.deallocate() }\n"
            "        %sawait inline_%s(out, v)\n"
            "        return out.move()\n"
            "    }\n"
            "    %sawait with_%s(out) { c in\n"
            "        switch mode {\n"
            "        case 0: c.resume(returning: make(i))\n"
            "        case 1: give(make(i)) { v in %sret_%s(c, v) } }\n"
            "        case 2: DispatchQueue.global().async { give(make(i)) { v in %sret_%s(c, v) } } }\n"
            "        case 3: Task.detached { await Task.yield(); give(make(i)) { v in %sret_%s(c, v) } } }\n"
            "        case 4: DispatchQueue.global().async { give(.success(make(i))) { v in %sres_%s(c, v) } } }\n",
            n, type->generic ? "<T: Sendable>" : "", s, s, s, s, try, n, try, n, open, n, open, n, open, n, open, n);
        if (throwing)
            fprintf(out,
            "        case 6: c.resume(throwing: Failed(id: i, token: Token(i)))\n"
            "        case 7: give(Failed(id: i, token: Token(i)) as any Error) { v in %sthr_%s(c, v) } }\n"
            "        case 8: DispatchQueue.global().async {\n"
            "            give(Failed(id: i, token: Token(i)) as any Error) { v in %sthr_%s(c, v) } } }\n"
            "        case 9: Task.detached { await Task.yield()\n"
            "            give(.failure(Failed(id: i, token: Token(i)))) { v in %sres_%s(c, v) } } }\n",
            open, n, open, n, open, n);
        fprintf(out,
            "        default: fatalError()\n"
            "        }\n"
            "    }\n"
            "    return out.move()\n"
            "}\n");
    }
    fprintf(out, "func test() async throws {\n");
    for (int g = 0; g < 2; ++g) for (int i = 0; i < NTYPES - 1; ++i)
        fprintf(out, "    expect((type_%s() as %s<%s, %s>.Type) as Any.Type == %s<%s, %s>.self)\n", g ? "gen" : types[i].name,
                kind, types[i].swift, failure, kind, types[i].swift, failure);
    fprintf(out,
                 "    for i in 0..<60 { for mode in 0..<%d {\n", throwing ? 10 : 6);
    for (int g = 0; g < 2; ++g) for (int i = 0; i < NTYPES - 1; ++i) {
        const Type *type = &types[i];
        fprintf(out, "        do { let v = try await one_%s(i, mode) { i in %s%s%s }; expect(mode < 6 && %s, mode) }\n"
                     "        catch let e as Failed { expect(mode >= 6 && e.id == i && e.token.id == i, mode) }\n",
                g ? "gen" : type->name, type->make, g ? " as " : "", g ? type->swift : "", type->ok);
    }
    fprintf(out, "    } }\n"
                 "    /* Many tasks at once. */\n"
                 "    try await withThrowingTaskGroup(of: Bool.self) { group in\n"
                 "        for i in 0..<200 {\n"
                 "            group.addTask { try await one_big(i, 1 + i %% 4) { i in Big(i) }.ok(i) }\n"
                 "            group.addTask { try await one_gen(i, 1 + i %% 4) { i in \"\\(i)\" } == \"\\(i)\" }\n"
                 "        }\n"
                 "        for try await ok in group { expect(ok) }\n"
                 "    }\n"
                 "}\n");
}

static void client_unsafe(FILE *out) { client_kind(out, false, false); }
static void client_unsafe_throwing(FILE *out) { client_kind(out, false, true); }
static void client_checked(FILE *out) { client_kind(out, true, false); }
static void client_checked_throwing(FILE *out) { client_kind(out, true, true); }

static void client_executor(FILE *out) {
    fputs(
    "@_silgen_name(\"on_executor\") @MainActor func onExecutor(_ e: UnownedSerialExecutor, _ body: () -> Void) async throws\n"
    "nonisolated(unsafe) var step = 0, failAt = -1, caught = 0\n"
    "func finish(_ step: Int, _ c: @escaping @Sendable (Result<String, any Error>) -> Void) {\n"
    "    expect(Thread.isMainThread)\n"
    "    let fail = step == failAt\n"
    "    DispatchQueue.global().async {\n"
    "        c(fail ? .failure(Failed(id: step, token: Token(step))) : .success(\"value of a long string \\(step)\"))\n"
    "    }\n"
    "}\n"
    "@_silgen_name(\"client_checked\") public func clientChecked(_ c: UnsafePointer<CheckedContinuation<String, any Error>>) {\n"
    "    let copy = c.pointee\n"
    "    finish(step) { copy.resume(with: $0) }\n"
    "}\n"
    "@_silgen_name(\"client_unsafe\") public func clientUnsafe(_ c: UnsafeContinuation<String, any Error>) {\n"
    "    finish(step) { c.resume(with: $0) }\n"
    "}\n"
    "@_silgen_name(\"client_resumed\") public func clientResumed(_ s: String) {\n"
    "    expect(Thread.isMainThread && s == \"value of a long string \\(step)\", step)\n"
    "    step += 1\n"
    "}\n"
    "@_silgen_name(\"client_caught\") public func clientCaught() { expect(Thread.isMainThread); caught += 1 }\n"
    "@MainActor func test() async throws {\n"
    "    for i in 0..<400 {\n"
    "        step = 0; failAt = i % 4 == 3 ? -1 : i % 4; caught = 0\n"
    "        do { try await onExecutor(MainActor.sharedUnownedExecutor) {}; expect(failAt < 0 && step == 3 && caught == 0) }\n"
    "        catch let e as Failed { expect(e.id == failAt && step == failAt && caught == 1 && Thread.isMainThread) }\n"
    "    }\n"
    "}\n", out);
}

static void client_misuse(FILE *out) {
    client_declare(out, true, true);
    fputs(
    "func ours(_ c: CheckedContinuation<Int, any Error>, _ i: Int) {\n"
    "    give(i) { v in withUnsafePointer(to: c) { ret_int($0, v) } }\n"
    "}\n"
    "func test() async throws {\n"
    "    let out = UnsafeMutablePointer<Int>.allocate(capacity: 1)\n"
    "    switch CommandLine.arguments.last! {\n"
    "    case \"twice\":\n"
    "        setvbuf(stdout, nil, _IONBF, 0)\n"
    "        try await with_int(out) { c in ours(c, 1); print(\"first\"); ours(c, 41) }\n"
    "    case \"leak\":\n"
    "        Task.detached {\n"
    "            let out = UnsafeMutablePointer<Int>.allocate(capacity: 1)\n"
    "            try await with_int(out) { _ in }\n"
    "        }\n"
    "        try await Task.sleep(nanoseconds: 100_000_000)\n"
    "        fflush(stdout)\n"
    "    default:\n"
    "        try await with_int(out) { c in ours(c, 1) }\n"
    "    }\n"
    "    out.deallocate()\n"
    "}\n", out);
}

typedef struct {
    const char *name;
    void (*emit)(AfModule *);
    void (*client)(FILE *);
} Part;

static const Part parts[] = {
    { "unsafe", emit_unsafe, client_unsafe },
    { "unsafe-throwing", emit_unsafe_throwing, client_unsafe_throwing },
    { "checked", emit_checked, client_checked },
    { "checked-throwing", emit_checked_throwing, client_checked_throwing },
    { "executor", emit_executor, client_executor },
    { "misuse", emit_misuse, client_misuse },
};
enum { NPARTS = sizeof(parts) / sizeof(parts[0]), JOBS = 6 };

/* ---- Refusals ---- */

static void refused(const char *reason, void (*emit)(AfModule *)) {
    CgModule *mod = malloc(sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Native");
    AfModule m;
    af_module_init(&m, mod);
    emit(&m);
    CHECK(me_error(&mod->me) && strstr(me_error(&mod->me), reason));
    af_module_free(&m);
    cg_mod_free(mod);
    free(mod);
}
static const AfContinuationType int_type = { .result = { &types[0].abi, SYM("_$sSiN") }, .checked = true };
static void bad_name(AfModule *m) {
    AfFunc *f = af_begin(m, &(AfOptions){ .symbol = "_f" });
    AfContinuation c = { .type = int_type, .result = af_slot(f, 8, 8) };
    af_continuation_begin(f, &c);
    af_end(f);
}
static void bad_result(AfModule *m) {
    AfFunc *f = af_begin(m, &(AfOptions){ .symbol = "_f" });
    AfContinuation c = { .type = int_type, .function = "f", .result = at(31, 0) };
    af_continuation_begin(f, &c);
    af_end(f);
}
static void bad_value(AfModule *m) { af_resume_returning(&m->mod->me, m->text, int_type, at(31, 0), NULL); }
static void bad_throw(AfModule *m) { af_resume_throwing(&m->mod->me, m->text, int_type, at(31, 0), at(31, 8)); }
static void bad_base(AfModule *m) {
    AfMem v = at(3, 0);
    af_resume_returning(&m->mod->me, m->text, int_type, at(31, 0), &v);
}
static void bad_meta(AfModule *m) {
    AfMem v = at(31, 8);
    af_resume_returning(&m->mod->me, m->text, (AfContinuationType){ .result = { NULL, {0} } }, at(31, 0), &v);
}

/* ---- Running ---- */

static void write_object(const Part *part, bool poison, const char *path) {
    CgModule *mod = malloc(sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Native");
    AfModule m;
    af_module_init(&m, mod);
    m.poison = poison;
    part->emit(&m);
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
    if (system("tail -30 log 1>&2")) {}
    exit(1);
}

static void run_part(const Part *part, bool emit_only) {
    char dir[64], command[512];
    snprintf(dir, sizeof(dir), "async_cont.%s.XXXXXX", part->name);
    CHECK(mkdtemp(dir) && !chdir(dir));
    write_object(part, false, "plain.o");
    write_object(part, true, "poison.o");
    FILE *out = fopen("Client.swift", "w");
    CHECK(out && fputs(prelude, out) >= 0);
    part->client(out);
    CHECK(!fclose(out));
    if (emit_only) { printf("%s: %s\n", part->name, dir); return; }
    static const char *const levels[] = { "-Onone", "-O" }, *const objects[] = { "plain", "poison" };
    for (int i = 0; i < 2; ++i) {
        snprintf(command, sizeof(command), "swiftc -swift-version 6 -parse-as-library -module-name Client %s "
                 "-c Client.swift -o client%d.o > log 2>&1", levels[i], i);
        shell(command);
        for (int j = 0; j < 2; ++j) {
            snprintf(command, sizeof(command), "swiftc client%d.o %s.o -o run > log 2>&1", i, objects[j]);
            shell(command);
            shell("perl -e 'alarm 20; exec @ARGV' ./run > log 2>&1");
            shell("perl -e 'alarm 60; exec @ARGV' leaks -quiet -atExit -- ./run > log 2>&1 && "
                  "grep -q 'client passed' log && grep -q ' 0 leaks for 0 total leaked bytes' log");
            if (strcmp(part->name, "misuse")) continue;
            /* A second resume traps and names the function, a dropped one warns. */
            shell("! perl -e 'alarm 20; exec @ARGV' ./run twice > log 2>&1 && grep -q '^first' log && "
                  "grep -q 'CONTINUATION MISUSE: with() tried to resume its continuation more than once, returning 41' log");
            shell("perl -e 'alarm 20; exec @ARGV' ./run leak > log 2>&1 && grep -q 'client passed' log && "
                  "grep -q 'CONTINUATION MISUSE: with() leaked its continuation' log");
        }
        printf("%s %s: passed, plain and poisoned, 0 leaks\n", part->name, levels[i]);
    }
    CHECK(!chdir(".."));
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    shell(command);
}

int main(int argc, char **argv) {
    init_types();
    bool emit_only = false, wanted[NPARTS] = { false }, any = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--emit-only")) { emit_only = true; continue; }
        int k = 0;
        while (k < NPARTS && strcmp(parts[k].name, argv[i])) ++k;
        if (k == NPARTS) { fprintf(stderr, "unknown part %s\n", argv[i]); return 2; }
        wanted[k] = any = true;
    }
    refused("without a function name", bad_name);
    refused("not a context slot", bad_result);
    refused("without its value", bad_value);
    refused("cannot throw", bad_throw);
    refused("volatile base", bad_base);
    refused("needs type metadata", bad_meta);
    puts("refusals: 6 passed");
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
    puts(failed ? "async continuation tests FAILED" : "async continuation tests passed");
    return failed != 0;
}
