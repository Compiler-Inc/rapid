protocol Value: Sendable {}
struct Item: Value {}
enum Issue: Error { case none }
protocol Source {
    func read(_ callback: @escaping @Sendable (Result<any Value, Issue>) -> Void)
}
extension Source {
    func get() async throws -> any Value {
        try await withCheckedThrowingContinuation { token in
            read({ token.resume(with: $0) })
        }
    }
}
struct Immediate: Source {
    func read(_ callback: @escaping @Sendable (Result<any Value, Issue>) -> Void) {
        callback(.success(Item()))
    }
}
print(try await Immediate().get() is Item)
