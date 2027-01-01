public protocol Unit { var amount: Int { get } }
public func == <T: Unit>(a: T, b: T) -> Bool { a.amount == b.amount }
public struct Meter: Unit { public var amount: Int; public init(_ a: Int) { amount = a } }
public struct Plain: Equatable { public var x: Int; public init(_ x: Int) { self.x = x } }
