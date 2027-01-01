// The stock side: every variable of types.swift with values for all cases.
import Foundation

nonisolated(unsafe) let kept = Cls(1000)
struct Closure { var f: (Int) -> Int }             // as a value of its own a closure would get another calling convention in generic code
struct Unowned { unowned let c: Cls }
struct MaybeClosure { var f: ((Int) -> Int)?? }
extension Cls: P, CP { func number() -> Int { a } }
struct Small: Error { var a = 1 }

func pad(_ n: Int8) -> Pad { Pad(a: n, c: Cls(Int(n)), b: n % 2 == 0) }
func wide(_ n: Int) -> Wide { Wide(a: Cls(n), b: "text number \(n), long enough for the heap", c: (n, 2, 3), d: Cls(n), e: [n, 5], f: Int8(n)) }

// What a value is, down to the identity of its objects.
func describe(_ x: Any) -> String {
    if let f = x as? (Int) -> Int { return "f(5) = \(f(5))" }
    if x is String || x is any Hashable && Mirror(reflecting: x).displayStyle == nil { return "\(x)" }
    let m = Mirror(reflecting: x)
    if m.displayStyle == .class { return "\(ObjectIdentifier(x as AnyObject))" }
    if m.children.isEmpty { return "\(x)" }
    return "\(type(of: x))(" + m.children.map { "\($0.label ?? ""): \(describe($0.value))" }.joined(separator: ", ") + ")"
}
func same<T>(_ a: T, _ b: T) -> Bool { describe(a) == describe(b) }

func move<V>(_ type: V.Type, _ p: UnsafeMutableRawPointer) -> Any {
    if V.self == ((Int) -> Int).self { return p.assumingMemoryBound(to: Closure.self).move().f }
    return p.assumingMemoryBound(to: V.self).move()
}

func moveAny(_ type: Any.Type, _ p: UnsafeMutableRawPointer) -> Any {
    func open<V>(_ type: V.Type) -> Any { move(type, p) }
    return _openExistential(type, do: open)
}

func fields<T>(_ name: String, _ make: @escaping () -> [T], _ offsets: [Int], _ read: [(Any.Type, (T) -> Any)]) {
    values(name, make, same: same)
    balanced("fields of " + name) {
        for x in make() {
            let a = room(T.self), b = room(T.self), part = UnsafeMutableRawPointer(room((T, Int).self))
            a.initialize(to: x)
            _ = call("rebuild " + name, b, a)
            check(same(b.move(), x), "rebuild \(name)")
            for (i, (type, get)) in read.enumerated() {
                check(call("address\(i) " + name, part, a) == Int(bitPattern: a) + offsets[i], "address\(i) \(name)")
                _ = call("extract\(i) " + name, part, a)
                check(describe(moveAny(type, part)) == describe(get(x)), "extract\(i) \(name)")
            }
            a.deinitialize(count: 1)
        }
    }
}
// `offsets`: where the library does not tell them.
func structure<T>(_ name: String, _ make: @escaping () -> [T], _ paths: PartialKeyPath<T>..., offsets: [Int]? = nil) {
    fields(name, make, offsets ?? paths.map { MemoryLayout<T>.offset(of: $0)! }, paths.map { path in (type(of: path).valueType, { $0[keyPath: path] }) })
}
// exact: false for types with unused bytes, which the stock compiler copies along or not as it likes.
func enumeration<E>(_ name: String, _ type: E.Type, exact: Bool = true, same: @escaping (E, E) -> Bool = same, _ make: @escaping () -> [Case<E>]) {
    values(name, { make().map(\.value) }, same: same)
    cases(name, make, exact: exact, same: same)
}
func with<E, V>(_ value: E, _ payload: V) -> Case<E> { Case(value, payload, same) }

// An enum with so many cases that writing them down is no help: the runtime makes them.
func numbered<E>(_ type: E.Type, _ tag: Int) -> E {
    let type = unsafeBitCast(E.self as Any.Type, to: UnsafePointer<UnsafeRawPointer>.self), p = room(E.self)
    let function = type[-1].load(fromByteOffset: 104, as: UnsafeRawPointer.self)
    unsafeBitCast(function, to: (@convention(c) (UnsafeMutableRawPointer, UInt32, UnsafeRawPointer) -> Void).self)(p, UInt32(tag), type)
    return p.move()
}

func structs() {
    let tri = Tri(a: 0x1234, b: 0x56), five = Five(a: 0x12345678, b: 0x9A)
    structure("s0", { [tri, Tri(a: 5, b: 6)] }, \.a, \.b)
    structure("s1", { [Seven(a: five, b: true, c: 7), Seven(a: five, b: false, c: 8)] }, \.a, \.b, \.c)
    structure("s2", { [pad(1), pad(2)] }, \.a, \.c, \.b)
    fields("s3", { [Un(c: kept, n: 5)] }, [0, 8], [(Unowned.self, { Unowned(c: $0.c) }), (Int32.self, { $0.n })])
    structure("s4", { [wide(1), wide(2)] }, \.a, \.b, \.c, \.d, \.e, \.f)
    structure("s5", { [Gen(a: 1, v: Cls(3), o: nil), Gen(a: 2, v: Cls(4), o: Cls(5))] }, \.a, \.v, \.o)
    structure("s6", { [Gen(a: 1, v: "short", o: nil), Gen(a: 2, v: "a text that needs the heap", o: "x")] }, \.a, \.v, \.o)
    fields("s7", { [(1, "a text that needs the heap", nil), (2, "b", Cls(6))] as [(Int8, String, Cls?)] }, [0, 8, 24],
           [(Int8.self, { $0.0 }), (String.self, { $0.1 }), (Cls?.self, { $0.2 as Any })])
    structure("s8", { let c = Cls(3); return [Acts(f: { $0 + c.a }, c: c), Acts(f: { $0 }, c: c)] }, \.f, \.c, offsets: [0, 16])
}

// The caller makes nil, where the type is known: generic code asks the runtime, which leaves some bytes as they were.
func optional<W>(_ name: String, _ none: W?, exact: Bool = true, _ make: @escaping () -> W) {
    enumeration(name, W?.self, exact: exact) { let w = make(); return [Case(none), with(W?.some(w), w)] }
}
func optionals() {
    for v in [nil, .some(nil), .some(.some(kept))] as [Cls???] { if let v { optional("o0", nil) { v } } }
    for v in [nil, true, false] as [Bool?] { optional("o1", nil) { v } }
    for v in [nil, .some(nil), "a text that needs the heap"] as [String??] { optional("o2", nil) { v } }
    optional("o3", nil) { Cls(4) as any CP }
    optional("o4", nil) { Small() as any Error }
    values("o5", { () -> [MaybeClosure] in
        let c = Cls(5), all: [((Int) -> Int)??] = [{ $0 + c.a }, nil, .some(nil)]
        return all.map { MaybeClosure(f: $0) }
    }, same: { describe($0) == describe($1) })
    for there in [true, false] { optional("o6", nil, exact: false) { there ? pad(3) : nil as Pad? } }
    optional("o7", nil, exact: false) { (Int8(3), Cls(3)) }
    optional("o8", nil) { Un(c: kept, n: 6) }
    for v in [nil, [1, 2]] as [[Int]?] { optional("o9", nil) { v } }
}

// Reflection hands out the closure in a case with the wrong calling convention.
func sameCalls(_ a: Calls, _ b: Calls) -> Bool {
    switch (a, b) {
    case (.f(let f), .f(let g)): f(1) == g(1)
    case (.g(let c), .g(let d)): c === d
    case (.h, .h): true
    default: false
    }
}

func enums() {
    let tri = Tri(a: 0xFFFF, b: 0xFF), five = Five(a: .max, b: .max), long = "a text that needs the heap"
    enumeration("e0", Tris.self) { [with(.a(tri), tri), with(.b(tri), tri), Case(.c), Case(.d), Case(.e)] }
    enumeration("e1", Fives.self) { [with(.a(five), five), with(.b(tri), tri), with(.c(9), UInt8(9)), Case(.d), Case(.e), Case(.f)] }
    enumeration("e2", Sevens.self) { let s = Seven(a: five, b: true, c: 255); return [with(.a(s), s), with(.b(s), s), Case(.c)] }
    enumeration("e3", Refs.self) { let c = Cls(1), d = Sub(2); return [with(.a(c), c), with(.b(d), d as Cls), Case(.c), Case(.d), Case(.e)] }
    let list = [1, 2], table = ["x": 1], set: Set = [7]
    enumeration("e4", Kinds.self) { [with(.a(list), list), with(.b(table), table), with(.c(set), set), Case(.d), Case(.e)] }
    enumeration("e5", Texts.self) { [with(.a(long), long), with(.b("s"), "s"), with(.c(""), ""), Case(.d), Case(.e)] }
    enumeration("e6", Mixed.self) { [with(.a(true), true), with(.b(.c), Three.c), Case(.c), Case(.d), Case(.e), Case(.f)] }
    for r in 0..<3 {
        enumeration("e7", Inner.self) { let c = Cls(1), v = [Refs.a(c), .b(c), .e][r]; return [with(.a(v), v), with(.b(c), c), Case(.c)] }
        enumeration("e8", Outer.self) { let c = Cls(1), v = [Inner.a(.b(c)), .b(c), .c][r]; return [with(.a(v), v), with(.b(.d), Refs.d), with(.c(c), c), Case(.d)] }
    }
    enumeration("e9", Tables.self) { let c = Cls(1) as any CP; return [with(.a(c), c), with(.b(c), c), Case(.c), Case(.d)] }
    enumeration("f0", Faults.self) { let e: any Error = Small(), c = Cls(2); return [with(.a(e), e), with(.b(c), c), Case(.c)] }
    enumeration("f1", Calls.self, same: sameCalls) { let c = Cls(3), f = Closure { $0 + c.a }; return [with(.f(f.f), f), with(.g(c), c), Case(.h)] }
    enumeration("f2", Uns.self) { let u = Un(c: kept, n: -1); return [with(.a(u), u), with(.b(u), u), Case(.c)] }
    enumeration("f3", Pads.self, exact: false) { let p = pad(1), w = wide(2); return [with(.a(p), p), with(.b(w), w), Case(.c)] }
    enumeration("f4", Pairs.self, exact: false) { let c = Cls(1), d = Cls(2); return [with(.a(-1, c), (Int8(-1), c)), with(.b(x: c, y: d), (x: c, y: d)), Case(.c)] }
    enumeration("f5", Hollow.self) { let c = Cls(1); return [with(.x(()), ()), with(.y(c), c), Case(.z), with(.n(None()), None())] }
    enumeration("f6", GE<Cls>.self, exact: false) { let c = Cls(1); return [with(.a(c), c), Case(.b), with(.c(c, 7), (c, 7)), Case(.d)] }
    enumeration("f7", GE<String>.self, exact: false) { [with(.a(long), long), Case(.b), with(.c(long, 7), (long, 7)), Case(.d)] }
    enumeration("f8", GE<Bool>.self, exact: false) { [with(.a(true), true), Case(.b), with(.c(false, 7), (false, 7)), Case(.d)] }
    enumeration("f9", Halves.self) { [with(.a(-0.5), -0.5), with(.b(1.5), Float(1.5)), Case(.c)] }
    enumeration("g0", Big1.self) { [with(.p(true), true), Case(.q0), Case(.q1), Case(.q2), Case(.q3)] }
    enumeration("g1", Result<Cls, any Error>.self) { let c = Cls(1), e: any Error = Small(); return [with(.success(c), c), with(.failure(e), e)] }
    enumeration("g2", Result<String, Never>.self) { [with(.success(long), long)] }
    enumeration("g3", Three.self) { [Case(.a), Case(.b), Case(.c)] }
    enumeration("g4", Order.self) { let c = Cls(1); return [Case(.x), with(.a(c), c), Case(.y), with(.b(long), long), Case(.z)] }
    enumeration("g5", Metas.self) { [with(.a(Int.self), Int.self as Any.Type), with(.b(Sub.self), Sub.self as Cls.Type), Case(.c)] }
    for r in 0..<3 { optional("g6", nil) { let c = Cls(1); return [Outer.a(.a(.a(c))), .c(c), .d][r] } }
    for v in [nil, .a([1]), .e] as [Kinds?] { optional("g7", nil) { v } }
    enumeration("g8", Many.self) { [with(.p(true), true)] + (0..<300).map { Case(numbered(Many.self, $0 + 1)) } }
    enumeration("g9", Lots.self) { let c = Cls(1), s = Sub(2); return [with(.p(c), c), with(.q(s), s)] + (0..<80).map { Case(numbered(Lots.self, $0 + 2)) } }
}

@main struct Main {
    static func main() {
        setvbuf(stdout, nil, _IONBF, 0)                  // a crash must not hide what failed before it
        _ = kept
        structs()
        optionals()
        enums()
        extra()
        print("\(checks) checks, \(failures) failed")
        exit(failures == 0 ? 0 : 1)
    }
}
func set<T: ~Copyable>(_ name: String, _ type: T.Type) { find("slot " + name).storeBytes(of: unsafeBitCast(type, to: Int.self), as: Int.self) }

nonisolated(unsafe) var ended = 0
func ends<T: ~Copyable>(_ name: String, _ count: Int, _ from: UnsafeMutablePointer<T>, _ make: () -> T) {
    let before = ended, objects = live
    from.initialize(to: make())
    _ = call(name, from, from)
    check(ended - before == count, "\(name): \(ended - before) deinits instead of \(count)")
    check(live == objects, "\(name): \(live - objects) objects too many")
}

func uncopyable() {
    func place<T: ~Copyable>(_ type: T.Type) -> UnsafeMutablePointer<T> { UnsafeMutableRawPointer(room(Int.self)).assumingMemoryBound(to: T.self) }
    let h = place(Handle.self), other = place(Handle.self), b = place(Bare.self), l = place(Lock.self), holder = place(Holder.self)
    for how in ["destroy", "consume"] {
        ends(how + "Handle", 1, h) { Handle(c: Cls(1), n: 2) }
        ends(how + "Bare", 1, b) { Bare() }
        ends(how + "Holder", 2, holder) { Holder(c: Cls(1), h: Handle(c: Cls(2), n: 3), b: Bare()) }
        ends(how + "Lock", 0, l) { .on(Cls(3)) }
        ends(how + "Lock", 0, l) { .off }
    }
    ends("discardHandle", 0, h) { Handle(c: Cls(1), n: 2) }
    ends("discardBare", 0, b) { Bare() }
    let before = ended, objects = live
    h.initialize(to: Handle(c: Cls(7), n: 1))
    other.initialize(to: Handle(c: Cls(8), n: 2))
    _ = call("replaceHandle", other, h)
    check(ended == before + 1 && other.pointee.c.a == 7 && other.pointee.n == 1, "replaceHandle")
    _ = call("moveHandle", h, other)
    check(ended == before + 1 && h.pointee.c.a == 7, "moveHandle")
    h.deinitialize(count: 1)
    check(ended == before + 2 && live == objects, "objects after moveHandle")
}

func references() {
    func turned<A, B>(_ name: String, _ x: A, _ y: B) {
        balanced(name) {
            let a = room(A.self), b = room(B.self)
            a.initialize(to: x)
            _ = call(name, b, a)
            check(same(b.move(), y) && same(a.move(), x), name)
        }
    }
    let c = Cls(1), s = Sub(2), object = { CFGetRetainCount(c) }
    turned("throughUnowned", c, c)
    turned("countBy1", Refs.b(c), Refs.b(c))
    turned("countBy1", Refs.d, Refs.d)
    turned("valueCast", s as Cls?, s as Sub?)
    turned("valueCast", nil as Cls?, nil as Sub?)
    turned("upcast", s, s as Cls)
    turned("downcast", s as Cls, s)
    turned("addressCast", s, s as Cls)
    for name in ["throughPointer", "throughUnmanaged"] { turned(name, c, c) }
    let w = wide(3)
    turned("throughAddress", w, w)
    turned("lookInt", 77 as Int?, 77)
    turned("lookString", "a text that needs the heap" as String?, "a text that needs the heap")
    let refs = room(Refs.self), cls = room(Cls.self), maybe = room(Cls?.self)
    refs.initialize(to: .b(c))
    let start = object()
    _ = call("retainRefs", refs, refs)
    check(object() == start + 1 && same(refs.pointee, .b(c)), "retainRefs")
    _ = call("releaseRefs", refs, refs)
    check(object() == start && same(refs.pointee, .b(c)), "releaseRefs")
    cls.initialize(to: c)
    maybe.initialize(to: c)
    for (name, place) in [("autoreleaseCls", UnsafeMutableRawPointer(cls)), ("autoreleaseOptional", UnsafeMutableRawPointer(maybe))] {
        _ = Unmanaged.passRetained(c)
        let held = object()
        autoreleasepool {
            let first = object()
            _ = call(name, place, place)
            let now = object()
            check(now == first, "\(name) before the end of the pool: \(now) instead of \(first)")
        }
        let after = object()
        check(after == held - 1, "\(name) at the end of the pool: \(after) after \(held)")
    }
    maybe.pointee = nil
    _ = call("autoreleaseOptional", maybe, maybe)
}

func extra() {
    set("M.Handle", Handle.self)
    set("M.Bare", Bare.self)
    uncopyable()
    references()
}
