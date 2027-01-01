public enum SampleFailure: Error { case boom }

public func waitFor<U>(_ body: (@escaping (U) -> Void) -> Void) -> U {
    var value: U!
    body { value = $0 }
    return value
}

public func waitFor<T, E: Error>(_ body: (@escaping (Result<T, E>) -> Void) -> Void) throws -> T {
    return try waitFor(body).get()
}

func checkChainedGenericWait() -> (Int, Bool) {
    let ok = (try? waitFor { (done: @escaping (Result<Int, SampleFailure>) -> Void) in
        done(.success(42))
    }) ?? -1
    let bad: Int? = try? waitFor { (done: @escaping (Result<Int, SampleFailure>) -> Void) in
        done(.failure(.boom))
    }
    return (ok, bad == nil)
}
