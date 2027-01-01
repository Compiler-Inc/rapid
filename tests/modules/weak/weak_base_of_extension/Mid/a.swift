import Base
public protocol P { func p() -> Int }
extension S { public func m() -> Int { 2 }; public static var many: Int { 3 } }
extension S: P { public func p() -> Int { 4 } }
public final class Own: Q { public init() {}; public func q() -> Int { 5 } }
public func ask(_ x: any P) -> Int { x.p() }
