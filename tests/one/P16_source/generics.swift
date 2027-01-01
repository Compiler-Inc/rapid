// Signatures, associated types, conformances and what need not be copyable.
public protocol P { associatedtype A; associatedtype B: P where B.A == A; func f(_ a: A) -> B; init(a: A); subscript(_ i: Int) -> A { get set }; static var s: A { get } }
public protocol Q: P, AnyObject { associatedtype D: Collection where D.Element == A; var d: D { get } }
public protocol Z { associatedtype A }
public protocol R<X, Y> { associatedtype X; associatedtype Y: Sequence; func r(x: X, y: Y.Element) async throws -> Self }
public protocol Leaf {}
protocol Inside { func f(_ x: Int); var v: Int { get set } }
fileprivate protocol Own { func f() }
extension P { public func d1(_ a: A) -> B.A { a }; func d2() {}; private func d3() {} }

extension P where A: Hashable, B.B == Self { public func d5(_ a: Set<A>) -> B.B.A { fatalError() } }
extension P where Self: AnyObject { public func d6() {} }
extension Sequence { public func sq() {}; public func sq2<T>(_ t: T) -> [T] where T == Element { [] } }
extension Sequence where Element: P, Element.A == Int { public func sq3() {} }
extension Collection where Self: MutableCollection, Index == Int { public func co() -> SubSequence { fatalError() } }

public func g1<T, U, V>(_ t: T, _ u: U, _ v: V) where T: P & Z, U: P, V == T.A {}
public func g2<T: P>(_ t: T) -> (T.A, T.B, T.B.B, T.B.B.B) { fatalError() }
public func g3<T: P & R>(_ t: T) -> (T.A, T.X) { fatalError() }
public func g4<T: Sequence, U: Sequence>(_ t: T, _ u: U) -> [T.Element: U.Element] where T.Element: Hashable, T.Element == U.Element { [:] }
public func g5<T: RangeReplaceableCollection>(_ t: T) -> T.SubSequence where T.SubSequence: BidirectionalCollection, T.Index == Int { fatalError() }
public func g6<T: BidirectionalCollection & MutableCollection>(_ t: T) -> (T.Index, T.SubSequence) { fatalError() }
public func g7<T: AnyObject, U: C0>(_ t: T, _ u: U) {}
public func g8<T>(_ t: T.Type, _ u: [T?]) -> T? where T: Leaf, T: Sendable { nil }
public func g9<T: Hashable, U: Collection<T>>(_ t: T, _ u: U) {}
public class C0 { public init() {} }

public struct G<T, U> {
  public init() {}
  public struct N<V> {
    public struct M { public func f<W>(_ t: T, _ u: U, _ v: V, _ w: W) where W: Hashable {}; public init<W>(_ w: W) {}; public init(plain: Int) {}
      public subscript<W: Z>(_ w: W) -> W.A? where W.A == T { nil }; public static func st() {}; public var self2: Self { self } }
    public enum E { case a(T), b(V, x: U), c }
    public class K { public var t: T?; public init() { t = nil }; public func m<X>(_ q: X) {} } } }
extension G where T: Equatable { public func e1() {}; public struct X { public func q() {} }; public struct XG<L> { public func q(_ l: L, _ t: T) {}; public init() {} } }
extension G where T == Int { public func e2() {}; public struct Y { public init() {}; public func f(_ y: Self) {} } }
extension G where T == U { public func e3() {} }
extension G where T == U, T == String { public func e3b() {} }
extension G where T: P, U == T.A { public func e4<V>(_ v: V) where V == T.B {} }
extension G where T: P, U: P, T.A == U.B { public func e5() {} }
extension G.N where V: Sequence, V.Element == T { public func n1() {}; public func n2<I: IteratorProtocol>(_ i: I) where I.Element == V.Element {} }
extension G.N.M { public func m0() {} }
extension G.N.M where T: AnyObject { public func m1() {} }
extension G.N.M where T: C0 { public func m2() {} }
extension G.N.M where T == String, U == String, V == String { public func m3() {}; public struct QQ { public init() {}; public func f(_ q: Self) {} } }
public struct One<T> { public init(_ t: T) {}; public struct In { public init() {}; public func f(_ t: T, _ s: Self) {} } }
extension One where T: Hashable { public func h() {}; public struct Ex { public func f(_ t: T, _ s: Self) {} } }
extension One where T == Int { public func i() {}; public struct Ey { public func f(_ s: Self) {} } }
public func uses(_ a: One<Int>.Ex, _ b: One<String>.In, _ c: One<Int>.Ey, _ d: G<Int, Bool>.N<String>.M, _ e: G<Int, Bool>.XG<Int>, _ f: G<Int, Bool>.Y) {}

public struct Conf<T> { public init() {} }
extension Conf: Equatable where T: Equatable { public static func == (a: Self, b: Self) -> Bool { true } }
extension Conf: Hashable where T: Hashable { public func hash(into h: inout Hasher) {} }
extension Conf: Leaf where T: Leaf & Hashable {}
extension Conf: Inside where T == Int { func f(_ x: Int) {}; var v: Int { get { 0 } set {} } }
extension Array: Leaf where Element: Leaf {}
extension Array: Z where Element: Z, Element.A == Int { public typealias A = Element }
extension Int: Leaf {}
public class Impl: Leaf, Z { public typealias A = Int; public init() {} }
struct Hid: Inside, Own { func f(_ x: Int) {}; var v: Int { get { 0 } set {} }; func f() {}; init() {} }
public struct PP: P { public typealias A = Int; public typealias B = PP; public func f(_ a: Int) -> PP { self }; public init(a: Int) {}; public subscript(_ i: Int) -> Int { get { 0 } set {} }; public static var s: Int { 0 } }
public func retro(_ a: Set<Conf<Int>>, _ b: [Conf<Int?>: Int], _ c: Set<Int?>) {}

public struct Nc: ~Copyable { public init() {}; public var x: Int = 0; deinit {}; public consuming func c() {}; public borrowing func b() {}; public struct I { public func f() {} } }
public struct Ng<T: ~Copyable>: ~Copyable { public init() {}; public func f<U: ~Copyable>(_ u: borrowing U) {}; public struct I<V: ~Copyable>: ~Copyable { public init() {}; public func g(_ v: borrowing V) {} }; public var p: Int { 0 } }
extension Ng: Copyable where T: Copyable {}
extension Ng { public func ec() {}; public struct Ei { public func z() {} } }
extension Ng where T: ~Copyable { public func enc() {}; public func enc2<W: ~Copyable>(_ w: consuming W) {}; public struct Ei2: ~Copyable { public func z() {} } }
extension Ng where T: Hashable { public func eh() {} }
public protocol Ncp: ~Copyable { func f(_ x: borrowing Self) }
extension Ncp where Self: ~Copyable { public func d() {} }
extension Ncp { public func d2() {} }
extension Nc: Ncp { public func f(_ x: borrowing Nc) {} }
public func nc1<T: Ncp & ~Copyable>(_ t: borrowing T) {}

public struct Pk<each T> { public init(_ v: repeat each T) {}; public func h<each U>(_ u: repeat (each T, each U)) {}; public struct In { public func z(_ x: Int) {} } }
public func pk1<each T, each U>(_ t: repeat each T, u: repeat each U) -> (repeat (each T, each U)) { fatalError() }
public func pk2<each T: Hashable>(_ t: repeat [each T]) -> (Int, repeat [each T]) { fatalError() }
public func pk3<each T, X>(_ f: (repeat each T) throws -> X) rethrows -> X { fatalError() }
public func pk4() -> Pk<Int, String, Pk< >> { fatalError() }
public struct Val<let N: Int, T> { public func f() {}; public func g<let M: Int>(_ x: Val<M, T>, _ y: Val<3, Int>, _ z: Val<-5, Int>, _ w: Val<0, Int>) {} }

extension One where T: P, T.B.A: Hashable { public func j() {}; public struct Ez { public func z(_ s: Self) {} } }
extension One where T: Sequence, T.Element: P, T.Element.A == Int { public func k() {} }
public protocol Pe { associatedtype Element }
public protocol Ae<Element> { associatedtype Element }
public protocol Be<Element>: Ae {}
public protocol Ce<Element>: Ae { associatedtype Element }
public func g0(_ a: any Collection<Int>, _ b: any Sequence<Int>) {}
public func g1<T>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>) {}
public func g2<T: Sequence>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>) {}
public func g3<T: Collection>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>) {}
public func g4<T: Sequence & Equatable>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>) {}
public func g5<T: Sequence>(_ t: T, _ a: T.Element, _ b: any Collection<T.Element>, _ c: any Sequence<T.Element>) {}
public func g6<T: Pe>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>) {}
public func g7<T: Pe>(_ t: T, _ a: any Collection<T.Element>, _ b: any Sequence<T.Element>) {}
public func g8<T: Pe & Sequence>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>, _ c: T.Element) {}
public func g9<T: Sequence>(_ t: T, _ a: any Ae<Int>, _ b: any Ce<Int>, _ c: any Be<Int>) {}
public func h1<T: Ce>(_ t: T, _ a: any Ae<Int>, _ b: any Ce<Int>, _ c: any Be<Int>) {}
public func h2<T, U: Sequence>(_ t: T, _ u: U, _ a: any Collection<U.Element>, _ b: any Sequence<U>) {}
public func h3<T: Equatable>(_ t: T, _ a: any Collection<Int>, _ b: any Sequence<Int>) {}
extension Collection { public func h4(_ a: any Collection<Int>, _ b: any Sequence<Int>, _ c: Element) {} }
extension Collection where Element == Int { public func h5(_ a: any Collection<Int>, _ b: any Sequence<Int>, _ c: Element) {} }
public struct Ge<T: Sequence> where T.Element == Int { public func h6(_ a: any Collection<Int>, _ b: any Sequence<Int>, _ c: any Collection<T>) {} }
public func h7(_ a: any Ae<Int>, _ b: any Ce<Int>, _ c: any Be<Int>) {}
extension Lay.N.M where T: AnyObject { public func m1() {} }
extension Lay.N where T: AnyObject { public func m2() {}; public struct W { public func m3() {} } }
extension Lay.N.Q where T: AnyObject, U: AnyObject { public func m4<V: AnyObject>(_ v: V) {} }
extension Lay where T == String { public struct S1 { public func m5() {} } }
extension Lay.N.Q where T == String, U == T { public init(a: Int) {} }
extension Lay.N.Q where T == U { public func m6(_ t: T, _ u: U) {} }
extension Lay.N.Q where T == [U] { public func m7(_ t: T, _ u: U) {} }
extension Lay.N.Q where T: Collection, U: Collection, T.Element == U.Element { public func m8(_ t: T.Element, _ u: U.Element) {} }
extension Lay.N.Q where T: Collection, U: Collection, T.Element == U.Element, U.Index == Int { public func m9(_ t: T.Index, _ u: U.Index) {} }
public struct Lay<T> { public struct N { public struct M {}; public struct Q<U> {} } }
