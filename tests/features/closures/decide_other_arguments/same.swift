// What the closure does with U says what U is, and with that what `.one`, `nil` or 1 is.
enum Kind { case one, two }

struct Size: Comparable {
    var n: Int
    static let zero = Size(n: 0)
    static func < (a: Size, b: Size) -> Bool { a.n < b.n }
}

func same<T, U>(_ l: T, _ op: (T, () -> U) -> Bool, _ r: @autoclosure () -> U) -> String {
    let value = r()
    return "\(T.self) \(U.self) \(op(l, { value }))"
}

func both<T, U>(_ l: T, _ op: (T, U) -> Bool, _ r: U) -> String { "\(T.self) \(U.self) \(op(l, r))" }

func trailing<T, U>(_ l: T, _ r: U, _ op: (T, U) -> Bool) -> String { "\(T.self) \(U.self) \(op(l, r))" }

func uses(text: String?, kind: Kind, maybe: Kind?, size: Size, table: [String: Int], x: Double, n: Int?) {
    print(same(text, { $0 == $1() }, nil), same(maybe, { $0 != $1() }, nil))
    print(same(kind, { $0 == $1() }, .one), same(maybe, { $0 == $1() }, .one))
    print(same(size, { $0 < $1() }, .zero), same(size, { $0 >= $1() }, .zero))
    print(same(table, { $0 == $1() }, [:]), same(table, { $0 == $1() }, ["a": 1]))
    print(same(x, { $0 == $1() }, 1), same(x, { $0 > $1() }, 1))
    print(same(text, { $0 == $1() }, "a"), same(n, { $0 == $1() }, 3))
    print(both(kind, { $0 != $1 }, .two), both(maybe, { $0 == $1 }, nil), both(n, { $0 == $1 }, 3))
    print(trailing(kind, .one) { $0 == $1 }, trailing(text, nil) { a, b in a == b })
}

// `$1()` starts where `$1` does: what it gives goes to a generic parameter, and `$1` itself does not escape.
struct Level: Comparable {
    var n: Int
    static func < (a: Level, b: Level) -> Bool { a.n < b.n }
}
func given<T, U>(_ x: T, _ test: (T, () -> U) -> Bool, _ y: () -> U) -> Bool {
    let value = y()
    return test(x, { value })
}
func levels(_ a: Level) -> [Bool] {
    [given(a, { $0 > $1() }, { Level(n: 1) }), given(a, { $0 >= $1() }, { Level(n: 5) }), given([a], { $0 == $1() }, { [Level(n: 3)] }),
     given(a, { x, make in x != make() }, { Level(n: 3) })]
}
