public protocol Operation: Sendable {
    func perform(_ value: Int) async throws -> Int
}

public extension Operation {
    func perform(_ value: Int) async throws -> Int { value + 8 }
}
