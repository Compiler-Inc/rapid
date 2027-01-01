/*
 * Native arm64 interoperability. Build from the root with
 *   clang -std=c11 -Wall -Wextra -Werror -Icompiler tests/test_ext_generics.c \
 *     compiler/codegen_{abi,enum,generics}.c -o ext-generics
 * Run in a disposable build directory. --emit-only leaves the object and
 * Swift sources there for separate sanitizer, linker and leak checks.
 *
 * Both executables use the exact same client object. Only the implementation
 * of Lab changes: a Swift reference in one, our Mach-O object in the other.
 */
#include "../compiler/codegen_generics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)
#define COUNT(a) ((unsigned)(sizeof(a) / sizeof((a)[0])))

static void write_source(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static void check_arguments(CgModule *mod) {
    const CgGenericField bad[] = {{"a", CG_GENERIC_T0, false}, {"a", CG_GENERIC_T1, true}};
    const CgGenericField unknown = {"b", (CgGenericFieldKind)-1, false};
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 0, bad, 1));
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 3, bad, 1));
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 2, bad, 2));
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 1, bad + 1, 1));
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 1, &unknown, 1));
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 1, NULL, 1));
    CHECK(!cg_emit_generic_struct(mod, "Invalid", 1, bad, CG_MAX_FIELDS + 1));
    CHECK(!cg_emit_generic_struct(mod, "Bad-Name", 1, bad, 1));
    CHECK(!cg_emit_existential_init_fn(mod, NULL));
    CHECK(!cg_emit_existential_dispatch_fn(mod, "_invalid", 4095, 0));
    CHECK(!cg_emit_existential_dispatch_fn(mod, "_invalid", 0, 7));
    CgGenericSignature sig = {2, 2, 1};
    CgGenericWitnessCall call = {.gp_words = 1, .args = {2}};
    CHECK(!cg_emit_generic_witness_fn(mod, "_invalid", sig, &call));
    CHECK(!cg_emit_generic_copy_fn(mod, "_invalid", sig, 0, 2));
    CHECK(!mod->header_emitted && mod->me.secs[mod->secs.text].len == 0);
}

static void record(CgModule *mod, FILE *f, const char *name, unsigned params,
                   const CgGenericField *fields, unsigned count) {
    static const char *const types[] = {
        "A", "B", "Int", "Double", "Bool", "String", "A?", "B?", "[A]", "[B]"
    };
    CHECK(cg_emit_generic_struct(mod, name, params, fields, count));
    CHECK(!cg_emit_generic_struct(mod, name, params, fields, count));
    fprintf(f, "public struct %s<%s> {\n", name, params == 1 ? "A" : "A, B");
    for (unsigned i = 0; i < count; ++i) {
        fprintf(f, "  public %s %s: %s\n", fields[i].is_var ? "var" : "let",
                fields[i].name, types[fields[i].kind]);
    }
    fputs("  public init(", f);
    for (unsigned i = 0; i < count; ++i)
        fprintf(f, "%s%s: %s", i ? ", " : "", fields[i].name, types[fields[i].kind]);
    fputs(") {\n", f);
    for (unsigned i = 0; i < count; ++i)
        fprintf(f, "    self.%s = %s\n", fields[i].name, fields[i].name);
    fputs("  }\n}\n", f);
}

static void records(CgModule *mod, FILE *f) {
    const CgGenericField box[] = {{"value", CG_GENERIC_T0, true}};
    const CgGenericField tag[] = {{"number", CG_GENERIC_INT, true}};
    const CgGenericField list[] = {{"items", CG_GENERIC_ARRAY_T0, true}};
    const CgGenericField pair[] = {{"first", CG_GENERIC_T0, true}, {"second", CG_GENERIC_T1, true}};
    const CgGenericField mixed[] = {
        {"enabled", CG_GENERIC_BOOL, true}, {"rightValue", CG_GENERIC_T1, true},
        {"leftValue", CG_GENERIC_T0, false}, {"ratio", CG_GENERIC_DOUBLE, true},
        {"text", CG_GENERIC_STRING, true}, {"count", CG_GENERIC_INT, true},
        {"otherValue", CG_GENERIC_T1, false}
    };
    const CgGenericField wrapped[] = {
        {"head", CG_GENERIC_OPTIONAL_T0, true}, {"tail", CG_GENERIC_ARRAY_T1, true},
        {"backup", CG_GENERIC_OPTIONAL_T0, false}, {"more", CG_GENERIC_ARRAY_T1, false}
    };
    const CgGenericField wide[] = {
        {"a", CG_GENERIC_T0, false}, {"b", CG_GENERIC_INT, false},
        {"c", CG_GENERIC_INT, false}, {"d", CG_GENERIC_INT, false},
        {"e", CG_GENERIC_INT, false}, {"f", CG_GENERIC_INT, false},
        {"g", CG_GENERIC_INT, false}, {"h", CG_GENERIC_STRING, false},
        {"i", CG_GENERIC_BOOL, false}, {"j", CG_GENERIC_BOOL, false},
        {"k", CG_GENERIC_T1, false}, {"l", CG_GENERIC_T0, false}
    };
    record(mod, f, "Box", 1, box, COUNT(box));
    record(mod, f, "Empty", 1, NULL, 0);
    record(mod, f, "Tag", 1, tag, COUNT(tag));
    record(mod, f, "List", 1, list, COUNT(list));
    record(mod, f, "Pair", 2, pair, COUNT(pair));
    record(mod, f, "Mixed", 2, mixed, COUNT(mixed));
    record(mod, f, "Wrapped", 2, wrapped, COUNT(wrapped));
    record(mod, f, "Wide", 2, wide, COUNT(wide));
    /* Force a large frame, a long memberwise symbol and stack metadata. */
    CgGenericField many[CG_MAX_FIELDS];
    char labels[CG_MAX_FIELDS][16];
    for (unsigned i = 0; i < CG_MAX_FIELDS; ++i) {
        snprintf(labels[i], sizeof(labels[i]), "field%u", i);
        many[i] = (CgGenericField){labels[i], i % 2 ? CG_GENERIC_T1 : CG_GENERIC_T0, false};
    }
    record(mod, f, "Many", 2, many, CG_MAX_FIELDS);
}

static void functions(CgModule *mod) {
    CHECK(CG_EXISTENTIAL_SIZE == 40 && CG_EXISTENTIAL_METADATA_OFFSET == 24 &&
          CG_EXISTENTIAL_WITNESS_OFFSET == 32);
    CHECK(cg_emit_existential_init_fn(mod, "_ext_erase"));
    CHECK(!cg_emit_existential_init_fn(mod, "_ext_erase"));
    CHECK(cg_emit_existential_copy_fn(mod, "_ext_clone"));
    CHECK(cg_emit_existential_project_fn(mod, "_ext_project"));
    CHECK(cg_emit_existential_destroy_fn(mod, "_ext_destroy"));
    CHECK(cg_emit_existential_dispatch_fn(mod, "_ext_read", 0, 1));
    CHECK(cg_emit_existential_dispatch_fn(mod, "_ext_mix", 1, 2));
    CHECK(cg_emit_existential_dispatch_fn(mod, "_ext_large", 2, 1));
    CHECK(cg_emit_existential_dispatch_fn(mod, "_ext_scale", 3, 0));
    CHECK(cg_emit_existential_mutating_dispatch_fn(mod, "_ext_shift", 4, 1));
    CHECK(cg_emit_generic_map_fn(mod, "_ext_map"));
    CHECK(cg_emit_generic_equal_both_fn(mod, "_ext_equal"));
    CgGenericSignature two = {2, 2, 0};
    CHECK(cg_emit_generic_copy_fn(mod, "_ext_second", two, 1, 1));
    CgGenericSignature many = {9, 3, 0};
    CHECK(cg_emit_generic_copy_fn(mod, "_ext_ninth", many, 8, 2));
    CgGenericSignature sig = {3, 2, 2};
    CgGenericWitnessCall call = {
        .self_index = 1, .type_index = 1, .witness_index = 1,
        .requirement = 0, .gp_words = 1, .args = {2}
    };
    CHECK(cg_emit_generic_witness_fn(mod, "_ext_readSecond", sig, &call));
    sig.value_words = 5;
    call.requirement = 1;
    call.gp_words = 2;
    call.args[0] = 4;
    call.args[1] = 2;
    CHECK(cg_emit_generic_witness_fn(mod, "_ext_spilled", sig, &call));
}

static const char contracts[] =
    "public protocol Meter {\n"
    "    func read(_ x: Int) -> Int\n"
    "    func mix(_ x: Int, _ y: Int) -> Int\n"
    "    func large(_ x: Int) -> (Int, Int, Int, Int, Int)\n"
    "    func scale(_ x: Double) -> Double\n"
    "    mutating func shift(_ n: Int, _ y: Double) -> (Int, Int, Int, Int, Int)\n"
    "}\n"
    "public extension Meter {\n"
    "    func mix(_ x: Int, _ y: Int) -> Int { read(x) * 7 - y }\n"
    "    func large(_ x: Int) -> (Int, Int, Int, Int, Int) { (x, 2, 3, 4, read(x)) }\n"
    "    func scale(_ x: Double) -> Double { Double(read(0)) * x }\n"
    "    mutating func shift(_ n: Int, _ y: Double) -> (Int, Int, Int, Int, Int) { large(n) }\n"
    "}\n";

static const char reference[] =
    "@_silgen_name(\"ext_erase\")\n"
    "public func erase<T: Meter>(_ value: T) -> any Meter { value }\n"
    "@_silgen_name(\"ext_clone\")\n"
    "public func clone(_ value: any Meter) -> any Meter { value }\n"
    "@_silgen_name(\"ext_project\")\n"
    "public func project(_ buffer: UnsafeRawPointer) -> UnsafeRawPointer {\n"
    "    let type = buffer.load(fromByteOffset: 24, as: UnsafeRawPointer.self)\n"
    "    let vwt = type.load(fromByteOffset: -8, as: UnsafeRawPointer.self)\n"
    "    let flags = vwt.load(fromByteOffset: 80, as: UInt32.self)\n"
    "    if flags & 0x20000 == 0 { return buffer }\n"
    "    let mask = Int(flags & 255)\n"
    "    return buffer.load(as: UnsafeRawPointer.self) + ((16 + mask) & ~mask)\n"
    "}\n"
    "@_silgen_name(\"ext_destroy\")\n"
    "public func destroy(_ buffer: UnsafeMutableRawPointer) {\n"
    "    buffer.assumingMemoryBound(to: (any Meter).self).deinitialize(count: 1)\n"
    "}\n"
    "@_silgen_name(\"ext_read\")\n"
    "public func read(_ v: any Meter, _ x: Int) -> Int { v.read(x) }\n"
    "@_silgen_name(\"ext_mix\")\n"
    "public func mix(_ v: any Meter, _ x: Int, _ y: Int) -> Int { v.mix(x, y) }\n"
    "@_silgen_name(\"ext_large\")\n"
    "public func large(_ v: any Meter, _ x: Int) -> (Int, Int, Int, Int, Int) { v.large(x) }\n"
    "@_silgen_name(\"ext_scale\")\n"
    "public func scale(_ v: any Meter, _ x: Double) -> Double { v.scale(x) }\n"
    "@_silgen_name(\"ext_map\")\n"
    "public func transform<A, B>(_ value: A, _ body: (A) -> B) -> B { body(value) }\n"
    "@_silgen_name(\"ext_equal\")\n"
    "public func equalBoth<A: Equatable, B: Equatable>(_ a: A, _ b: B, _ c: A, _ d: B) -> Bool {\n"
    "    a == c && b == d\n"
    "}\n"
    "@_silgen_name(\"ext_second\")\n"
    "public func second<A, B>(_ a: A, _ b: B) -> B { b }\n"
    "@_silgen_name(\"ext_ninth\")\n"
    "public func ninth<A, B, C>(_ a: A, _ b: B, _ c: Int, _ d: Int, _ e: Int,\n"
    "    _ f: Int, _ g: Int, _ h: Int, _ i: C) -> C { i }\n"
    "@_silgen_name(\"ext_readSecond\")\n"
    "public func readSecond<A: Meter, B: Meter>(_ a: A, _ b: B, _ x: Int) -> Int { b.read(x) }\n"
    "@_silgen_name(\"ext_spilled\")\n"
    "public func spilled<A: Meter, B: Meter>(_ a: A, _ b: B, _ x: Int, _ y: Int, _ z: Int) -> Int {\n"
    "    b.mix(z, x)\n"
    "}\n"
    "@_silgen_name(\"ext_shift\")\n"
    "public func shift(_ v: inout any Meter, _ n: Int, _ y: Double) -> (Int, Int, Int, Int, Int) {\n"
    "    v.shift(n, y)\n"
    "}\n";

static const char driver[] =
    "import Contracts\n"
    "import Lab\n"
    "\n"
    "final class Counter { var live = 0 }\n"
    "final class Token: Meter {\n"
    "    let counter: Counter\n"
    "    let n: Int\n"
    "    init(_ counter: Counter, _ n: Int) {\n"
    "        self.counter = counter\n"
    "        self.n = n\n"
    "        counter.live += 1\n"
    "    }\n"
    "    deinit { counter.live -= 1 }\n"
    "    func read(_ x: Int) -> Int { n + x }\n"
    "}\n"
    "struct Inline: Meter {\n"
    "    let token: Token\n"
    "    var x, y: Int\n"
    "    mutating func shift(_ n: Int, _ y: Double) -> (Int, Int, Int, Int, Int) {\n"
    "        x += Int(y) + n\n"
    "        return large(n)\n"
    "    }\n"
    "    func read(_ n: Int) -> Int { token.n + x + y - n }\n"
    "}\n"
    "struct Big: Meter {\n"
    "    let token: Token\n"
    "    let text: String\n"
    "    var extra: Int\n"
    "    mutating func shift(_ n: Int, _ y: Double) -> (Int, Int, Int, Int, Int) {\n"
    "        extra += Int(y) + n\n"
    "        return large(n)\n"
    "    }\n"
    "    func read(_ n: Int) -> Int { token.n + text.count + extra + n * 2 }\n"
    "}\n"
    "struct Weak: Meter {\n"
    "    weak var token: Token?\n"
    "    func read(_ n: Int) -> Int { (token?.n ?? -1) - n }\n"
    "}\n"
    "struct Aligned: Meter {\n"
    "    let vector: SIMD2<Double>\n"
    "    func read(_ n: Int) -> Int { Int(vector[1]) + n }\n"
    "}\n"
    "extension Box: @retroactive Meter where A: Meter {\n"
    "    public func read(_ n: Int) -> Int { value.read(n) - 1 }\n"
    "}\n"
    "extension Pair: @retroactive Meter where A: Meter {\n"
    "    public func read(_ n: Int) -> Int { first.read(n) + 1 }\n"
    "}\n"
    "struct Probe: Equatable {\n"
    "    let n: Int\n"
    "    let counted: Counter\n"
    "    static func ==(l: Self, r: Self) -> Bool {\n"
    "        l.counted.live += 1\n"
    "        return l.n == r.n\n"
    "    }\n"
    "}\n"
    "\n"
    "func metadata<T>(_ type: T.Type) -> UnsafeRawPointer {\n"
    "    unsafeBitCast(type, to: UnsafeRawPointer.self)\n"
    "}\n"
    "func layout<T>(_ type: T.Type, _ args: [UnsafeRawPointer], _ offsets: [UInt32],\n"
    "               _ size: Int, _ alignment: Int, _ stride: Int) {\n"
    "    precondition(MemoryLayout<T>.size == size)\n"
    "    precondition(MemoryLayout<T>.alignment == alignment)\n"
    "    precondition(MemoryLayout<T>.stride == stride)\n"
    "    let p = metadata(type)\n"
    "    let vwt = p.load(fromByteOffset: -8, as: UnsafeRawPointer.self)\n"
    "    precondition(vwt.load(fromByteOffset: 64, as: Int.self) == size)\n"
    "    precondition(vwt.load(fromByteOffset: 72, as: Int.self) == stride)\n"
    "    precondition(vwt.load(fromByteOffset: 80, as: UInt8.self) == alignment - 1)\n"
    "    for (i, arg) in args.enumerated() {\n"
    "        precondition(p.load(fromByteOffset: 16 + i * 8, as: UnsafeRawPointer.self) == arg)\n"
    "    }\n"
    "    for (i, off) in offsets.enumerated() {\n"
    "        precondition(p.load(fromByteOffset: 16 + args.count * 8 + i * 4, as: UInt32.self) == off)\n"
    "    }\n"
    "}\n"
    "@inline(never) func checkTag<T>(_ value: T, _ size: Int) {\n"
    "    precondition(MemoryLayout<T?>.size == size)\n"
    "    var optional: T? = value\n"
    "    precondition(optional != nil)\n"
    "    optional = nil\n"
    "    precondition(optional == nil)\n"
    "    let nested: T?? = optional\n"
    "    precondition(nested != nil && nested! == nil)\n"
    "}\n"
    "// Call witnesses through the address point so optimized code must test every slot.\n"
    "typealias Transfer = @convention(c) (UnsafeMutableRawPointer, UnsafeMutableRawPointer,\n"
    "                                    UnsafeRawPointer) -> UnsafeMutableRawPointer\n"
    "typealias Destroy = @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer) -> Void\n"
    "typealias GetTag = @convention(c) (UnsafeRawPointer, UInt32, UnsafeRawPointer) -> UInt32\n"
    "typealias StoreTag = @convention(c) (UnsafeMutableRawPointer, UInt32, UInt32, UnsafeRawPointer) -> Void\n"
    "func testTransfers<T>(_ first: T, _ second: T, _ id: (T) -> Int) {\n"
    "    let meta = metadata(T.self)\n"
    "    let vwt = meta.load(fromByteOffset: -8, as: UnsafeRawPointer.self)\n"
    "    let p = UnsafeMutablePointer<T>.allocate(capacity: 4)\n"
    "    defer { p.deallocate() }\n"
    "    func move(_ slot: Int, _ dst: Int, _ src: Int) {\n"
    "        let op = vwt.load(fromByteOffset: slot * 8, as: Transfer.self)\n"
    "        let addr = UnsafeMutableRawPointer(p + dst)\n"
    "        precondition(op(addr, UnsafeMutableRawPointer(p + src), meta) == addr)\n"
    "    }\n"
    "    p.initialize(to: first)\n"
    "    (p + 2).initialize(to: second)\n"
    "    move(2, 1, 0)\n"
    "    move(3, 0, 2)\n"
    "    precondition(id(p[1]) == id(first) && id(p[0]) == id(second))\n"
    "    move(4, 3, 2)\n"
    "    move(5, 0, 1)\n"
    "    precondition(id(p[0]) == id(first) && id(p[3]) == id(second))\n"
    "    let destroyValue = vwt.load(fromByteOffset: 8, as: Destroy.self)\n"
    "    destroyValue(p, meta)\n"
    "    destroyValue(p + 3, meta)\n"
    "}\n"
    "func testTags<T>(_ type: T.Type) {\n"
    "    let meta = metadata(type)\n"
    "    let vwt = meta.load(fromByteOffset: -8, as: UnsafeRawPointer.self)\n"
    "    let get = vwt.load(fromByteOffset: 48, as: GetTag.self)\n"
    "    let store = vwt.load(fromByteOffset: 56, as: StoreTag.self)\n"
    "    let raw = UnsafeMutableRawPointer.allocate(byteCount: MemoryLayout<T>.size + 8,\n"
    "                                               alignment: MemoryLayout<T>.alignment)\n"
    "    defer { raw.deallocate() }\n"
    "    raw.initializeMemory(as: UInt8.self, repeating: 0, count: MemoryLayout<T>.size + 8)\n"
    "    for tag: UInt32 in [1, 2, 254, 255, 600] {\n"
    "        store(raw, tag, 600, meta)\n"
    "        precondition(get(raw, 600, meta) == tag)\n"
    "    }\n"
    "}\n"
    "func testLayout() {\n"
    "    testTags(Pair<Int, Bool>.self)\n"
    "    testTags(Pair<Bool, String>.self)\n"
    "    testTags(Pair<Int, Int>.self)\n"
    "    testTags(Box<Void>.self)\n"
    "    testTags(Wrapped<Int, Bool>.self)\n"
    "    let b = metadata(Bool.self), i = metadata(Int.self), s = metadata(String.self)\n"
    "    layout(Box<Bool>.self, [b], [0], 1, 1, 1)\n"
    "    layout(Pair<Bool, Int>.self, [b, i], [0, 8], 16, 8, 16)\n"
    "    layout(Pair<Int, Bool>.self, [i, b], [0, 8], 9, 8, 16)\n"
    "    layout(Pair<Bool, String>.self, [b, s], [0, 8], 24, 8, 24)\n"
    "    layout(Pair<Int, SIMD2<Double>>.self, [i, metadata(SIMD2<Double>.self)], [0, 16], 32, 16, 32)\n"
    "    layout(Box<Void>.self, [metadata(Void.self)], [0], 0, 1, 1)\n"
    "    let p = Pair(first: 12, second: true)\n"
    "    precondition(String(reflecting: type(of: p)) == \"Lab.Pair<Swift.Int, Swift.Bool>\")\n"
    "    precondition(metadata(type(of: p)) == metadata(Pair<Int, Bool>.self))\n"
    "    let fields = Array(Mirror(reflecting: p).children)\n"
    "    precondition(fields.map { $0.label! } == [\"first\", \"second\"])\n"
    "    precondition(fields[0].value as? Int == 12 && fields[1].value as? Bool == true)\n"
    "    checkTag(p, 9)\n"
    "    checkTag(Pair(first: 1, second: 2), 17)\n"
    "    checkTag(Pair(first: true, second: \"hello\"), 24)\n"
    "    checkTag(Pair(first: \"hello\", second: \"world\"), 32)\n"
    "    checkTag(Box(value: false), 1)\n"
    "    checkTag(Box(value: ()), 1)\n"
    "    let zero = Empty<Int>()\n"
    "    precondition(MemoryLayout.size(ofValue: zero) == 0 && MemoryLayout.stride(ofValue: zero) == 1)\n"
    "    checkTag(zero, 1)\n"
    "    var tag = Tag<String>(number: 5)\n"
    "    tag.number += 2\n"
    "    precondition(tag.number == 7)\n"
    "    var list = List(items: [12, 14])\n"
    "    list.items.append(15)\n"
    "    precondition(list.items == [12, 14, 15])\n"
    "}\n"
    "@inline(never) func testValues(_ counter: Counter, _ text: String) {\n"
    "    var p = Pair(first: Token(counter, 3), second: text)\n"
    "    let saved = p\n"
    "    p.first = Token(counter, 7)\n"
    "    p.second.append(\"!\")\n"
    "    precondition(saved.first.n == 3 && saved.second == text)\n"
    "    precondition(p.first.n == 7 && p.second == text + \"!\")\n"
    "    var outer = Box(value: p)\n"
    "    outer.value.second = text + \"?\"\n"
    "    precondition(outer.value[keyPath: \\.second] == text + \"?\" && outer.value.first === p.first)\n"
    "    var array = Array(repeating: saved, count: 32)\n"
    "    array[9] = p\n"
    "    precondition(array[9].first === p.first && array[8].first === saved.first)\n"
    "    var m = Mixed(enabled: true, rightValue: p.first, leftValue: text, ratio: 3.5,\n"
    "                  text: text, count: 81, otherValue: saved.first)\n"
    "    precondition(m.enabled && m.rightValue === p.first && m.leftValue == text)\n"
    "    precondition(m.ratio == 3.5 && m.count == 81 && m.otherValue.n == 3)\n"
    "    m.enabled = false\n"
    "    m.ratio += 2\n"
    "    m.count = 19\n"
    "    m.text = text + \"*\"\n"
    "    m.rightValue = saved.first\n"
    "    precondition(!m.enabled && m.ratio == 5.5 && m.count == 19 && m.text == text + \"*\")\n"
    "    testTransfers(saved, p) { $0.first.n }\n"
    "    testTransfers(Box(value: Weak(token: p.first)), Box(value: Weak(token: saved.first))) {\n"
    "        $0.value.token!.n\n"
    "    }\n"
    "    let children = Array(Mirror(reflecting: m).children)\n"
    "    precondition(children.count == 7 && children[1].value as? Token === saved.first)\n"
    "    var w = Wrapped(head: p.first, tail: [text], backup: saved.first, more: [text, text])\n"
    "    precondition(w.head === p.first && w.backup === saved.first && w.tail[0] == text)\n"
    "    w.head = nil\n"
    "    w.tail.append(\"ok\")\n"
    "    precondition(w.head == nil && w.more.count == 2 && w.tail[1] == \"ok\")\n"
    "    let wide = Wide(a: p.first, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: text,\n"
    "                    i: false, j: true, k: 10, l: saved.first)\n"
    "    precondition(wide.a.n == 7 && wide.g == 7 && wide.h == text && !wide.i && wide.j)\n"
    "    precondition(wide.k == 10 && wide.l.n == 3)\n"
    "}\n"
    "@inline(never) func checkMeter<T: Meter>(_ input: T, inline: Bool) {\n"
    "    let raw = UnsafeMutablePointer<any Meter>.allocate(capacity: 2)\n"
    "    defer { raw.deallocate() }\n"
    "    raw.initialize(to: erase(input))\n"
    "    (raw + 1).initialize(to: clone(raw.pointee))\n"
    "    let a = UnsafeRawPointer(raw), b = UnsafeRawPointer(raw + 1)\n"
    "    precondition(b - a == 40)\n"
    "    precondition(a.load(fromByteOffset: 24, as: UnsafeRawPointer.self) == metadata(T.self))\n"
    "    precondition(b.load(fromByteOffset: 24, as: UnsafeRawPointer.self) == metadata(T.self))\n"
    "    let table = a.load(fromByteOffset: 32, as: UInt.self)\n"
    "    precondition(table != 0 && b.load(fromByteOffset: 32, as: UInt.self) == table)\n"
    "    let address = project(a)\n"
    "    precondition((address == a) == inline)\n"
    "    precondition(address.assumingMemoryBound(to: T.self).pointee.read(5) == input.read(5))\n"
    "    if inline {\n"
    "        precondition(project(b) == b)\n"
    "    } else {\n"
    "        precondition(project(b) == address)\n"
    "        precondition(a.load(as: UInt.self) == b.load(as: UInt.self))\n"
    "    }\n"
    "    destroy(raw)\n"
    "    let copy = (raw + 1).pointee\n"
    "    precondition(read(copy, 3) == input.read(3) && copy.read(4) == input.read(4))\n"
    "    precondition(mix(copy, 13, 2) == input.mix(13, 2))\n"
    "    precondition(large(copy, 6) == input.large(6))\n"
    "    precondition(scale(copy, 1.5) == input.scale(1.5))\n"
    "    precondition((copy as? T)?.read(11) == input.read(11))\n"
    "    destroy(raw + 1)\n"
    "    let native: any Meter = input\n"
    "    precondition(read(clone(native), 7) == input.read(7))\n"
    "}\n"
    "\n"
    "@inline(never) func testMeters(_ counter: Counter, _ text: String) {\n"
    "    let token = Token(counter, 19)\n"
    "    let small = Inline(token: token, x: 3, y: 2)\n"
    "    let big = Big(token: token, text: text, extra: 13)\n"
    "    precondition(MemoryLayout<Inline>.size == 24 && MemoryLayout<Big>.size == 32)\n"
    "    precondition(MemoryLayout<Weak>.size < 24)\n"
    "    for original in [erase(small), erase(big)] {\n"
    "        var changed = clone(original)\n"
    "        let before = original.read(0)\n"
    "        let result = shift(&changed, 19, 6.5)\n"
    "        precondition(original.read(0) == before && changed.read(0) == before + 25)\n"
    "        precondition(result == changed.large(19))\n"
    "        _ = shift(&changed, 2, 3.5)\n"
    "        precondition(changed.read(0) == before + 30 && original.read(0) == before)\n"
    "    }\n"
    "    checkMeter(token, inline: true)\n"
    "    checkMeter(small, inline: true)\n"
    "    checkMeter(big, inline: false)\n"
    "    checkMeter(Weak(token: token), inline: false)\n"
    "    checkMeter(Aligned(vector: SIMD2(1, 42)), inline: false)\n"
    "    checkMeter(Box(value: small), inline: true)\n"
    "    checkMeter(Box(value: Weak(token: token)), inline: false)\n"
    "    checkMeter(Pair(first: token, second: text), inline: true)\n"
    "    checkMeter(Pair(first: big, second: text), inline: false)\n"
    "    precondition(readSecond(small, big, 4) == big.read(4))\n"
    "    precondition(spilled(big, small, 17, 90, 2) == small.mix(2, 17))\n"
    "    precondition(spilled(small, big, 3, 99, 15) == big.mix(15, 3))\n"
    "    let boxed = Pair(first: big, second: text)\n"
    "    precondition(second(10, boxed).first.token === token)\n"
    "    precondition(ninth(small, big, 1, 2, 3, 4, 5, 6, boxed).second == text)\n"
    "    let mapped = transform(boxed) { $0.second + String(token.n) }\n"
    "    precondition(mapped == text + \"19\")\n"
    "    let counted = Counter()\n"
    "    let p = Probe(n: 7, counted: counted)\n"
    "    precondition(!equalBoth(1, p, 2, p) && counted.live == 0)\n"
    "    precondition(equalBoth(text, p, text, p) && counted.live == 1)\n"
    "    precondition(!equalBoth(true, p, true, Probe(n: 8, counted: counted)) && counted.live == 2)\n"
    "}\n"
    "@main struct Run {\n"
    "    static func main() {\n"
    "        precondition(MemoryLayout<any Meter>.size == 40)\n"
    "        testLayout()\n"
    "        testMany()\n"
    "        let counter = Counter()\n"
    "        for i in 0..<50 {\n"
    "            let text = String(repeating: String(i), count: 55)\n"
    "            testValues(counter, text)\n"
    "            precondition(counter.live == 0)\n"
    "            testMeters(counter, text)\n"
    "            precondition(counter.live == 0)\n"
    "        }\n"
    "        print(\"generic ABI checks passed\")\n"
    "    }\n"
    "}\n";

static void run(const char *cmd) {
    if (system(cmd) != 0) {
        fprintf(stderr, "command failed: %s\n", cmd);
        exit(1);
    }
}

static void write_driver(void) {
    FILE *f = fopen("Driver.swift", "w");
    CHECK(f && fputs(driver, f) >= 0);
    fputs("func testMany() {\n    let value = Many<Int, Bool>(\n", f);
    for (unsigned i = 0; i < CG_MAX_FIELDS; ++i) {
        fprintf(f, "        field%u: ", i);
        if (i % 2) fputs("true", f);
        else fprintf(f, "%u", i);
        fputs(i + 1 == CG_MAX_FIELDS ? ")\n" : ",\n", f);
    }
    fprintf(f, "    precondition(value.field%u == %u && value.field%u)\n}\n",
            CG_MAX_FIELDS - 2, CG_MAX_FIELDS - 2, CG_MAX_FIELDS - 1);
    CHECK(!ferror(f) && fclose(f) == 0);
}

int main(int argc, char **argv) {
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    CHECK(argc == 1 || emit_only);
    char scratch[] = "ext-generics.XXXXXX";
    if (!emit_only) CHECK(mkdtemp(scratch) && chdir(scratch) == 0);
    CgModule *mod = calloc(1, sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Lab");
    check_arguments(mod);
    FILE *f = fopen("Lab.swift", "w");
    CHECK(f && fputs("import Contracts\n", f) >= 0);
    records(mod, f);
    functions(mod);
    CHECK(fputs(reference, f) >= 0 && fclose(f) == 0);
    CHECK(cg_mod_write_obj(mod, "Generated.o", CG_PLAT_MACOS));
    cg_mod_free(mod);
    free(mod);
    write_source("Contracts.swift", contracts);
    write_driver();
    if (emit_only) return 0;

    run("timeout 5 swiftc -parse-as-library -enable-library-evolution -emit-module "
        "-emit-object -module-name Contracts Contracts.swift -o Contracts.o");
    run("timeout 5 swiftc -parse-as-library -enable-library-evolution -I . -emit-module "
        "-emit-object -module-name Lab Lab.swift -o Reference.o");
    run("timeout 5 swiftc -parse-as-library -I . -emit-object Driver.swift -o Driver.o");
    run("timeout 5 swiftc Contracts.o Driver.o Reference.o -o reference");
    run("timeout 5 ./reference");
    run("timeout 5 swiftc Contracts.o Driver.o Generated.o -o generated");
    run("timeout 5 ./generated");
    const char *const outputs[] = {
        "Lab.swift", "Contracts.swift", "Driver.swift", "Lab.swiftmodule",
        "Lab.swiftdoc", "Lab.swiftsourceinfo", "Lab.abi.json", "Contracts.swiftmodule",
        "Contracts.swiftdoc", "Contracts.swiftsourceinfo", "Contracts.abi.json",
        "Contracts.o", "Reference.o", "Generated.o", "Driver.o", "reference", "generated"
    };
    for (unsigned i = 0; i < COUNT(outputs); ++i) remove(outputs[i]);
    CHECK(chdir("..") == 0 && rmdir(scratch) == 0);
    return 0;
}
