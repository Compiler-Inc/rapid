public protocol A { var v: Int { get }; var w: Int { get set }; func f(_ x: Int); func g() throws; init(); init(a: Int); subscript(i: Int) -> Int { get }; associatedtype T; associatedtype U: A; func h(_ t: T); func k<X>(_ x: X); static func s(); static func + (a: Self, b: Self) -> Self; func l(a: Int) }
public protocol B: A { var v: Int { get set }; func f(_ x: String); func g(); init(); init?(a: Int); subscript(i: Int) -> Int { get set }; associatedtype T: Sequence; associatedtype U; func h(_ t: T); func k<Y>(_ x: Y); static func s(); static func + (a: Self, b: Self) -> Self; func l(b: Int); func self1() -> Self }
public protocol C { func f(_ x: Int); associatedtype T }
public protocol D: B, C { func f(_ x: Int); associatedtype T = Int; func self1() -> Self; func k<Y: Equatable>(_ x: Y); @_nonoverride static func s() }
public protocol Df { associatedtype T = Int; associatedtype V; func a(); func b(); var c: Int { get set }; func d() }
extension Df { public func a() {}; public var c: Int { get { 1 } set {} } }
extension Df where T == Int { public func d() {} }
public protocol Pack { func p<each Q>(_ q: repeat each Q); associatedtype E: Error = Never; func t() throws(E); mutating func m() async; var r: Self { get } }
public protocol Dep where X.Element: Equatable, X == Y.Z { associatedtype X: Sequence; associatedtype Y: Dep2 }
public protocol Dep2 { associatedtype Z; associatedtype AA: Dep2 where AA.Z == Z }
public class SupK {}
public protocol Cls: SupK { func a() }
public protocol Any1: AnyObject { associatedtype K1: SupK; func a() }
public protocol Rq<Element> { associatedtype Element; associatedtype Other where Other == [Element] }
