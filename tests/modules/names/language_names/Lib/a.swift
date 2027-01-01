public protocol Clock { func now() -> Int }
public protocol Observable { func see() -> Int }
public struct Regex { public init() {}; public func say() -> String { "my regex" } }
public struct Task { public let n: Int; public init(_ n: Int) { self.n = n }; public func say() -> String { "my task \(n)" } }
public struct ObservationRegistrar { public init() {}; public func say() -> String { "my registrar" } }
public struct Stamp {
    let clock: any Clock
    public init(clock: any Clock) { self.clock = clock }
    public func text() -> String { "at \(clock.now())" }
}
