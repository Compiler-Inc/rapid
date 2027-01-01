enum Reading: Sendable {
    case amount(Int, source: String)
    case correction(Double)
    case stop
}

actor Tally {
    private var total = 0
    private var bySource: [String: Int] = [:]
    private var waiters: [(target: Int, continuation: CheckedContinuation<Int, Never>)] = []

    func add(_ amount: Int, from source: String) {
        total += amount
        bySource[source, default: 0] += amount
        let ready = waiters.filter { $0.target <= total }
        waiters.removeAll { $0.target <= total }
        for waiter in ready {
            waiter.continuation.resume(returning: waiter.target * 2)
        }
    }

    func reached(_ target: Int) async -> Int {
        if total >= target { return target * 2 }
        return await withCheckedContinuation { continuation in
            waiters.append((target, continuation))
        }
    }

    func lines() -> [String] {
        return bySource.keys.sorted().map { "\($0) \(bySource[$0] ?? 0)" } + ["total \(total)"]
    }
}
