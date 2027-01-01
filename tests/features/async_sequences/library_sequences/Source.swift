func upTo(_ n: Int) -> AsyncStream<Int> {
    AsyncStream { c in
        for i in 0..<n { c.yield(i) }
        c.finish()
    }
}
