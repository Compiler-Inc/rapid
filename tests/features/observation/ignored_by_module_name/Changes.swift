import Observation

final class Changes: @unchecked Sendable { var count = 0 }

func changes(_ read: () -> Void, after change: () -> Void) -> Int {
    let c = Changes()
    withObservationTracking(read) { c.count += 1 }
    change()
    return c.count
}
