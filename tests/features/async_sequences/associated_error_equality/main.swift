func stream() -> AsyncThrowingStream<Int, Error> {
    AsyncThrowingStream { continuation in
        continuation.yield(1)
        continuation.finish()
    }
}
func flattened() {
    let combined = stream().flatMap { _ in stream() }
    _ = combined.makeAsyncIterator()
}
flattened()
print("ready")
