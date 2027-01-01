public protocol P {}
public protocol P2 {}
public class C {}
public protocol Q { associatedtype A; associatedtype B }
public protocol Q2 { associatedtype A: Q; associatedtype N: Q2 }
public struct G<X> {}
public func g_AP<T: Q>(_ a: T) where T.A: P {}
public func g_AP2<T: Q>(_ a: T) where T.A: P & P2 {}
public func g_AP_BP<T: Q>(_ a: T) where T.A: P, T.B: P {}
public func g_BP_AP<T: Q>(_ a: T) where T.B: P, T.A: P {}
public func g_uAP<T, U: Q>(_ a: T, _ b: U) where U.A: P {}
public func g_vAP<T, U, V: Q>(_ a: T, _ b: U, _ c: V) where V.A: P {}
public func g_Aint<T: Q>(_ a: T) where T.A == Int {}
public func g_Aint_Bint<T: Q>(_ a: T) where T.A == Int, T.B == Int {}
public func g_uAint<T, U: Q>(_ a: T, _ b: U) where U.A == Int {}
public func g_A_eq_B<T: Q>(_ a: T) where T.A == T.B {}
public func g_A_eq_uA<T: Q, U: Q>(_ a: T, _ b: U) where T.A == U.A {}
public func g_A_eq_U<T: Q, U>(_ a: T, _ b: U) where T.A == U {}
public func g_U_eq_A<U, T: Q>(_ a: T, _ b: U) where T.A == U {}
public func g_A_any<T: Q>(_ a: T) where T.A: AnyObject {}
public func g_A_super<T: Q>(_ a: T) where T.A: C {}
public func g_uA_any<T, U: Q>(_ a: T, _ b: U) where U.A: AnyObject {}
public func g_uA_super<T, U: Q>(_ a: T, _ b: U) where U.A: C {}
public func g_AA_P<T: Q2>(_ a: T) where T.A.A: P {}
public func g_AA_int<T: Q2>(_ a: T) where T.A.A == Int {}
public func g_AA_any<T: Q2>(_ a: T) where T.A.A: AnyObject {}
public func g_AA_super<T: Q2>(_ a: T) where T.A.A: C {}
public func g_uAA_P<T, U: Q2>(_ a: T, _ b: U) where U.A.A: P {}
public func g_NNA_P<T: Q2>(_ a: T) where T.N.N.A: P {}
public func g_NNNA_A_int<T: Q2>(_ a: T) where T.N.N.A.A == Int {}
public func g_AG<T: Q, U>(_ a: T, _ b: U) where T.A == G<U> {}
public func g_AGA<T: Q, U: Q>(_ a: T, _ b: U) where T.A == G<U.A> {}
public func g_Aopt<T: Q>(_ a: T) where T.A == T.B? {}
public func g_Aarr<T: Q, U>(_ a: T, _ b: U) where T.A == [U] {}
public func g_Afn<T: Q, U>(_ a: T, _ b: U) where T.A == (U) -> Int {}
public func g_Atup<T: Q, U>(_ a: T, _ b: U) where T.A == (U, Int) {}
public func g_same_params<T: Q, U: Q>(_ a: T, _ b: U) where T.A: P, U.A: P, T.A == U.A {}
// subject already substituted because it appears in the parameter list
public func h_AP<T: Q>(_ a: T.A, _ t: T) where T.A: P {}
public func h_Aint_B<T: Q>(_ b: T.B, _ t: T) where T.A == Int, T.B: P {}
public func h_Aany<T: Q>(_ a: T.A, _ t: T) where T.A: AnyObject {}
public func h_Asuper<T: Q>(_ a: T.A, _ t: T) where T.A: C {}
public func h_A_eq_B<T: Q>(_ a: T.A, _ b: T.B, _ t: T) where T.A == T.B {}
public func h_AA<T: Q2>(_ a: T.A.A, _ t: T) where T.A.A: P {}
public func h_A_eq_uA<T: Q, U: Q>(_ a: T.A, _ t: T, _ u: U) where T.A == U.A {}
public func h_uA<T, U: Q>(_ a: U.A, _ t: T, _ u: U) where U.A: P {}
public func seqint<S: Sequence>(_ s: S) where S.Element == Int {}
public func seqP<S: Sequence>(_ s: S) where S.Element: P {}
public func seqret<S: Sequence>(_ s: S) -> S.Element where S.Element: P { fatalError() }
public func coll<S: Collection>(_ s: S) where S.Element == Int, S.Index == Int {}
public func collidx<S: Collection>(_ s: S) where S.Index: P {}
public func collsub<S: Collection>(_ s: S) where S.SubSequence == S {}
public func collsube<S: Collection>(_ s: S) where S.SubSequence.Element: P {}
public func collsubs<S: Collection>(_ s: S) where S.SubSequence: P {}
public func colliter<S: Collection>(_ s: S) where S.Iterator: P {}
public func collindices<S: Collection>(_ s: S) where S.Indices: P {}
public func prim<S: Sequence<Int>>(_ s: S) {}
public func some1(_ s: some Sequence<Int>) {}
public func some2(_ s: some P, _ t: some P2) {}
public func some3<T: P>(_ s: some P, _ t: T) {}
public func some4<T: P>(_ s: some Sequence<T>, _ t: T) {}
