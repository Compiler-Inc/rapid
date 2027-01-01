import Foundation

func elapsedSeconds(now: UInt64, last: UInt64, idle: TimeInterval) -> Bool {
    let lock = NSLock()
    return lock.withLock {
        let elapsed = now >= last ? now - last : 0
        return TimeInterval(elapsed) / TimeInterval(NSEC_PER_SEC) >= idle
    }
}

func ratios() -> (Int, Int) {
    (Int(Double(NSEC_PER_SEC) / 1_000_000), Int(Double(USEC_PER_SEC) / 1_000))
}
