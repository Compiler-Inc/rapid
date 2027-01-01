protocol HasValue {
    var value: Int { get set }
    subscript(i: Int) -> Int { get set }
    static var shared: Int { get set }
}

private struct Computed: HasValue {
    var a = 1
    var value: Int { get { a } set { a = newValue } }
    subscript(i: Int) -> Int { get { a + i } set { a = newValue - i } }
    static let box = Box()
    static var shared: Int { get { box.n } set { box.n = newValue } }
}

private final class Box: Sendable {
    nonisolated(unsafe) var n = 3
}

private struct Stored: HasValue {
    var value: Int
    var list = [1, 2, 3]
    subscript(i: Int) -> Int { get { list[i] } set { list[i] = newValue } }
    nonisolated(unsafe) static var shared = 5
}

private struct Observed: HasValue {
    var log = 0
    var value: Int { didSet { log += 1 } }
    subscript(i: Int) -> Int { get { log + i } set { log = newValue - i } }
    nonisolated(unsafe) static var shared = 5 { willSet { print("static", newValue) } }
}

private class Object: HasValue {
    var value = 7
    subscript(i: Int) -> Int { get { value + i } set { value = newValue - i } }
    static var shared: Int { get { Computed.box.n * 2 } set { Computed.box.n = newValue } }
}

private final class Sealed: HasValue {
    var value: Int { get { a } set { a = newValue } }
    var a = 9
    subscript(i: Int) -> Int { get { value + i } set { value = newValue - i } }
    nonisolated(unsafe) static var shared = 6
}

private enum Kind: HasValue {
    case one(Int)
    var value: Int {
        get { switch self { case .one(let n): n } }
        set { self = .one(newValue) }
    }
    subscript(i: Int) -> Int { get { value * i } set { value = newValue / i } }
    nonisolated(unsafe) static var shared = 8
}

private func bump<T: HasValue>(_ t: inout T) -> String {
    t.value += 1
    let first = t.value
    t[1] += 10
    T.shared += 100
    return "\(first) \(t[1]) \(t.value) \(T.shared)"
}

func runAll() {
    var c = Computed()
    print(bump(&c), c.value)
    var s = Stored(value: 4)
    print(bump(&s), s.list)
    var o = Observed(value: 2)
    print(bump(&o), o.log)
    var b = Object()
    print(bump(&b), b.value)
    var f = Sealed()
    print(bump(&f), f.a)
    var k = Kind.one(20)
    print(bump(&k), k.value)
}
