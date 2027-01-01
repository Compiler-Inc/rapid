func check<T, U>(_ lhs: T, _ op: (T, () -> U) -> Bool, _ rhs: @autoclosure () -> U) -> Bool {
    let value = rhs()
    return op(lhs, { value })
}

func check<T>(_ lhs: T?, _ op: (T?, () -> T?) -> T?, _ rhs: @autoclosure () -> T?) -> T? {
    let value = rhs()
    return op(lhs, { value })
}

struct Key: ExpressibleByStringLiteral, Equatable, Hashable {
    let raw: String
    init(stringLiteral value: String) { self.raw = value }
    init?(_ raw: String) { self.raw = raw }
}

struct Table {
    subscript(key: Key) -> String? { key.raw }
    subscript(position: Int) -> Key { Key(stringLiteral: "item") }
}

func run() -> Bool {
    let table = Table()
    return check(table[.init("alpha")!], { $0 == $1() }, "alpha")
}
