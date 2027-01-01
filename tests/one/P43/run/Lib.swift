// The library of the run-time test, with the declarations of ../library.swift. WHO says who runs a body: the module that
// clients are compiled against says "copy", so that this lands in the bodies they carry along; the library itself says
// "library". OLD leaves out what a system before the version does not have.
@frozen public struct Point {
    public var x: Int
    public init(x: Int) { self.x = x }
}
public struct Oops: Error { public init() {} }
public final class Thing {
    public let n: Int
    public init(_ n: Int) { self.n = n }
    deinit { print("  thing \(n) is gone") }
}
public struct Box<T> {
    public var t: T
    public init(_ t: T) { self.t = t }
}

#if !OLD
#if LIBRARY
@_transparent public func who(_ what: String) { print("  library: \(what)") }
#else
@_transparent public func who(_ what: String) { print("  copy: \(what)") }
#endif
@backDeployed(before: iOS VERSION) public func plain(_ n: Int) -> Int { who("plain \(n)"); return n + 1 }
@backDeployed(before: iOS VERSION) public func nothing() { who("nothing") }
@backDeployed(before: iOS VERSION) public func same<T: Equatable>(_ a: T, _ b: T) -> (T, Bool) { who("same"); return (a, a == b) }
@backDeployed(before: iOS VERSION) public func pair(_ n: Int) -> (Int, String) { who("pair"); return (n, "a string that needs memory \(n)") }
@backDeployed(before: iOS VERSION) public func throwing(_ n: Int) throws -> String {
    who("throwing")
    if n > 5 { throw Oops() }
    return "no error, and long enough for memory \(n)"
}
extension Box {
    @backDeployed(before: iOS VERSION) public func with<U>(_ u: U) -> (T, U) { who("with"); return (t, u) }
    @backDeployed(before: iOS VERSION) public init(late t: T) { who("late"); self.init(t) }
}
extension Point {
    @backDeployed(before: iOS VERSION) public mutating func move(_ n: Int) { who("move"); x += n }
    @backDeployed(before: iOS VERSION) public static func make() -> Point { who("make"); return Point(x: 41) }
    @backDeployed(before: iOS VERSION) public var twice: Int { get { who("twice"); return x * 2 } }
}
extension Thing {
    @backDeployed(before: iOS VERSION) public final func me() -> Thing { who("me"); return self }
}
#endif
