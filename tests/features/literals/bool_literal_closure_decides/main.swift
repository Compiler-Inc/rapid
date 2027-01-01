enum Attr: Equatable, ExpressibleByIntegerLiteral, ExpressibleByBooleanLiteral, ExpressibleByStringLiteral {
    case int(Int)
    case bool(Bool)
    case string(String)
    init(integerLiteral value: Int) { self = .int(value) }
    init(booleanLiteral value: Bool) { self = .bool(value) }
    init(stringLiteral value: String) { self = .string(value) }
}

func checkOp<T, U>(_ a: T, _ op: (T, () throws -> U) throws -> Bool, _ b: @autoclosure () throws -> U) -> Bool {
    guard let val = try? b() else { return false }
    return (try? op(a, { val })) ?? false
}

let b: Attr? = false
let i: Attr? = 42
let s: Attr? = "hi"
print(checkOp(b, { $0 == (try $1()) }, false))
print(checkOp(b, { $0 == (try $1()) }, true))
print(checkOp(i, { $0 == (try $1()) }, 42))
print(checkOp(s, { $0 == (try $1()) }, "hi"))
