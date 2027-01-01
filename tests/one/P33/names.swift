// Types in extensions, whose names say what the extension asks for beyond the type itself.
// get.sh writes the stock compiler's names of these declarations to names.txt.
public protocol P9 { associatedtype E }
public protocol Q9 { associatedtype E }
public protocol R9: P9 { associatedtype F: P9 }
public protocol Marked {}
public protocol Other {}
public protocol Bound: AnyObject {}
open class Base { public init() {} }
open class Derived: Base {}
public class GBase<T> { public init() {} }

// One parameter, nothing said about it.
public struct G<T> {}
extension G { public struct Plain {}; public struct PlainOf<U> {} }
extension G where T: Hashable {
    public struct Con {}
    public enum ConE { case a }
    public class ConC { public class Deep { public struct Deeper {} } }
    public struct ConOf<U> { public struct In {} }
    public struct ConOfReq<U: Marked> { public struct In<V: Other> {} }
    public func con() {}
    public func conOf<U>(_ u: U) {}
    public func conReq<U: Marked>(_ u: U) {}
    public func conWhere() where T: Marked {}
    public func conBoth<U>(_ u: U) where U: P9, U.E == T {}
}
extension G where T == Int { public struct Same {}; public struct SameOf<U> {}; public func same() {} }
extension G where T: Base { public struct Sup {}; public func sup() {} }
extension G where T: AnyObject { public struct Obj {}; public func obj() {} }
extension G where T: Marked, T: Other { public struct Two {} }
extension G where T: P9, T.E == Int { public struct MemberSame {}; public func memberSame() {} }
extension G where T: P9, T.E: Marked { public struct MemberCon {}; public func memberCon() {} }
extension G where T: P9, T.E: Base { public struct MemberSup {} }
extension G where T: P9, T.E: AnyObject { public struct MemberObj {} }
extension G where T: P9, T: Q9 { public struct TwoE {} }
extension G where T: R9, T.F.E == Int { public struct DeepSame {} }
extension G where T: R9, T.F: Marked, T.F.E: Marked { public struct DeepCon {} }
extension G where T: Bound { public struct Bnd {} }
extension G where T == [Int] { public struct SameArray {} }

public protocol S9: P9 { associatedtype G: R9 where G.F: Marked, G.E == E }
extension G where T: S9, T.G.F.E == Int { public struct Deeper2 {}; public func deeper2() {} }
extension G where T: S9, T.G.F.E: Marked, T.G.E: Other { public struct Deeper3 {}; public func deeper3() {} }
extension G where T: Sequence, T.Element: Sequence, T.Element.Element == Int { public struct Seq2 {}; public func seq2() {} }
extension G where T: Collection, T.Element: P9, T.Element.E: Hashable { public struct Col {}; public func col() {} }
extension G where T: P9, T.E: P9 & Q9, T.E.E: Marked { public struct Both {}; public func both() {} }

// One parameter with a requirement.
public struct C1<T: Comparable> {}
extension C1 { public struct Plain {} }
extension C1 where T == Int { public struct In {}; public func f() {} }
extension C1 where T: BinaryInteger { public struct Bi {}; public func g() {} }
extension C1 where T: Marked { public struct Ma {}; public struct MaOf<U: Marked> {} }
extension C1 where T: Base { public struct Su {} }
public struct CB<T: Base> {}
extension CB where T: Derived { public struct De {}; public func f() {} }
extension CB where T == Derived { public struct Eq {} }
extension CB where T: Marked { public struct Ma {} }
public struct CO<T: AnyObject> {}
extension CO where T: Base { public struct Su {} }
extension CO where T: Bound { public struct Bo {} }
public struct CP<T: P9> {}
extension CP where T.E == Int { public struct Eq {}; public func f() {} }
extension CP where T.E: Marked { public struct Ma {} }
extension CP where T: R9 { public struct Re {} }
extension CP where T: R9, T.E == T.F.E { public struct Chain {} }

// Several parameters: before and after the type's own requirements.
public struct D1<A, B: Hashable> {}
extension D1 where A: Equatable { public struct Ae {}; public struct AeOf<C> {}; public func f() {} }
extension D1 where A == Int { public struct Ai {} }
extension D1 where A: Base { public struct Ab {} }
extension D1 where B: Marked { public struct Bm {}; public func whereA() where A: Marked {}; public func whereB<C>(_ c: C) where B: Other {} }
extension D1 where B == Int { public struct Bi {} }
extension D1 where A: Marked, B: Marked { public struct Abm {} }
extension D1 where A == B { public struct Aa {}; public func g() {} }
public struct D2<A: Hashable, B> {}
extension D2 where B: Equatable { public struct Be {}; public func f() {} }
extension D2 where A: Marked { public struct Am {} }
extension D2 where A == Int, B == Int { public struct Ii {} }
public struct H<T, U> {}
extension H where T: Hashable { public struct HC {}; public func f() {} }
extension H where T == U { public struct Eq {} }
extension H where T == U, T: Hashable { public struct EqH {} }
extension H where U: Sequence, U.Element == Int { public struct Ex2<W> { public struct In {} }; public func f<W>(_ w: W) {} }
extension H where U: P9, U.E == Int { public struct Ex3<W> {} }
extension H where U: P9, U.E == T { public struct MemberParam {}; public func h() {} }
extension H where T: P9, U: P9, U.E == T.E { public struct Members {}; public struct MembersOf<W> {}; public func g() {} }
extension H where T: P9, U: P9, U.E == T.E, T.E: Hashable { public struct MembersH {} }
extension H where T: P9, U: P9, T.E: Marked, U.E: Marked { public struct MembersC {} }
extension H { public func whereT() where T: Hashable {}; public func whereE() where T: P9, U: P9, U.E == T.E {} }
extension H where T: R9, U: P9, T.F == U.E, T.F.E: Marked { public struct Joined {}; public func joined() {} }
extension H where T: P9, U: Collection, U.Element == T.E, T.E: Hashable { public struct ColE {}; public func colE() {} }
extension H where T: GBase<U> { public struct SupG {} }
public struct HM<T: P9, U: P9> where T.E == U.E {}
extension HM { public struct Plain {} }
extension HM where T.E == Int { public struct I {} }
extension HM where T.E: Marked { public struct M {} }
extension HM where T: Marked { public struct TM {} }
extension HM where U: Marked { public struct UM {} }

// Nested types and their extensions.
public struct O1<T> { public struct N {}; public struct NG<U> {}; public struct NR<U: Hashable> {} }
extension O1.N { public struct Plain {} }
extension O1.N where T: Hashable { public struct Con {}; public func f() {} }
extension O1.NG where T: Hashable { public struct ConT {}; public func f() {} }
extension O1.NG where U: Hashable { public struct ConU {}; public struct ConUV<V> {} }
extension O1.NG where T == U { public struct Eq {} }
extension O1.NR where T: Hashable { public struct ConT {} }
extension O1.NR where U == Int { public struct Int1 {} }
extension O1.NR where T == Int, U: Marked { public struct Mix {} }
extension G.Con where T: Marked { public struct More {}; public func more() {} }
extension G.Con { public struct Same2 {} }
extension G.ConOf where U: Hashable { public struct More {} }
extension G.ConC.Deep where T == String { public struct Str {} }
extension C1.Bi where T: FixedWidthInteger { public struct Fix {} }
extension D1.Ae where A: Hashable { public struct Hash {} }

// Parameters that need not be copyable.
public struct NC<T: ~Copyable>: ~Copyable {}
extension NC { public struct Cop {}; public func cop() {} }
extension NC where T: Hashable { public struct ConCop {}; public func conCop() {} }
extension NC where T: ~Copyable { public struct Non {}; public struct NonOf<U> {}; public func non() {} }
extension NC where T: ~Copyable { public func nonOf<U: Marked>(_ u: U) {} }
extension NC where T == Int { public struct IntCop {} }
public struct NE<T: ~Copyable & ~Escapable, U>: ~Copyable {}
extension NE where U: Hashable { public struct ConU {}; public func conU() {} }
extension NE where T: ~Copyable, U: Hashable { public struct ConUN {}; public func conUN() {} }
extension NE where T: ~Copyable & ~Escapable { public struct NonE {} }

// Extensions of types of another module.
extension Array { public struct APlain {} }
extension Array where Element: Hashable { public struct ACon {}; public func aCon() {} }
extension Array where Element == Int { public struct ASame {} }
extension Dictionary where Value: Hashable { public struct DVal {}; public func dVal() {} }
extension Dictionary where Key == String { public struct DKey {} }
extension Dictionary where Key: Marked { public struct DMark {} }
extension Set where Element: Comparable { public struct SCom {} }
extension Optional where Wrapped: P9, Wrapped.E == Int { public struct OMem {} }
extension Range where Bound == Int { public struct RInt {} }
extension Range where Bound: Strideable, Bound.Stride: SignedInteger { public struct RStr {} }

// Packs and values.
public struct Va<each T> {}
extension Va where repeat each T: Hashable { public struct Con {}; public func f() {} }
public struct Vn<let n: Int, T> {}
extension Vn where T: Hashable { public struct Con {}; public func f() {} }
extension Vn where n == 4 { public struct Four {} }
public class CVa<each T> {}
public func v1<each T>(_ o: Va<repeat each T>) {}
public func v2<each T>(_ o: inout Va<repeat each T>) {}
public func v3<each T>(_ o: CVa<repeat each T>) {}
public func v4<each T>(_ o: Va<Int, repeat each T>) {}
public func v5<each T>(_ o: Va<repeat [each T]>) {}
public func v6<each T>(_ o: Va<(repeat each T)>) {}

// Function types.
public struct Box<T> {}
public class K {}
public func s1() -> Box<(__shared K) -> Void> { Box() }
public func s2() -> Box<(K) -> Void> { Box() }
public func s3() -> Box<(__owned K) -> Void> { Box() }
public func s4() -> Box<(__shared K, inout Int) -> K> { Box() }
