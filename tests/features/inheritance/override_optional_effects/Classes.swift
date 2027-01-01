public struct Err: Error { public init() {} }
open class A { public init() {}
    open func t(_ x: Int) throws -> Int { x }
    open func s(_ x: Int, _ s: String) async -> String { "\(x)\(s)" }
    open func st(_ x: Double) async throws -> Double { x } }
open class B: A {
    open override func t(_ x: Int?) throws -> Int { if x == 5 { throw Err() }; return (x ?? 100) + 1 }
    open override func s(_ x: Int?, _ s: String?) async -> String { await Task.yield(); return "B\(x ?? 100)\(s ?? "none")" }
    open override func st(_ x: Double?) async throws -> Double { if x == 5 { throw Err() }; return (x ?? 100) + 1 } }
public func use(_ a: A) async { print((try? a.t(1)) as Any, (try? a.t(5)) as Any, await a.s(2, "a string that lies on the heap"), (try? await a.st(1.5)) as Any, (try? await a.st(5)) as Any) }
