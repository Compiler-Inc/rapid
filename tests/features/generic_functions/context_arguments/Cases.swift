protocol Mark {
    var code: Int { get }
}

struct MarkVal: Mark {
    var code: Int
}

protocol Tag {
    associatedtype Payload
    associatedtype Marker: Mark
    var label: String { get }
    func all() -> [Self]
    func taggedPair() -> (Self, Int)
    func ownKind() -> Self.Type
    func byKey() -> [String: Self]
    func payloads() -> [Payload]
    func payloadMap() -> [String: Payload]
    func payloadKind() -> Payload.Type
    func markerKind() -> Marker.Type
}

struct Alpha: Tag {
    var label = "a"
    func all() -> [Alpha] { [self] }
    func taggedPair() -> (Alpha, Int) { (self, 7) }
    func ownKind() -> Alpha.Type { Alpha.self }
    func byKey() -> [String: Alpha] { ["k": self] }
    func payloads() -> [Int] { [11] }
    func payloadMap() -> [String: Int] { ["p": 22] }
    func payloadKind() -> Int.Type { Int.self }
    func markerKind() -> MarkVal.Type { MarkVal.self }
}

struct Beta: Tag {
    var label = "b"
    func all() -> [Beta] { [self] }
    func taggedPair() -> (Beta, Int) { (self, 9) }
    func ownKind() -> Beta.Type { Beta.self }
    func byKey() -> [String: Beta] { ["k": self] }
    func payloads() -> [String] { ["ok"] }
    func payloadMap() -> [String: String] { ["p": "hi"] }
    func payloadKind() -> String.Type { String.self }
    func markerKind() -> MarkVal.Type { MarkVal.self }
}

class Base {
    var name: String { "Base" }
}

class Mid: Base {
    override var name: String { "Mid" }
}

class Sub1: Mid {
    override var name: String { "Sub1" }
}

class Sub2: Mid {
    override var name: String { "Sub2" }
}

class Other: Base {
    override var name: String { "Other" }
}

struct Box<T> {
    var value: T
}

struct Holder {
    var sub: Sub1 = Sub1()
}

nonisolated(unsafe) var trace: [String] = []

func record<T>(_ tag: String, _ type: T.Type) {
    trace.append("\(tag)=\(type)")
}

func fromBoxPlain<T>(_ b: Box<T>) -> T {
    record("fromBoxPlain", T.self)
    return b.value
}

func fromKeyPath<T>(_ kp: KeyPath<Holder, T>) -> T {
    record("fromKP", T.self)
    return Holder()[keyPath: kp]
}

func takeInout<T>(_ x: inout T) -> T {
    record("inout", T.self)
    return x
}

func takeContra<T>(_ f: (T) -> Void, _ x: T) -> T {
    record("contra", T.self)
    f(x)
    return x
}

func makeList<T>(_ x: T) -> [T] {
    record("list", T.self)
    return [x]
}

func makePair<T>(_ f: () -> T) -> (T, Int) {
    record("pair", T.self)
    return (f(), 1)
}

func makePlain<T>(_ f: () -> T) -> T {
    record("plain", T.self)
    return f()
}

func makeOpt<T>(_ f: () -> T) -> T? {
    record("optF", T.self)
    return f()
}

func makeOptClosure<T>(_ f: (() -> T)?) -> T? {
    record("optCl", T.self)
    return f?()
}

func wrapOpt<T>(_ x: T) -> T? {
    record("wrapOpt", T.self)
    return x
}

func makeArr<T>(_ f: () -> T) -> [T] {
    record("arr", T.self)
    return [f()]
}

func countOnly<T>(_ f: () -> T) -> Int {
    record("count", T.self)
    _ = f()
    return 1
}

func keepAll<T>(_ xs: [T]) -> [T] {
    record("keepAll", T.self)
    return xs
}

func pick<T>(_ a: T, _ b: T) -> T {
    record("pick", T.self)
    return a
}

func pickOpt<T>(_ a: T?, _ b: T) -> T {
    record("pickOpt", T.self)
    return a ?? b
}

func withExtra<T, U>(_ u: U, _ t: T) -> T {
    record("extraT", T.self)
    record("extraU", U.self)
    return t
}

func same<T>(_ x: T) -> T {
    record("same", T.self)
    return x
}

func takeOptional<T>(_ x: T?) -> String {
    "\(T.self)"
}

func touchInout<T>(_ x: inout T) -> String {
    "\(T.self)"
}

func runContextArguments() -> String {
    trace = []
    let s1 = Sub1(), s2 = Sub2(), o = Other(), b = Base()
    let bs = Box(value: s1)
    let bi = Box(value: 42)
    let optS1: Sub1? = s1
    let p1: any Tag = Alpha()
    let p2: any Tag = Beta()

    // Invariant generic arguments, explicit specialization, keypath, inout, contravariant closure
    let a1: Base = fromBoxPlain(bs)
    let a2: Base? = fromBoxPlain(bs)
    let a3: Any = fromBoxPlain(bi)
    let a4: Any? = fromBoxPlain(bi)
    let a5: Base = fromBoxPlain(Box<Sub1>(value: s1))
    let kp = \Holder.sub
    let a6: Base = fromKeyPath(kp)
    var mutS1 = s1
    let a7: Base = takeInout(&mutS1)
    let a8: Base = takeContra({ (_: Sub1) in }, s1)
    let a9: Base = Box<Sub1>(value: s1).value

    // Tuple results and implicit vs explicit / multi-statement closures
    let b4: (Any, Int) = makePair { let q = 1; return q }
    let b5: (Base, Int) = makePair { let q = Sub1(); return q }
    let b6 = makePlain { let q = p1; return q }
    let b7: Any = makePlain { let q = p1; return q }
    let b8: Int = countOnly { p1 }
    let b9: [Base] = makeArr { () -> Sub1 in Sub1() }
    let b10: Base = makePlain { () -> Sub1 in Sub1() }

    // Superclass joins, extra generic param, settled ternaries and arrays of existentials
    let c1: Base = pick(s1, s2)
    let c2: Base = pick(s1, o)
    let c3: Base = pick(s1, b)
    let c4: Base = pickOpt(nil, s1)
    let c5: Base = pickOpt(optS1, s2)
    let c6: Base = withExtra(1, s1)
    let c7: Base = same(true ? s1 : s2)
    let c8: Any = same(true ? p1 : p2)
    let c9 = keepAll([p1, p2])
    var mutP: any Tag = p1
    let c10: Any = touchInout(&mutP)
    let c11: Any = takeOptional(p1 as any Tag)

    // Nested covariant Self / opened existential results on protocol existentials
    let d1: [any Tag] = p1.all()
    let d2: (any Tag, Int) = p1.taggedPair()
    let d3: any Tag.Type = p1.ownKind()
    let d4: [String: any Tag] = p1.byKey()
    let d5: [Any] = p1.payloads()
    let d6: [String: Any] = p1.payloadMap()
    let d7: Any.Type = p1.payloadKind()
    let d8: any Mark.Type = p1.markerKind()

    // Trailing closures, Optional.map chains, and existential closure inference
    let nextInt: Int? = 10
    let val = 2, k = 3
    let e1: Int? = nextInt.map { $0 + val + k }
    let e2: Int? = nextInt.map { $0 + val }.map { $0 + k }
    let e3: Base? = Optional(s1).map { $0 }
    let e4: Base? = optS1.map { $0 }.map { $0 }
    let e5: Base? = wrapOpt(s1).map { $0 }
    let e6: Any = nextInt.map { _ in let q = p1; return q } as Any
    let e7: Any = makeOpt { let q = p1; return q }
    let e8: Any = makeOptClosure { p1 }
    let e9: any Tag = makePlain { p1 }
    let e10: any Tag = makePlain { () -> any Tag in p1 }
    let e11: Any = makePlain { p1 as Any }
    let e12: (any Tag, Int) = makePair { p1 }
    let e13: (any Tag, Int) = makePair { () -> any Tag in p1 }
    let e14: String = makePlain { p1 }.label
    let e15: Any = makePlain { -val }
    let e16: Any = makePlain { val + 1 }
    let e17: Any = makePlain { ["a": p1] }

    _ = (a1, a2, a3, a4, a5, a6, a7, a8, a9)
    _ = (b4, b5, b6, b7, b8, b9, b10)
    _ = (c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11)
    _ = (e3, e4, e5, e6, e7, e8, e9, e10, e11, e12, e13, e15, e16, e17)
    trace.append("opt=\(c11)")
    trace.append("proto=\(d1[0].label),\(d2.0.label),\(d2.1),\(d3),\(d4["k"]!.label),\(d5[0]),\(d6["p"]!),\(d7),\(d8)")
    trace.append("map=\(e1!),\(e2!),\(e14)")
    return trace.joined(separator: "\n")
}
