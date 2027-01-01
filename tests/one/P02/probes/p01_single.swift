public protocol P {}
public protocol P2 {}
public protocol K: AnyObject {}
public class C {}
public class GC<X> {}
public func f_none<T>(_ a: T) {}
public func f_two<T, U>(_ a: T, _ b: U) {}
public func f_three<T, U, V>(_ a: T, _ b: U, _ c: V) {}
public func f_P<T: P>(_ a: T) {}
public func f_P_P2<T: P & P2>(_ a: T) {}
public func f_P2_P<T: P2 & P>(_ a: T) {}
public func f_P_dup<T: P>(_ a: T) where T: P {}
public func f_u_P<T, U: P>(_ a: T, _ b: U) {}
public func f_v_P<T, U, V: P>(_ a: T, _ b: U, _ c: V) {}
public func f_K<T: K>(_ a: T) {}
public func f_any<T: AnyObject>(_ a: T) {}
public func f_u_any<T, U: AnyObject>(_ a: T, _ b: U) {}
public func f_super<T: C>(_ a: T) {}
public func f_u_super<T, U: C>(_ a: T, _ b: U) {}
public func f_superG<T, U: GC<T>>(_ a: T, _ b: U) {}
public func f_superP<T: C & P>(_ a: T) {}
public func f_anyP<T: AnyObject & P>(_ a: T) {}
public func f_hash<T: Hashable>(_ a: T) {}
public func f_eq<T: Equatable>(_ a: T) {}
public func f_eqcomp<T: Comparable & Equatable>(_ a: T) {}
public func f_err<T: Error>(_ a: T) {}
public func f_send<T: Sendable>(_ a: T) {}
public func f_sendP<T: Sendable & P>(_ a: T) {}
public func f_stdP<T: P & Hashable>(_ a: T) {}
public func f_seq<T: Sequence>(_ a: T) {}
public func f_all3<A: P, B: P, D: P>(_ a: A, _ b: B, _ c: D) {}
public func f_mix<A: P2, B: P, D: P & P2>(_ a: A, _ b: B, _ c: D) {}
public func f_cod<T: Codable>(_ a: T) {}
public func f_nocopy<T: ~Copyable>(_ a: borrowing T) {}
public func f_noesc<T: ~Escapable>(_ a: borrowing T) {}
public func f_noboth<T: ~Copyable & ~Escapable>(_ a: borrowing T) {}
public func f_nocopyP<T: ~Copyable>(_ a: borrowing T) where T: P3 {}
public protocol P3: ~Copyable {}
public func f_nocopy2<T: ~Copyable, U: ~Copyable>(_ a: borrowing T, _ b: borrowing U) {}
public func f_nocopyU<T, U: ~Copyable>(_ a: borrowing T, _ b: borrowing U) {}
