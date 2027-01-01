// Conditional conformances and `some` results. Half of what asks for them is in use/run_opaque.swift: only another file
// goes through the record of an opaque type.
public protocol P { func p() -> Int }
public protocol P2: P { func q() -> Int }
public protocol A { associatedtype T: P; func make() -> T }
public protocol V { associatedtype Body: V; var body: Body { get }; var depth: Int { get } }
public protocol Holds { associatedtype E; associatedtype L: A where L.T: P2; func one() -> E; func list() -> L }
public struct S: P2 { public var v: Int; public func p() -> Int { v }; public func q() -> Int { v * 2 } }
public struct Box<T> { public var v: T }
extension Box: P where T: P { public func p() -> Int { 100 + v.p() } }
extension Box: P2 where T: P2 { public func q() -> Int { 200 + v.q() } }
extension Box: Equatable where T: Equatable { public static func == (a: Box<T>, b: Box<T>) -> Bool { a.v == b.v } }
extension Box: Hashable where T: Hashable { public func hash(into h: inout Hasher) { h.combine(v) } }
public struct Two<T, U> { public var t: T; public var u: U }
extension Two: P where T == Int, U: P { public func p() -> Int { t + u.p() } }
open class Node<T>: P { public init() {}; open func p() -> Int { 4 } }
public final class Leafy<T: P>: Node<T>, A { public var t: T; public init(_ t: T) { self.t = t }; public func make() -> Box<T> { Box(v: t) } }
extension Array: P where Element: P { public func p() -> Int { reduce(0) { $0 + $1.p() } } }
public struct Gives<T: P>: A { public var v: T; public func make() -> Box<[T]> { Box(v: [v, v]) } }
public struct Keeps<T: P2>: Holds { public var v: T; public func one() -> T { v }; public func list() -> Second<T> { Second(v: v) } }
public struct Second<T: P2>: A { public var v: T; public func make() -> Box<T> { Box(v: v) } }
extension Never: V { public var body: Never { fatalError() }; public var depth: Int { 0 } }
public struct Text: V { public var body: Never { fatalError() }; public var depth: Int { 1 } }
public struct Pad<C: V>: V { public var c: C; public var body: C { c }; public var depth: Int { 1 + c.depth } }
public struct Screen: V { public var body: some V { Pad(c: Text()) }; public var depth: Int { 10 } } // = M.Pad<M.Text>
public struct Row<C: V>: V { public var c: C; public var body: some V { Pad(c: Pad(c: c)) }; public var depth: Int { 20 } } // = M.Pad<M.Pad<$0_0>>
struct Inner: A { func make() -> some P { Box(v: S(v: 7)) } } // = M.Box<M.S>
private struct Hidden: A { func make() -> some P { S(v: 8) } } // = M.S
public func plain() -> some P2 { S(v: 30) } // = M.S
public func boxed<T: P2>(_ x: T) -> some P2 { Box(v: x) } // = M.Box<$0_0>
public func pair<T: P>(_ x: T) -> (some P, some P2) { ([x], S(v: 1)) } // = Swift.Array<$0_0>, M.S
public func makes<T: P>(_ x: T) -> some A { Gives(v: x) } // = M.Gives<$0_0>
public func same<T: Hashable>(_ x: T) -> some Hashable { Box(v: x) } // = M.Box<$0_0>
public func deep<T: A>(_ x: T) -> some P where T.T: P2 { x.make() } // = $0_0.[M.A]T
extension Box { public func again() -> some Any { Two(t: v, u: 5) } } // = M.Two<$0_0, Swift.Int>
extension Box where T: P { public var twice: some P { Box<Box<T>>(v: self) } } // = M.Box<M.Box<$0_0>>
extension Box { public func with<U: P>(_ u: U) -> some P { Two(t: 3, u: u) } } // = M.Two<Swift.Int, $1_0>
extension Array where Element: P { public subscript(some i: Int) -> some P { self[i] } } // = $0_0

@inline(never) func hide<T>(_ x: T) -> Any { x }
@inline(never) func made<T: A>(_ x: T) -> String { "\(T.T.self) \(x.make().p())" }
@inline(never) func held<T: Holds>(_ x: T) -> Int { x.list().make().q() }
@inline(never) func depth<T: V>(_ x: T, _ n: Int) -> String { n == 0 ? "\(T.self) \(x.depth)" : depth(x.body, n - 1) }
@inline(never) func asked(_ x: Any) -> String {
    "\((x as? any P)?.p() ?? -1) \((x as? any P2)?.q() ?? -1) \((x as? any A).map { made($0) } ?? "-") \((x as? AnyHashable) != nil)"
}
@inline(never) func here() {
    for x in [hide(Box(v: S(v: 1))), hide(Box(v: 1)), hide(Box(v: Box(v: S(v: 2)))), hide(Two(t: 1, u: S(v: 3))), hide(Two(t: "", u: S(v: 3))),
              hide(Node<Int>()), hide(Leafy(S(v: 9))), hide([S(v: 1), S(v: 5)]), hide(["a"]), hide(Gives(v: S(v: 6))), hide(Inner()), hide(Hidden())] {
        print(asked(x))
    }
    print(made(Leafy(Box(v: S(v: 9)))), made(Gives(v: Box(v: S(v: 1)))), made(Inner()), made(Hidden()), held(Keeps(v: S(v: 4))), held(Keeps(v: Box(v: S(v: 4)))))
    print(depth(Screen(), 1), depth(Screen(), 2), depth(Row(c: Screen()), 1), depth(Row(c: Screen()), 3), depth(Row(c: Row(c: Text())), 4))
    print(Set([Box(v: 1), Box(v: 2), Box(v: 1)]).count, Box(v: [1]) == Box(v: [1]), Box(v: "a") == Box(v: "b"))
}
