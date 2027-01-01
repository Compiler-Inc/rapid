func nap<C>(for d: C.Instant.Duration, clock: C = ContinuousClock()) async throws where C: Clock {
    try await clock.sleep(for: d)
}

func same<C>(_ d: C.Instant.Duration, _ clock: C) -> C.Duration where C: Clock { d }

struct Nap<C> where C: Clock {
    let clock: C
    let length: C.Instant.Duration
    var total: C.Duration { length }

    func go(_ more: C.Instant.Duration) async throws -> C.Duration {
        try await clock.sleep(for: length)
        try await clock.sleep(for: more)
        return more
    }
}

struct Holder<C> { let clock: C }

extension Holder where C: Clock {
    func go(_ d: C.Instant.Duration) async throws -> C.Duration {
        try await clock.sleep(for: d)
        return d
    }
}
