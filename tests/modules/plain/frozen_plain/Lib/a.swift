@frozen public struct P: Equatable { public var x: Int; public var y: Double
  public init(x: Int, y: Double) { self.x = x; self.y = y }
  @inlinable public func sum() -> Double { Double(x) + y + helper() } }
@usableFromInline internal func helper() -> Double { 0.5 }
@frozen public enum Dir: Int, CaseIterable { case up, down; case left = 9 }
public struct Open { public var a = 1; public var b = "b"; public init() {} }
@inlinable public func twice<T>(_ t: T) -> [T] { [t, t] }
