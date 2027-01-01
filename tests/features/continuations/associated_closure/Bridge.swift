protocol Reader: Sendable {
    associatedtype Item: Sendable
    func read(found: @escaping (Item) -> Void, failed: @escaping (Error) -> Void)
}

protocol Request: Reader {
    associatedtype Policy
}

enum Immediate {}

extension Request where Policy == Immediate {
    var result: Item {
        get async throws {
            return try await withTaskCancellationHandler(operation: {
                try await withCheckedThrowingContinuation { reply in
                    self.read(
                        found: { reply.resume(returning: $0) },
                        failed: { reply.resume(throwing: $0) }
                    )
                }
            }, onCancel: {})
        }
    }
}

struct Lookup: Request {
    typealias Policy = Immediate
    enum Failure: Error { case missing }
    let value: Int?

    func read(found: @escaping (Int) -> Void, failed: @escaping (Error) -> Void) {
        if let value { found(value) }
        else { failed(Failure.missing) }
    }
}
