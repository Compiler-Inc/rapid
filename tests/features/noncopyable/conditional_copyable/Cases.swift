struct Ticket: ~Copyable {
    var id: Int
    init(_ id: Int) { self.id = id }
}

struct OwnedBox<T: ~Copyable>: ~Copyable {
    var value: T
    init(_ value: consuming T) { self.value = value }
}
extension OwnedBox: Copyable where T: Copyable {}

struct OwnedPair<T: ~Copyable>: ~Copyable {
    var tag: Int
    var value: T
    init(_ tag: Int, _ value: consuming T) {
        self.tag = tag
        self.value = value
    }
}
extension OwnedPair: Copyable where T: Copyable {}

struct OwnedPhantom<T: ~Copyable>: ~Copyable {
    var x: Int
    init(_ x: Int) { self.x = x }
}
extension OwnedPhantom: Copyable where T: Copyable {}

struct OwnedStr<T: ~Copyable>: ~Copyable {
    var s: String
    init(_ s: String) { self.s = s }
}
extension OwnedStr: Copyable where T: Copyable {}

struct OwnedHalf<T: ~Copyable, U: ~Copyable>: ~Copyable {
    var a: T
    init(_ a: consuming T) { self.a = a }
}
extension OwnedHalf: Copyable where T: Copyable, U: Copyable {}

struct OwnedTwo<T: ~Copyable, U: ~Copyable>: ~Copyable {
    var a: T
    var b: U
    init(_ a: consuming T, _ b: consuming U) {
        self.a = a
        self.b = b
    }
}
extension OwnedTwo: Copyable where T: Copyable, U: Copyable {}

enum OwnedOpt<T: ~Copyable>: ~Copyable {
    case some(T)
    case none
}
extension OwnedOpt: Copyable where T: Copyable {}

enum OwnedMulti<T: ~Copyable>: ~Copyable {
    case first(T)
    case second(String)
    case empty
}
extension OwnedMulti: Copyable where T: Copyable {}

func isNonCopyable<T: ~Copyable>(_ t: T.Type) -> Bool {
    let p = unsafeBitCast(t, to: UnsafeRawPointer.self)
    let vwt = p.load(fromByteOffset: -8, as: UnsafeRawPointer.self)
    let flags = vwt.load(fromByteOffset: 80, as: UInt32.self)
    return (flags & 0x800000) != 0
}

func dup<T>(_ x: T) -> (T, T) { (x, x) }

func copyPhantom<T>(_ b: OwnedPhantom<T>) -> (OwnedPhantom<T>, OwnedPhantom<T>) { (b, b) }

func assign<T>(_ dst: inout T, _ src: T) { dst = src }

func runConditionalCopyable() -> String {
    var lines: [String] = []

    let (bi1, bi2) = dup(OwnedBox(42))
    lines.append("box-int:\(bi1.value),\(bi2.value)")

    var (bs1, bs2) = dup(OwnedBox("hello"))
    assign(&bs1, OwnedBox("world"))
    lines.append("box-str:\(bs1.value),\(bs2.value)")

    var bt = OwnedBox(Ticket(7))
    bt.value.id = 8
    lines.append("box-tok:\(bt.value.id)")

    var (p1, p2) = dup(OwnedPair(3, "one"))
    assign(&p2, OwnedPair(4, "two"))
    lines.append("pair:\(p1.tag):\(p1.value),\(p2.tag):\(p2.value)")

    var (os1, os2) = dup(OwnedStr<Int>("abc"))
    assign(&os1, OwnedStr<Int>("def"))
    lines.append("str:\(os1.s),\(os2.s)")

    let (h1, h2) = dup(OwnedHalf<Int, String>(5))
    lines.append("half:\(h1.a),\(h2.a)")

    let (tw1, tw2) = dup(OwnedTwo<Int, String>(1, "x"))
    lines.append("two:\(tw1.a):\(tw1.b),\(tw2.a):\(tw2.b)")

    var (o1, o2) = dup(OwnedOpt.some("hi"))
    assign(&o2, OwnedOpt.none)
    lines.append("opt:\(o1),\(o2)")

    var (m1, m2) = dup(OwnedMulti.first("ok"))
    assign(&m2, OwnedMulti.second("two"))
    lines.append("multi:\(m1),\(m2),\(OwnedMulti<Int>.empty)")

    let flags = [
        isNonCopyable(Ticket.self),
        isNonCopyable(OwnedBox<Int>.self),
        isNonCopyable(OwnedBox<String>.self),
        isNonCopyable(OwnedBox<Ticket>.self),
        isNonCopyable(OwnedPair<Int>.self),
        isNonCopyable(OwnedPair<Ticket>.self),
        isNonCopyable(OwnedPhantom<Int>.self),
        isNonCopyable(OwnedPhantom<Ticket>.self),
        isNonCopyable(OwnedStr<Int>.self),
        isNonCopyable(OwnedStr<Ticket>.self),
        isNonCopyable(OwnedHalf<Int, Ticket>.self),
        isNonCopyable(OwnedTwo<Int, Int>.self),
        isNonCopyable(OwnedTwo<Ticket, Int>.self),
        isNonCopyable(OwnedOpt<Int>.self),
        isNonCopyable(OwnedOpt<Ticket>.self),
        isNonCopyable(OwnedMulti<Int>.self),
        isNonCopyable(OwnedMulti<Ticket>.self),
    ]
    lines.append("nc:\(flags.map { $0 ? "1" : "0" }.joined())")

    let boxedAny: Any = OwnedBox("any")
    lines.append("any:\(type(of: boxedAny)):\(boxedAny)")
    let mirror = Mirror(reflecting: p2).children.map { "\($0.label ?? "_")=\($0.value)" }.joined(separator: ",")
    lines.append("mirror:\(mirror)")

    return lines.joined(separator: "\n")
}
