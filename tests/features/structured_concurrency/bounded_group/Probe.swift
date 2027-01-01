import Foundation

/// Counts itself, so that an object that is lost or freed twice shows in the last line.
final class Probe: Sendable {
    private static let lock = NSLock()
    nonisolated(unsafe) private static var live = 0
    let id: Int

    init(_ id: Int) { self.id = id; Probe.change(1) }
    deinit { Probe.change(-1) }

    private static func change(_ by: Int) { lock.lock(); live += by; lock.unlock() }
    static var count: Int { lock.lock(); defer { lock.unlock() }; return live }
}
