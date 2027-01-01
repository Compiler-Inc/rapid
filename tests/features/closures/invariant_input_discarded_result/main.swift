func run() async throws {
    _ = try await withCheckedThrowingContinuation { (cc: CheckedContinuation<Any, Error>) in
        cc.resume(returning: 7)
    }
    print(1)
}
try await run()
