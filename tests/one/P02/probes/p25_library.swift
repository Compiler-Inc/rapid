// What the standard library has: a type that is made of the one it belongs to, and protocols that speak of their Self.
public protocol Iter { associatedtype Element }
public protocol Seq { associatedtype Element where Element == Iterator.Element; associatedtype Iterator: Iter }
public protocol Coll: Seq {
    associatedtype Index: Equatable
    associatedtype Iterator = IndexIter<Self>
    associatedtype Sub: Coll where Element == Sub.Element, Index == Sub.Index, Sub == Sub.Sub
}
public protocol Bidi: Coll where Sub: Bidi {}
public struct IndexIter<Elements: Coll>: Iter { public typealias Element = Elements.Element }
public protocol Cases { associatedtype All: Coll where Self == All.Element }
public protocol CasesTurned { associatedtype All: Coll where All.Element == Self }
public protocol MoreCases: Cases, CasesTurned { associatedtype Other: Coll where Self == Other.Element }

public func iterates<C: Coll>(_: C) where C.Iterator == IndexIter<C> {}
public func iterates2<C>(_: C) where C.Iterator == IndexIter<C>, C: Coll {}
public func iterates3<C: Coll>(_: C) where C.Iterator == IndexIter<C>, C.Element: Hashable {}
public func iterates4<C: Bidi>(_: C) where C.Iterator == IndexIter<C>, C.Sub.Iterator == IndexIter<C.Sub> {}
public func iterates5<C: Coll>(_: C) where C.Sub == C, C.Iterator == IndexIter<C> {}
public func iterates6<C: Coll>(_: C) where C.Iterator == IndexIter<C.Sub> {}
public func iterates7<C: Coll, D: Coll>(_: C, _: D) where C.Iterator == IndexIter<D>, D.Element == Int {}
public func cases<T: Cases>(_: T) {}
public func cases2<T: Cases>(_: T) where T.All == [T] {}
public func cases3<T: MoreCases>(_: T) where T.All == T.Other {}
public func cases4<T: CasesTurned & Cases>(_: T) {}
extension Array: Seq { public typealias Iterator = IndexIter<Array<Element>> }
extension Array: Coll { public typealias Sub = ArraySlice<Element> }
extension ArraySlice: Seq { public typealias Iterator = IndexIter<ArraySlice<Element>> }
extension ArraySlice: Coll { public typealias Sub = ArraySlice<Element> }
