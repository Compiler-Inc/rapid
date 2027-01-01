import Observation

final class Hits: @unchecked Sendable { var n = 0 }

func hits(_ read: () -> Void, then change: () -> Void) -> Int {
    let h = Hits()
    withObservationTracking(read) { h.n += 1 }
    change()
    change()
    return h.n
}

func fill(_ c: some Counting, to n: Int) -> Int {
    c.count = n
    return c.count
}
