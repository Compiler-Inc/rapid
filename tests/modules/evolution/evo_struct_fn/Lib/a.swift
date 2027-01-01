public struct V { public var x: Int; public init(x: Int) { self.x = x } }
public func bump(_ v: V) -> V { V(x: v.x + 1) }
public func value(_ v: V) -> Int { v.x }
