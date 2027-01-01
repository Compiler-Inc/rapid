public enum Sp { public protocol Ne { associatedtype T; func f(_ t: T) } ; public struct In { public protocol De: Ne { func g() } } }
public class Kp { public func kf() {} }
public protocol A1<X>: AnyObject { associatedtype X: Hashable & Sendable = Int; var g: X { get async throws }; static var s: X { get set }; subscript<U>(u: U) -> X where U: Hashable { get }; init<V: Sequence>(v: V) where V.Element == X }
public protocol A2: A1 where X == String { var g: String { get async } }
public protocol A3: A1 where X: Comparable { associatedtype Y: A1 where Y.X == X; associatedtype Z: Collection where Z.Element: A2 }
public protocol A4: A3, A2 { associatedtype Y }
public protocol A5: Kp { func kf2() }
public protocol A6: A5 { }
public protocol A7: Sendable { func f() }
public protocol A8: Codable, Hashable, CustomStringConvertible { }
public protocol A9: Error, CaseIterable { }
public protocol B1: Collection { associatedtype Element; var count2: Int { get } }
public protocol B2 { associatedtype Q: B2; associatedtype R: B2 where R.Q == Q, R.R.Q == Q }
public protocol B3: B2 where Q: B3, R == Q {}
public protocol B4 { mutating func m(); consuming func c(); borrowing func b(); func x(_ a: inout Int, _ b: consuming Kp, c: Int...) ; func opt() -> Self?; func arr(_ s: [Self]); static func st() -> Self }
public protocol B5: B4 { func m(); func c(); func b(); func opt() -> Self; }
public protocol B6 { var a: Int { get }; var b: Int { get }; var a2: Int { get set } }
public protocol B7: B6 { var a: Int { get set }; var b: Int { get }; var a2: Int { get set } }
public protocol B8: B7 { var a: Int { get set }; var a2: Int { get set } }
public protocol Em {}
public protocol Em2: Em {}
public protocol Em3: Em2, Em { associatedtype `Type2`; associatedtype T where T: Em, T: Em2 }
