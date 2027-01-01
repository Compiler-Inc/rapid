public struct R1 { public var a: Int; var b: Int; public init(a: Int) { self.a = a; b = 1 }; public func f() {}; public mutating func g() {}; public var c: String { get { "" } set {} }; public consuming func h() {} }
@frozen public struct R2 { public var a: Int; public var s: String; public init(a: Int) { self.a = a; s = "" }; public func f() {}; public mutating func g() {} }
struct R3 { var a: Int; func f() {} }
public enum R4 { case a, b(String); public func f() {} }
@frozen public enum R5 { case a, b(R1) }
open class R6 { public init() {}; public init(a: Int) {}; open func f(_ x: R1) -> R1 { x }; public var v: Int = 1; public final func g() {}; open var w: String { get { "" } set {} } }
public protocol R7 { func f(_ x: R1) -> R1; var v: Int { get set }; init(z: Int) }
public func u1(_ x: R1, _ y: R2, _ z: R4, _ w: R5, _ c: R6) -> R1 { x }
func u2(_ x: R1, _ y: R2, _ z: R4, _ w: R5, _ c: R6) -> R1 { x }
@inlinable public func u3(_ x: R1, _ y: R2, _ c: R6) -> R1 { c.f(x) }
public func u4(_ f: (R1) -> R1, _ g: @escaping (R2) -> R4) {}
public struct R8<T> { public var t: T; public func f(_ x: T) {} }
@frozen public struct R9<T> { var t: Int; public func f() {} }
public func u5(_ x: R9<Int>, _ y: R8<Int>) {}
