import Foundation

func show(_ a: A) -> Int { return a.f() + a.x + a[2] }
print(show(A()), show(A(x: 5, s: "b")), show(B()), show(D()))
let b = B(), d: B = D()
print(b.m(), d.m(), b.y, b.w == nil, A.g(), B.g(), D.g(), A.h())
b.w = d
b.y = false
print(b.y, b.w === d, C().f(), gone)
print(Closed().q(), Outer.Inner().f(), hidden(), Open().f())
class Later: B { override func f() -> Int { return 40 + super.f() }; override func m() -> Int { return 41 } }
print(show(Later()), Later().m(), type(of: d as A), type(of: Later() as A), _typeName(Later.self))
for (name, value) in Mirror(reflecting: D()).children { print(name ?? "-", value) }
gone = 0
let told = Told(1)
_ = try? Strict(told, ok: false)
print(gone, (try? Strict(told, ok: true))?.f() ?? 0, gone)
for p in [Props(), Props2(), Props(seen: 4)] {
    gone = 0
    p.seen = 3
    p.made += 2
    print(p.seen, p.made, p.only, type(of: p).shared, Props.one, p.fixed, p.last(), p.pair, p.use(), gone, type(of: p).init().seen)
    print(await p.later())
}
gone = 0
for r in [Root(), Leaf()] { r.live += 1; print(r.plain(), r.shown(), r.moved(), r.live, r.s, r.isKind(of: Root.self)) }
print(gone, NSStringFromClass(Named.self), Named().b, Members().twice(), Members().value(forKey: "i") ?? "-")
let counter = Counter()
print(await counter.next(), await counter.next(), counter.still(), counter.name)
gone = 0
do {
    let held = Held()
    var two = [Two<[Int], Int>(h: held, u: [1, 2], w: held), Two(h: Held(), u: [3], w: nil)]
    let copy = two
    two[0].u.append(4)
    print(two[0].u, copy[0].u, two[1].w == nil, copy[0].w === held, _typeName(type(of: two[0])))
}
print(gone, MemoryLayout<Two<String, Character>>.size, MemoryLayout<Fixed<Held>?>.size, MemoryLayout<Refs<Int>?>.size)
var fixed = [Fixed(p: ["a", "b"], n: 1), Fixed(p: [], n: 2)]
fixed[1] = fixed[0]
fixed[0].p = []
print(fixed, Hollow<Held>(n: 4), [Refs<Int>.a([1]), .b], [Refs<String>.b, nil, .a(["x"])] as [Refs<String>?])
print(Space<Int>.In(), Around<Int8>.More<String>(u: ["k"], t: [1]), Many<Int, String, Bool, Double>(a: [1], b: ["b": true], d: [2.5]))
print(_typeName(Around<Int8>.More<String>.self), [Many<Int, Int, Int, Int>?.none, .init(a: [], b: [:], d: [])].count)

func shape<T>(_ t: T.Type) -> String {
    "\(_typeName(t)) \(MemoryLayout<T>.size) \(MemoryLayout<T>.stride) \(MemoryLayout<T>.alignment) \(MemoryLayout<T?>.size) \(MemoryLayout<T???>.size)"
}
// Values go through arrays, optionals and existentials, so the runtime copies, moves and destroys them by the table.
func work<T>(_ values: [T]) {
    print(shape(T.self), values)
    var list = values
    var maybe: [T?] = values.map { $0 } + [nil]
    var deep: [T???] = [.none, .some(.none), .some(.some(.none))] + values.map { .some(.some(.some($0))) }
    list.append(contentsOf: values)
    list.swapAt(0, list.count - 1)
    list[0] = list[list.count - 1]
    maybe.reverse()
    maybe[0] = maybe[maybe.count - 1]
    maybe[1] = nil
    deep.append(deep[0])
    let any: [Any] = list + maybe.map { $0 as Any }
    print(list, maybe, deep, any.count, any)
}
func sizes() {
    let h = Held()
    work([Box(v: 1), Box(v: 2)])
    work([Box(v: "a"), Box(v: "a long string that needs a buffer")])
    work([Box(v: true)])
    work([Box<Any>(v: 1), Box<Any>(v: "x")])
    work([Pair(a: "k", n: 1, b: 2), Pair(a: "l", n: 2, b: nil)])
    work([Pair(a: UInt8(1), n: 1, b: "s")])
    work([Mixed(s: "s", t: 1.5, h: h, u: 7)].map { $0.t })
    print(shape(Mixed<Double>.self), shape(Mixed<Held>.self))
    work([Maybe.some("a"), .none, .other])
    work([Maybe<Int>.some(5), .none, .other])
    work([Maybe<Bool>.some(true), .some(false), .none, .other])
    work([Maybe<Maybe<Bool>>.some(.some(true)), .some(.other), .none, .other])
    work([Either<Int, String>.a(1), .b("b"), .c, .d])
    work([Either<UInt8, Bool>.a(1), .b(true), .c, .d])
    work([Either<[Int], [String]>.a([1]), .b(["b"]), .c, .d])
    work([Tree.node(.leaf("l"), .node(.empty, .leaf("r"))), .empty, .leaf("x")])
    work([Labels.one(x: "x", y: 1), .none])
    work([Outside<Int16>.In(t: 1, u: 2)])
    work([Outside<String>.More(u: 1, i: .init(t: "t", u: 1))])
    work([Outside<String>.Kind.plain("a", "b"), .boxed(Box(v: "c")), .nothing])
    work([Wide(a: 1, b: "b", c: UInt8(3), d: [4.5])])
    let t = [Tuples(t: ("t", 1), f: { $0 + "!" }, k: String.self)]
    print(shape(Tuples<String>.self), t[0].f(t[0].t.0), t[0].k)
    var w = [Weak(w: h, t: 1), Weak(w: Held(), t: 2)]
    w.append(w[0])
    print(shape(Weak<Int8>.self), w.map { $0.w === h }, w.map { $0.t })
    work([Linked(next: [Linked(next: [], value: "in", more: Box(v: Box(v: "m")))], value: "out", more: Box(v: Box(v: "n")))])
    let all: [Any] = [Box(v: h), Maybe.some(h), Either<Held, Int>.a(h), Tree.leaf(h), Box(v: Held())]
    print(all.count, h === (all[0] as! Box<Held>).v)
}
gone = 0
sizes()
print(gone)

boxes()
boxesUnderObjects()
library()
moving()
linked()
above()
await aboveHosts()
