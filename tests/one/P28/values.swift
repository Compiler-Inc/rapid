// The stock side of the test: makes values, hands them to the functions of main.c and looks at what comes back.
import Foundation

protocol P { func number() -> Int }
protocol Q: AnyObject { func number() -> Int }
class C: P, Q, Equatable {
    var a: Int, b: Int
    init(_ a: Int) { self.a = a; b = a + 1; live += 1 }
    deinit { live -= 1 }
    func number() -> Int { a }
    static func == (x: C, y: C) -> Bool { x === y }
}
final class D: C {}
final class N: NSObject { var n = 7; deinit { live -= 1 }; init(_ n: Int) { self.n = n; live += 1 }; override init() { live += 1 } }
final class Tail {}
actor Actor {}
struct S1: Equatable { var a: UInt8, b: Int32, c: Int }
struct S2: Equatable { var c: C, n: Int16 }
struct S3: Equatable { var s: String, t: S2, b: UInt8 }
struct Big: Equatable, P { var c: C, x = 5, y = 6, d: C; func number() -> Int { x } }
struct E1: Error, Equatable { var a = 11, b = 12 }
struct HasWeak: P { weak var c: C?; var n = 3; func number() -> Int { n } }
struct WeakC { weak var c: C? }
struct WeakN { weak var c: NSObject? }
struct WeakQ { weak var c: (any Q)? }
struct UnownedC { unowned var c: C }
struct UnownedN { unowned var c: NSObject }
struct UnmanagedC { unowned(unsafe) var c: C }
enum Plain: Equatable { case a, b, c, d, e }
enum Byte3: Equatable { case a(UInt8), b, c }
enum Spare: Equatable { case a(C), b(D), c, d }
enum Tagged: Equatable { case a(String), b(UInt8), c, d(S2), e }
enum Nested: Equatable { case a(C?), b(C), c }
enum Deep: Equatable { case a(Spare), b(C), c }
enum Unit { case n, a(C), u(()) }
indirect enum Tree { case node(Int, C), leaf }
enum Generic<T> { case none, a(T), b(String), last }
typealias Vector = SIMD2<Int>
typealias Block = @convention(block) (Int) -> Int
extension Int: P { func number() -> Int { self } }
extension S2: P { func number() -> Int { Int(n) } }
extension Vector: P { func number() -> Int { x } }
extension String: P { func number() -> Int { count } }

func set(_ name: String, _ type: Any.Type) { find("slot " + name).storeBytes(of: unsafeBitCast(type, to: Int.self), as: Int.self) }

// ---- Parts ----

func parts<T: Equatable>(_ name: String, _ make: @escaping () -> T, _ offsets: [Int]) { parts(name, make, offsets, same: ==) }
func parts<T>(_ name: String, _ make: @escaping () -> T, _ offsets: [Int], same: @escaping (T, T) -> Bool) {
    balanced("parts of " + name) {
        let a = room(T.self), b = room(T.self)
        a.initialize(to: make())
        for how in ["rebuild ", "extract "] {
            _ = call(how + name, b, a)
            check(same(b.pointee, a.pointee), how + name)
            b.deinitialize(count: 1)
        }
        for (i, offset) in offsets.enumerated() {
            check(call("address\(i) " + name, b, a) == Int(bitPattern: a) + offset, "address\(i) \(name)")
        }
        a.deinitialize(count: 1)
    }
}

// ---- Existentials ----

func intoP<V: P>(_ name: String, _ make: @escaping () -> V) {
    balanced("intoP " + name) {
        let v = room(V.self), p = room((any P).self), out = room(V.self), any = room(Any.self)
        v.initialize(to: make())
        _ = call("intoP " + name, p, v)
        check(p.pointee.number() == v.pointee.number() && p.pointee is V, "intoP \(name)")
        let address = call("open P", out, p)
        check(out.pointee.number() == v.pointee.number(), "open P with \(name)")
        let inside = address >= Int(bitPattern: p) && address < Int(bitPattern: p) + 40
        check(inside == (MemoryLayout<V>.size <= 24 && MemoryLayout<V>.alignment <= 8 && name != "HasWeak"), "buffer of \(name)")
        out.deinitialize(count: 1)
        let twin = room((any P).self)
        twin.initialize(to: p.pointee)
        let mine = call("openMutable P", out, p), other = call("open P", out, twin)
        out.deinitialize(count: 1)
        check(mine != other, "a shared box was not copied: \(name)")
        check(call("openMutable P", out, p) == mine, "a box of its own was copied: \(name)")
        check(p.pointee.number() == twin.pointee.number(), "value after openMutable: \(name)")
        twin.deinitialize(count: 1)
        p.deinitialize(count: 1)
        v.deinitialize(count: 1)
        _ = call("room " + name, any, any)
    }
}

func table<T>(_ exist: T, word: Int) -> Int { withUnsafeBytes(of: exist) { $0.load(fromByteOffset: word * 8, as: Int.self) } }

func existentials() {
    let c = C(1)
    let tables = find("slot Int") + 100 * 8               // slot 0 is Int
    tables.storeBytes(of: 0, as: Int.self)
    func into<V: P>(_ name: String, _ make: @escaping () -> V) {
        tables.storeBytes(of: table(make() as any P, word: 4), as: Int.self)
        intoP(name, make)
    }
    into("Int") { 42 }
    into("Big") { Big(c: C(1), d: C(2)) }
    into("S2") { S2(c: C(3), n: 9) }
    into("Vector") { Vector(4, 5) }
    into("HasWeak") { HasWeak() }
    set("T", String.self)
    into("T") { "a text that is too long for the small form" }
    (tables + 8).storeBytes(of: table(c as any Q, word: 1), as: Int.self)
    let e = room((any Error).self), q = room((any Q).self), r = room(C.self)
    r.initialize(to: c)
    balanced("intoQ") {
        _ = call("intoQ C", q, r)
        check(q.pointee === c && q.pointee.number() == 1, "intoQ C")
        check(call("open Q", r, q) == unsafeBitCast(C.self as Any.Type, to: Int.self), "open Q")
        q.deinitialize(count: 1)
    }
    // Stock code clears bits 60 and 61 of the table: and i64 %2, -3458764513820540929
    let words = UnsafeMutableRawPointer(room((Int, Int).self)), plain = UnsafeMutableRawPointer(room((Int, Int).self))
    for table in [0x0000_0001_2345_6780, 0x3000_0001_2345_6780, 0x1000_0001_2345_6780, -1] {
        words.storeBytes(of: 0x1234_5678_9ABC, as: Int.self)
        words.storeBytes(of: table, toByteOffset: 8, as: Int.self)
        _ = call("plainActor Q?", plain, words)
        check(plain.load(as: Int.self) == 0x1234_5678_9ABC, "actor in plainActor")
        check(plain.load(fromByteOffset: 8, as: Int.self) == table & -3458764513820540929, "table in plainActor")
    }
    let e1 = room(E1.self), out = room(E1.self)
    e1.initialize(to: E1(a: 3, b: 4))
    // The table of an error is behind its metadata; the runtime reads it out.
    typealias Value = @convention(c) (Int, UnsafeMutableRawPointer, UnsafeMutableRawPointer) -> Void
    let found = room((Int, Int, Int).self), scratch = room(Int.self)
    let boxed: any Error = E1()
    unsafeBitCast(find("swift_getErrorValue"), to: Value.self)(unsafeBitCast(boxed, to: Int.self), scratch, found)
    (tables + 16).storeBytes(of: found.pointee.2, as: Int.self)
    _ = call("intoError E1", e, e1)
    check(e.pointee as? E1 == E1(a: 3, b: 4), "intoError E1")
    _ = call("open Error", out, e)
    check(out.pointee == E1(a: 3, b: 4), "open Error")
    _ = call("room E1", out, out)
    e.pointee = NSError(domain: "d", code: 5)
    let n = room(NSError.self)
    _ = call("open Error", n, e)
    check(n.pointee.code == 5, "open an NSError")
    n.deinitialize(count: 1)

    func meta<V, M>(_ name: String, _ value: V, _ want: M) {
        let v = room(V.self), m = room(M.self), w = room(M.self)
        v.initialize(to: value)
        w.initialize(to: want)
        _ = call("typeOf " + name, m, v)
        check(memcmp(m, w, MemoryLayout<M>.size) == 0, "typeOf \(name)")
        v.deinitialize(count: 1)
    }
    let d = D(5), number = NSNumber(value: 3)
    let p: any P = d, bigP: any P = Big(c: c, d: c), anyC: Any = d, anyBig: Any = Big(c: c, d: c), dq: any Q = d
    meta("P", p, type(of: p)); meta("P", bigP, type(of: bigP))
    meta("Any", anyC, type(of: anyC)); meta("Any", anyBig, type(of: anyBig)); meta("Any", 3 as Any, type(of: 3 as Any))
    meta("Q", dq, type(of: dq)); meta("Error", boxed, type(of: boxed)); meta("Error", e.pointee, type(of: e.pointee))
    meta("C", d as C, type(of: d as C)); meta("NSObject", number as NSObject, type(of: number as NSObject))
    meta("T", "text", String.self)
    r.pointee = d
    let cls = room(AnyClass.self)
    _ = call("objcTypeOf C", cls, r)
    check(cls.pointee == object_getClass(d), "objcTypeOf C")
    let type = room((C.Type).self), exist = room((any P.Type).self)
    type.initialize(to: D.self)
    tables.storeBytes(of: table(c as any P, word: 4), as: Int.self)
    check(call("intoMeta P", exist, type) == unsafeBitCast(D.self as Any.Type, to: Int.self), "open P.Type")
    check(exist.pointee == D.self, "intoMeta P")
    let back = room((C.Type).self)
    check(call("toObjC C.Type", back, type) == unsafeBitCast(D.self as AnyClass, to: Int.self) && back.pointee == D.self, "toObjC")
    e.deinitialize(count: 1)
    r.deinitialize(count: 1)
}

// ---- Casts ----

func casts<A, B>(_ name: String, good: [A], bad: [A], same: @escaping (B, A) -> Bool) {
    balanced("casts " + name) {
        let a = room(A.self), b = room(B.self)
        for x in good {
            a.initialize(to: x)
            _ = call("castMust " + name, b, a)
            check(same(b.move(), x), "castMust \(name)")
            for how in ["castAlways ", "castOnSuccess ", "castCopy "] {
                a.initialize(to: x)
                check(call(how + name, b, a) == 1 && same(b.move(), x), how + name)
                if how == "castCopy " { a.deinitialize(count: 1) }
            }
        }
        for x in bad {
            for how in ["castAlways ", "castOnSuccess ", "castCopy "] {
                a.initialize(to: x)
                check(call(how + name, b, a) == 0, how + name + ", wrong type")
                if how != "castAlways " { a.deinitialize(count: 1) }
            }
        }
    }
}
func refCasts<A, B>(_ name: String, good: [A], bad: [A], same: @escaping (B, A) -> Bool) {
    balanced("reference casts " + name) {
        let a = room(A.self), b = room(B.self)
        for (x, works) in good.map({ ($0, true) }) + bad.map({ ($0, false) }) {
            a.initialize(to: x)
            check(call("castRef " + name, b, a) == (works ? 1 : 0), "castRef \(name)")
            if works {
                check(same(b.move(), x), "value of castRef \(name)")
                _ = call("mustRef " + name, b, a)
                check(same(b.move(), x), "mustRef \(name)")
            }
            a.deinitialize(count: 1)
        }
    }
}

// ---- weak and unowned ----

func storage<S, V>(_ name: String, _ x: V, _ y: V, wrap: @escaping (V) -> S, read: @escaping (S) -> V, same: @escaping (V, V) -> Bool) {
    values(name, { [wrap(x), wrap(y)] }, registers: false) { same(read($0), read($1)) }
    let s = room(S.self), v = room(V.self)
    s.initialize(to: wrap(x))
    _ = call("loadRef " + name, v, s)
    check(same(v.pointee, x), "loadRef \(name)")
    v.pointee = y
    _ = call("assignRef " + name, s, v)
    check(same(read(s.pointee), y), "assignRef \(name)")
    v.deinitialize(count: 1)
    _ = call("takeRef " + name, v, s)
    check(same(v.pointee, y), "takeRef \(name)")
    _ = call("storeRef " + name, s, v)
    check(same(read(s.pointee), y), "storeRef \(name)")
    s.deinitialize(count: 1)
    v.deinitialize(count: 1)
}

func classes() {
    let from = room(Int.self), c = room(C.self), n = room(N.self), tail = room(Tail.self)
    from.pointee = 77
    live += 1
    _ = call("alloc C", c, from)
    check(c.pointee.a == 77 && c.pointee.b == 77, "alloc C")
    c.deinitialize(count: 1)
    let type = room((C.Type).self)
    type.initialize(to: C.self)
    _ = call("allocAndFree C", type, type)
    live += 1
    _ = call("alloc N", n, from)
    check(object_getClass(n.pointee) == N.self, "alloc N")
    n.deinitialize(count: 1)
    set("T", S1.self)
    for (name, start) in [("UInt8", 16), ("Int32", 16), ("S1", 16), ("Vector", 16), ("T", 16)] {
        from.pointee = 100
        let first = call("allocTail " + name, tail, from)
        let object = Int(bitPattern: Unmanaged.passUnretained(tail.pointee).toOpaque())
        check(first == object + start, "allocTail \(name)")
        let element = ["UInt8": 1, "Int32": 4][name] ?? 16
        check(malloc_size(UnsafeRawPointer(bitPattern: object)!) >= start + 100 * element, "size of allocTail \(name)")
        memset(UnsafeMutableRawPointer(bitPattern: first)!, 0x11, 100 * element)
        tail.deinitialize(count: 1)
    }
    from.pointee = 0
    c.initialize(to: C(5))
    let raw = UnsafeMutableRawPointer(c)
    for (kind, alone, shared) in [("C", 1, 0), ("C?", 1, 0), ("AnyObject", 1, 0), ("NativeObject", 1, 0), ("BridgeObject", 1, 0)] {
        check(call("unique " + kind, raw, raw) == alone, "unique \(kind)")
        let other = c.pointee
        check(call("unique " + kind, raw, raw) == shared, "shared \(kind)")
        withExtendedLifetime(other) {}
    }
    c.deinitialize(count: 1)
    let ns = room(NSObject.self)
    ns.initialize(to: NSNumber(value: 1.25))
    check(call("unique NSObject", ns, ns) == 0, "unique NSObject")
    ns.deinitialize(count: 1)
    let swiftType = room((C.Type).self), objcType = room(AnyClass.self)
    check(call("metatype C", swiftType, objcType) == unsafeBitCast(C.self as AnyClass, to: Int.self), "objc_class C")
    check(swiftType.pointee == C.self && objcType.pointee == C.self, "metatype C")
    _ = call("allocAndFree Actor", raw, raw)
    let t = room(Tree.self)
    t.initialize(to: .node(123, C(4)))
    check(UnsafePointer<Int>(bitPattern: call("project Tree", t, t))!.pointee == 123, "project Tree")
    t.deinitialize(count: 1)
    let b = room(Block?.self), b2 = room(Block?.self), k = C(1)
    b.initialize(to: { $0 + k.a })
    _ = call("same Block?", b2, b)
    check(b2.pointee!(4) == 5, "copy of an optional block")
    b.deinitialize(count: 1)
    b2.deinitialize(count: 1)
}

func sizes() {
    func size<T>(_ name: String, _ type: T.Type, _ want: Int) { check(MemoryLayout<T>.size == want, "size of \(name) is \(MemoryLayout<T>.size)") }
    size("S2", S2.self, 10); size("S3", S3.self, 27); size("Big", Big.self, 32); size("Pair", (UInt8, String).self, 24)
    size("Byte3", Byte3.self, 2); size("Spare", Spare.self, 8); size("Tagged", Tagged.self, 17); size("Nested", Nested.self, 9); size("Deep", Deep.self, 8); size("Spare?", Spare?.self, 8)
    size("Tree", Tree.self, 8); size("HasWeak", HasWeak.self, 16)
}

func generic<T: Equatable>(_ type: T.Type, _ x: T, _ y: T) {
    set("T", T.self); set("T?", T?.self); set("Generic", Generic<T>.self)
    values("T", { [x, y] }, registers: false, same: ==)
    values("T?", { [x, nil, y] }, registers: false, same: ==)
    func same(_ a: Generic<T>, _ b: Generic<T>) -> Bool {
        switch (a, b) {
        case (.none, .none), (.last, .last): true
        case (.a(let p), .a(let q)): p == q
        case (.b(let p), .b(let q)): p == q
        default: false
        }
    }
    values("Generic", { [.none, .a(x), .b("some longer text, on the heap"), .last, .a(y)] }, registers: false, same: same)
    cases("T?", { [Case(Optional(x), x, ==), Case(T?.none)] as [Case<T?>] }, tags: [0, 1], fixed: false, exact: false) { $0 == $1 }
    cases("Generic", { [Case(Generic<T>.none), Case(Generic<T>.a(x), x, ==), Case(Generic<T>.b("text"), "text", ==), Case(Generic<T>.last)] as [Case<Generic<T>>] }, tags: [2, 0, 1, 3], fixed: false,
          exact: false, same: same)
}

func everything() {
    let text = "a text that is longer than fifteen bytes", c = C(1), d = D(2), k = N(3), o = N(4)
    values("Int", { [1, -5] }, same: ==)
    values("UInt8", { [1, 255] as [UInt8] }, same: ==)
    values("S1", { [S1(a: 1, b: -2, c: 3), S1(a: 200, b: 5, c: -6)] }, same: ==)
    values("S2", { [S2(c: C(1), n: 2), S2(c: C(3), n: -4)] }, same: ==)
    values("S3", { [S3(s: text + "!", t: S2(c: C(1), n: 2), b: 3), S3(s: "small", t: S2(c: c, n: 5), b: 250)] }, same: ==)
    values("String", { ["", "small", text + "?", NSString(string: text + "é") as String] }, same: ==)
    values("Pair", { [(UInt8(3), text + "1"), (UInt8(4), "x")] }) { $0.0 == $1.0 && $0.1 == $1.1 }
    values("Big", { [Big(c: C(1), d: C(2)), Big(c: c, d: d)] }, same: ==)
    let captured = C(10)
    values("Fn", { [{ $0 + captured.a }, { $0 * 2 }] as [(Int) -> Int] }) { $0(3) == $1(3) }
    values("Block", { [{ $0 + captured.a }, { $0 * 2 }] as [Block] }) { $0(3) == $1(3) }
    values("Block?", { [{ $0 + captured.a }, nil, { $0 * 2 }] as [Block?] }) { $0?(3) == $1?(3) }
    values("C", { [C(1), d, c] }, same: ==)
    values("NSObject", { [N(1), NSNumber(value: 5), k] as [NSObject] }, same: ===)
    values("Q", { [C(1), d] as [any Q] }) { $0 === $1 && $0.number() == $1.number() }
    values("Q?", { [C(1), nil, d] as [(any Q)?] }) { $0 === $1 && $0?.number() == $1?.number() }
    values("Error", { [E1(), E1(a: 1, b: 2), NSError(domain: "d", code: 3)] as [any Error] }) { ($0 as? E1) == ($1 as? E1) && ($0 as NSError) == ($1 as NSError) }
    values("AnyObject", { [C(1), N(1), NSNumber(value: 1.5)] as [AnyObject] }, same: ===)
    values("Plain", { [.a, .c, .e] as [Plain] }, same: ==)
    values("C?", { [C(1), nil, c] }, same: ==)
    values("NSObject?", { [N(1), nil, k] as [NSObject?] }, same: ===)
    values("String?", { [text + "!", nil, "", "small"] }, same: ==)
    values("Byte3", { [.a(0), .a(1), .b, .c] as [Byte3] }, same: ==)
    values("Spare", { [.a(C(1)), .b(D(2)), .c, .d] as [Spare] }, same: ==)
    values("Tagged", { [.a(text + "!"), .b(7), .c, .d(S2(c: C(1), n: 3)), .e] as [Tagged] }, same: ==)
    values("Nested", { [.a(C(1)), .a(nil), .b(C(2)), .c] as [Nested] }, same: ==)
    values("Deep", { [.a(.a(C(1))), .a(.b(D(3))), .a(.c), .a(.d), .b(C(2)), .c] as [Deep] }, same: ==)
    func sameUnit(_ x: Unit, _ y: Unit) -> Bool {
        switch (x, y) { case (.n, .n), (.u, .u): true; case (.a(let p), .a(let q)): p === q; default: false }
    }
    values("Unit", { [.n, .a(C(1)), .u(())] as [Unit] }, same: sameUnit)
    cases("Unit", { let x = C(1); return [Case(Unit.n), Case(Unit.a(x), x, ===), Case(Unit.u(()), (), { _, _ in true })] as [Case<Unit>] },
          tags: [1, 0, 2], same: sameUnit)
    values("Spare?", { [.a(C(1)), .b(D(3)), .c, .d, nil] as [Spare?] }, same: ==)
    values("Tree", { [.node(1, C(1)), .leaf, .node(2, c)] as [Tree] }) {
        switch ($0, $1) { case (.leaf, .leaf): true; case (.node(let a, let x), .node(let b, let y)): a == b && x === y; default: false }
    }
    values("HasWeak", { [HasWeak(c: c, n: 1), HasWeak(c: nil, n: 2)] }, registers: false) { $0.c === $1.c && $0.n == $1.n }
    let many: [any P] = [5, Big(c: C(1), d: c), text, C(9), S2(c: C(1), n: 4), HasWeak(c: c), Vector(1, 2)]
    values("P", { many }, registers: false) { $0.number() == $1.number() && type(of: $0) == type(of: $1) }
    values("Any", { many as [Any] }, registers: false) { ($0 as! any P).number() == ($1 as! any P).number() }

    parts("S1", { S1(a: 1, b: 2, c: 3) }, [0, 4, 8])
    parts("S2", { S2(c: C(1), n: 2) }, [0, 8])
    parts("S3", { S3(s: text + "!", t: S2(c: C(1), n: 2), b: 3) }, [0, 16, 26])
    parts("String", { text + "!" }, [0, 8])
    parts("Pair", { (UInt8(3), text + "1") }, [0, 8]) { $0.0 == $1.0 && $0.1 == $1.1 }
    parts("Big", { Big(c: C(1), d: C(2)) }, [0, 8, 16, 24])
    set("DynamicPair", (UInt8, Int32, String).self)
    let pair = room((UInt8, Int32, String).self)
    for (i, offset) in [0, 4, 8].enumerated() {
        check(call("address\(i) DynamicPair", pair, pair) == Int(bitPattern: pair) + offset, "address\(i) DynamicPair")
    }

    cases("Plain", { [Plain.a, .b, .c, .d, .e].map { Case($0) } }, tags: [0, 1, 2, 3, 4], same: ==)
    cases("C?", { let x = C(1); return [Case(Optional(x), x, ===), Case(C?.none)] as [Case<C?>] }, tags: [0, 1], same: ==)
    cases("String?", { [Case(Optional(text), text, ==), Case(String?.none)] as [Case<String?>] }, tags: [0, 1], same: ==)
    cases("Byte3", { [Case(Byte3.a(1), UInt8(1), ==), Case(Byte3.b), Case(Byte3.c)] as [Case<Byte3>] }, tags: [0, 1, 2], same: ==)
    cases("Spare", { let x = C(1), y = D(2); return [Case(Spare.a(x), x, ===), Case(Spare.b(y), y, ===), Case(Spare.c), Case(Spare.d)] as [Case<Spare>] }, tags: [0, 1, 2, 3], same: ==)
    cases("Tagged", {
        let s = S2(c: C(1), n: 5)
        return [Case(Tagged.a(text), text, ==), Case(Tagged.b(9), UInt8(9), ==), Case(Tagged.c), Case(Tagged.d(s), s, ==), Case(Tagged.e)] as [Case<Tagged>]
    },
          tags: [0, 1, 3, 2, 4], exact: false, same: ==)
    cases("Nested", {
        let x = C(1)
        return [Case(Nested.a(x), Optional(x), ===), Case(Nested.b(x), x, ===), Case(Nested.c)] as [Case<Nested>]
    }, tags: [0, 1, 2], same: ==)
    for inner in [Spare.a(c), .b(d), .c, .d] {
        cases("Deep", { let x = C(1); return [Case(Deep.a(inner), inner, ==), Case(Deep.b(x), x, ===), Case(Deep.c)] as [Case<Deep>] },
              tags: [0, 1, 2], same: ==)
        cases("Spare?", { [Case(Optional(inner), inner, ==), Case(Spare?.none)] as [Case<Spare?>] }, tags: [0, 1], same: ==)
    }
    generic(Int.self, 5, 6)
    generic(String.self, text, "b")
    generic(UInt8.self, 1, 0)
    generic(S2.self, S2(c: c, n: 1), S2(c: C(8), n: 2))
    generic(Bool.self, true, false)
    existentials()

    casts("Any to Int", good: [5, -1], bad: ["x", C(1)]) { (b: Int, a: Any) in b == a as! Int }
    casts("Any to C", good: [C(1), d], bad: ["x", N(1)]) { (b: C, a: Any) in b === a as! C }
    casts("Any to P", good: [C(1), 5, Big(c: c, d: d)], bad: [N(1), 1.5]) { (b: any P, a: Any) in b.number() == (a as! any P).number() }
    casts("Any to String", good: [text, "x", NSString("abc")], bad: [5]) { (b: String, a: Any) in b == a as! String }
    casts("Any to Big", good: [Big(c: C(1), d: d)], bad: [5, S2(c: C(1), n: 1)]) { (b: Big, a: Any) in b == a as! Big }
    casts("Int to Any", good: [5], bad: []) { (b: Any, a: Int) in b as! Int == a }
    refCasts("C to D", good: [d, D(3)], bad: [C(1)]) { (b: D, a: C) in b === a }
    refCasts("AnyObject to C", good: [d, C(3)], bad: [N(1)]) { (b: C, a: AnyObject) in b === a }
    refCasts("AnyObject to Q", good: [d, C(3)], bad: [N(1)]) { (b: any Q, a: AnyObject) in b === a && b.number() == (a as! C).a }
    refCasts("AnyObject to String", good: [NSString("abc")], bad: [N(1), c]) { (b: String, a: AnyObject) in b == "abc" }
    refCasts("Any.Type to P.Type", good: [C.self, Int.self], bad: [N.self]) { (b: any P.Type, a: Any.Type) in b == a }
    refCasts("Error to E1", good: [E1(a: 5, b: 6)], bad: [NSError(domain: "d", code: 1)]) { (b: E1, a: any Error) in b == a as! E1 }

    storage("weak C", c as C?, nil, wrap: { WeakC(c: $0) }, read: { $0.c }, same: ===)
    storage("weak C", c as C?, d, wrap: { WeakC(c: $0) }, read: { $0.c }, same: ===)
    storage("weak NSObject", k as NSObject?, nil, wrap: { WeakN(c: $0) }, read: { $0.c }, same: ===)
    storage("weak NSObject", k as NSObject?, o, wrap: { WeakN(c: $0) }, read: { $0.c }, same: ===)
    storage("weak Q", c as (any Q)?, d, wrap: { WeakQ(c: $0) }, read: { $0.c }) { $0 === $1 && $0?.number() == $1?.number() }
    storage("unowned C", c, d as C, wrap: { UnownedC(c: $0) }, read: { $0.c }, same: ===)
    storage("unowned NSObject", k as NSObject, o, wrap: { UnownedN(c: $0) }, read: { $0.c }, same: ===)
    storage("unmanaged C", c, d as C, wrap: { UnmanagedC(c: $0) }, read: { $0.c }, same: ===)
    classes()
}

@main enum Main {
    static func main() {
        setvbuf(stdout, nil, _IONBF, 0)                  // a crash must not hide what failed before it
        for (name, type) in [("Int", Int.self), ("UInt8", UInt8.self), ("C", C.self), ("D", D.self), ("NSObject", NSObject.self), ("N", N.self),
                             ("Tail", Tail.self), ("Actor", Actor.self), ("P", (any P).self), ("Any", Any.self), ("AnyObject", AnyObject.self), ("Q", (any Q).self),
                             ("Error", (any Error).self), ("S2", S2.self), ("String", String.self), ("Big", Big.self), ("Vector", Vector.self),
                             ("E1", E1.self), ("HasWeak", HasWeak.self), ("Any.Type", Any.Type.self), ("P.Type", (any P.Type).self)] as [(String, Any.Type)] {
            set(name, type)
        }
        sizes()
        balanced("everything") { everything() }
        print("\(checks) checks, \(failures) failed")
        exit(failures == 0 ? 0 : 1)
    }
}
