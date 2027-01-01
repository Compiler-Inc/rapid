enum FeedError: Error, Equatable { case closed(Int), lost }
func feed(_ n: Int, failing: FeedError?) -> AsyncThrowingStream<Int, Error> {
    AsyncThrowingStream { continuation in
        for i in 1...n { continuation.yield(i) }
        if let failing {
            continuation.finish(throwing: failing)
        } else {
            continuation.finish()
        }
    }
}
