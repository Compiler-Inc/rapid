struct SampleError: Error {
    let code: Int
}

func runYieldResult() async -> String {
    let stream = AsyncThrowingStream<Int, any Error> { continuation in
        continuation.yield(4)
        continuation.yield(with: .failure(SampleError(code: 9)))
    }
    var seen = 0
    do {
        for try await v in stream {
            seen = v
        }
        return "ok \(seen)"
    } catch let err as SampleError {
        return "err \(seen) \(err.code)"
    } catch {
        return "other"
    }
}
