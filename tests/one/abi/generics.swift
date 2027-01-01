// Emit IR at both optimization levels. Keep requirements live via dynamic dispatch.
public protocol Alpha { static func read() -> Int }
public protocol Beta { static func count() -> Int }
public protocol Derived: Alpha {}
public protocol Source { associatedtype Item }
public protocol Reader { func fetch<V: Beta>(_ value: V) -> Int }

public func freeTypes<T, U>(_ u: U, _ t: T) {}
@inline(never)
public func reordered<T: Beta & Alpha, U: Alpha>(_ u: U, _ t: T, _ tag: Int) -> Int {
    T.read() &+ T.count() &+ U.read() &+ tag
}
public func forward<A: Alpha, B: Alpha & Beta>(_ a: A, _ b: B) -> Int {
    reordered(a, b, 7)
}
public func markers<T: Sendable>(_ t: T) -> T { t }
public func inherited<T: Derived & Alpha>(_ t: T) -> Int { T.read() }
public func metatype<T: Alpha>(_ type: T.Type) -> Int { type.read() }
public func associated<T: Source, U: Beta>(_ t: T, _ u: U) -> Int where T.Item: Alpha {
    T.Item.read() &+ U.count()
}
public func equated<T: Source, U: Alpha>(_ t: T, _ u: U) -> Int where T.Item == U {
    T.Item.read()
}

public struct Cell<T: Alpha>: Reader {
    public let value: T
    public func fetch<V: Beta>(_ value: V) -> Int { T.read() &+ V.count() }
    public static func inspect() -> Int { T.read() }
}
extension Cell where T: Beta {
    public func constrained() -> Int { T.read() &+ T.count() }
}
public func dispatch<T: Reader, U: Beta>(_ t: T, _ u: U) -> Int { t.fetch(u) }

public class Node<T: Alpha> {
    public func nodeMethod<V: Beta>(_ value: V) -> Int { T.read() &+ V.count() }
}
public class Branch<V: Beta, U: Alpha>: Node<U> {}
public func fromBranch<V: Beta, U: Alpha>(_ node: Branch<V, U>) -> Int {
    V.count() &+ U.read()
}
public func fromNode<T: Alpha>(_ node: Node<T>) -> Int { T.read() }
public func extra<T: Alpha & Beta>(_ node: Node<T>) -> Int { T.count() }
public func fromType<T: Alpha>(_ node: Node<T>.Type) -> Int { T.read() }
public func fromCell<T: Alpha>(_ cell: Cell<T>) -> Int { T.read() }

public func plainPack<each E>(_ items: repeat each E) {}
public func mixedPack<T: Beta, each E: Alpha>(_ tag: T, _ items: repeat each E) -> Int {
    T.count()
}
public func pairedPack<each E: Alpha, each F: Beta>(_ items: repeat (each E, each F)) {}
public struct Width<let N: Int> { public let offset: Int }
public func valueFirst<let N: Int, T: Alpha>(_ w: Width<N>, _ t: T) -> Int {
    N &+ w.offset &+ T.read()
}
public func valueLast<T: Alpha, let N: Int>(_ w: Width<N>, _ t: T) -> Int {
    N &+ w.offset &+ T.read()
}
public func inoutNode<T: Alpha>(_ node: inout Node<T>) -> Int { T.read() &+ 1 }
public func objectOnly<T: AnyObject & Alpha>(_ object: T) -> Int { T.read() }
public func optionalNode<T: Alpha>(_ object: Node<T>?) -> Int { T.read() }
public func separatePacks<each E: Alpha, each F: Beta>(
    _ first: repeat each E, rest: repeat each F
) {}
