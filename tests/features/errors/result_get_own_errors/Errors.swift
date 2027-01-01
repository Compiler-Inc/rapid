struct Fault: Error {
    let code: Int
    let text: String
}

struct Empty: Error {}

struct Wrapped<Value: Sendable>: Error {
    let value: Value
}

enum Small: Error {
    case none
    case count(Int)
}

final class Shared: Error {
    let code: Int
    init(_ code: Int) { self.code = code }
}
