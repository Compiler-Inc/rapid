public protocol PA<X> { associatedtype X }
public protocol PB<X, Y>: PA { associatedtype Y }
public protocol PC {}
public protocol PD<X>: AnyObject { associatedtype X }
public protocol PF<W>: PA { associatedtype W: PC }
public protocol PR<X>: PA { associatedtype X }
public protocol PT<X>: PR {}
public protocol PY<B, A> { associatedtype A; associatedtype B }
public protocol PQ<Q> { associatedtype Q }
public protocol AQ<Z> { associatedtype Z }
public protocol P3<X, Y, Z> { associatedtype X; associatedtype Y; associatedtype Z }
public protocol PG<X>: Error { associatedtype X }
public protocol D1<X> { associatedtype X }
public protocol D2 { associatedtype X }
public protocol D3<X>: D2, D1 {}
public protocol A0<X>: D1 { associatedtype X }
public protocol SubA: PA {}
public protocol SubY: PY {}
public protocol SubZ<Z>: PA { associatedtype Z }
public protocol MySeq: Sequence {}
public struct S {}
public struct S2: PC {}
public struct Box<T> {}
public enum N { public protocol NP<X> { associatedtype X } }
open class C {}
open class G<T> {}
open class G2<A, B> {}
open class GO<T: AnyObject> {}
public class OutC<T> { open class In {} }

@frozen public struct Cases {
    public var a01: any PA<Int>
    public var a02: any PB<Int, S>
    public var a03: any PB<Int, String> & PC
    public var a04: any PC & PA<Int>
    public var a05: (any PA<S>).Type
    public var a06: any PA<S>.Type
    public var a07: any Sequence<Int>
    public var a08: any AnyObject & PA<Int>
    public var a09: any PD<Int>
    public var a10: any C & PA<Int>
    public var a11: any G<S> & PA<Int>
    public var a12: any PF<S2>
    public var a13: any Collection<Int>
    public var a14: any PA<any PA<Int>>
    public var a15: any PA<Int> & Sendable
    public var a16: (any PA<Int>).Type.Type
    public var a18: [any PA<[Int]>]
    public var a19: (any PA<(Int, S)>) -> Void
    public var a20: any Identifiable<Int>
    public var a21: any RawRepresentable<Int>
    public var a22: any PY<Int, S>
    public var a23: any PA<Int> & PQ<S>
    public var a24: any PA<Int> & AQ<S>
    public var a25: any PA<Int> & AnyObject & PC
    public var a26: any G2<S, Int> & PA<Int>
    public var a27: any Error & PA<Int>
    public var a28: (any Error & PA<Int>).Type
    public var a29: any P3<Int, S, Int>
    public var a30: any PC & P3<Int, S, Int>
    public var a31: any PB<Int, Int> & PA
    public var a32: any PR<Int>
    public var a33: any PT<Int>
    public var a34: any GO<C> & PA<Int>
    public var a35: any N.NP<Int>
    public var a36: any G<S> & PC & PA<Int>
    public var a37: any OutC<Int>.In & PA<Int>
    public var a38: (any PA<S>, any PA<S>)
    public var a39: (any PA<S>, S, S)
    public var a40: ((any PA<S>).Type, any PA<S>.Type)
    public var a41: any D3<Int>
    public var a42: any A0<Int>
    public var a43: (any PA<Box<S>>, Box<S>, any PC)
    public var a44: (any PC, any PC & PA<S>, any PA<S>)
    public var a45: any IteratorProtocol<Int>
    public var a46: any PG<Int>
    public var a47: any PG<S>.Type
    public var a48: any (AnyObject & PA<Int>).Type
    public var a49: any (G<S> & PA<Int>).Type
    public var a50: any BidirectionalCollection<S>
    public var a52: any PA<any PC>
    public var a53: Box<any PA<Int>>?
    public var a54: any SetAlgebra<Int>
    public var a55: any PA<@Sendable (Int) -> Void>
    public var a56: any PA<Int>.Type.Type
    public var a57: any PA<Int> & SubA
    public var a58: any SubA & PA<Int>
    public var a59: any PY<Int, S> & SubY
    public var a60: any Sequence<Int> & MySeq
    public var a61: any SubZ<S> & PA<Int>
}

@frozen public struct Open<T> {
    public var b01: any PA<T>
    public var b02: any PB<Int, [T]>
    public var b03: any PA<T>.Type
    public var b04: any PB<T, T>
    public var b05: any G<T> & PA<[T]>
    public var b06: (any PA<T>, any PA<Box<T>>, T)
    public var b07: any PY<T, Int>
    public var b08: any Sequence<T?>
    public var b09: any PA<T> & SubA
    public var b10: any PY<T, Int> & SubY
    public var b11: any Sequence<T> & MySeq
}

public func n01(_: any PT<Int>, _: any PR<Int>, _: any PA<Int>) {}
public func n02(_: any D3<Int>, _: any A0<Int>) {}
public func n03(_: any RangeReplaceableCollection<Int>, _: any Collection<Int>, _: any Sequence<Int>) {}
public func n04(_: any BidirectionalCollection<Int>, _: any RandomAccessCollection<Int>, _: any MutableCollection<Int>) {}
public func n05(_: any SetAlgebra<Int>, _: any Strideable<Int>, _: any RangeExpression<Int>) {}
public func n06<T: PA>(_: any PQ<T.X>, _: any PA<T.X>, _: any PQ<T>) {}
public func n07<T: PA & PQ>(_: any PB<T, T.X>) {}
public func n08<T: Collection>(_: T, _: any Collection<T.Element>) {}
public func n09(_: any PY<Int, S>, _: any G<S> & PA<Int>) {}
public func n10<T: PR>(_: T, _: any PR<T.X>) {}
public func n11<T: PR>(_: T, _: any PA<Int>, _: T.X) {}
public func n12<T: PR & PQ>(_: T, _: any PR<T.X>) {}
public func n13<T: Collection>(_: T, _: any Sequence<T.Element>) {}
public func n14<T: Collection>(_: T, _: any Collection<Int>, _: T.Element) {}
public func n15<T>(_: T, _: any PR<Int>, _: any PA<Int>) {}
