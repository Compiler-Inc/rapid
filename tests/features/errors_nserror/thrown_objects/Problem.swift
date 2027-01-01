import Foundation

final class Problem: NSError, @unchecked Sendable {
    static let shared = Problem(domain: "shared", code: 1)
}

final class Shared: Error {
    let code: Int
    init(_ code: Int) { self.code = code }
}

struct Wrapped<Value: Sendable>: Error {
    let value: Value
}
