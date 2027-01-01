import Foundation

public protocol PA<X> { associatedtype X; func getX() -> X }
public protocol PB<B, A> { associatedtype A; associatedtype B; func pair() -> (B, A) }
public protocol SubA: PA { func tag() -> String }
public protocol SubB: PB { func label() -> String }
public protocol SubY<Y>: PA { associatedtype Y; func getY() -> Y }
public protocol MySeq: Sequence { var seqName: String { get } }
public protocol P { func pv() -> Int }

public struct Box {
    public var c1: any PA<Int> & SubA
    public var c2: any SubA & PA<Int>
    public var c3: any PB<Int, String> & SubB
    public var c4: any SubY<String> & PA<Int>
    public var c5: any Sequence<Int> & MySeq
}

public class Holder {
    public var a: (any Actor & Hashable)? = nil
    public var b: (any Actor & Error)? = nil
    public var c: (any NSCopying & Sendable)? = nil
    public var d: (any NSCopying & P)? = nil
    public var e: (any NSObjectProtocol & P)? = nil
    public var f: (any Actor & P)? = nil
    public init() {}
}

public struct SHolder {
    public var a: (any Actor & Hashable)? = nil
    public var d: (any NSCopying & P)? = nil
}

public func genericType<T>(_ t: T.Type) -> Any.Type { (any PA<T> & SubA).self }
public func pairType<A, B>(_ a: A.Type, _ b: B.Type) -> Any.Type { (any PB<B, A> & SubB).self }
public func seqType<E>(_ e: E.Type) -> Any.Type { (any Sequence<E> & MySeq).self }
public func holderType() -> Any.Type { Holder.self }
public func sholderType() -> Any.Type { SHolder.self }
public func readBox(_ b: Box) -> String {
    "\(b.c1.getX()) \(b.c1.tag()) \(b.c3.pair().0) \(b.c3.pair().1) \(b.c3.label()) \(b.c4.getX()) \(b.c4.getY()) \(b.c5.seqName)"
}
public func takeA(_ x: any Actor & Hashable) -> Int { x.hashValue }
public func takeC(_ x: any NSCopying & P) -> Int { x.pv() }
public func takeD(_ x: any Actor & P) -> Int { x.pv() }
public func takeE(_ x: any NSObjectProtocol & P) -> Int { x.pv() }
