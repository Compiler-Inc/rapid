// Witness tables whose associated types are `some` results of the same file: the tables name the types behind them.
public protocol V { associatedtype Body: V; var body: Body { get } }
public protocol P { associatedtype A: Q; func a() -> A }
public protocol Q { func q() -> Int }
public struct Leaf: V { public var body: Leaf { self } } // the end of the chain
public struct S: Q { public func q() -> Int { 1 } }
public struct W<T: Q>: Q { var t: T; public func q() -> Int { t.q() } }
public struct Two<T, U>: Q { var t: T, u: U; public func q() -> Int { 2 } }
public struct Plain: P { public func a() -> some Q { S() } } // = M.S
struct Inner: P { func a() -> some Q { W(t: S()) } } // = M.W<M.S>

public struct Generic<T: Q>: P { var t: T; public func a() -> some Q { W(t: t) } } // = M.W<$0_0>
public struct Free<T>: P { var t: T; public func a() -> some Q { Two(t: t, u: 1) } } // = M.Two<$0_0, Swift.Int>
public struct Screen: V { public var body: some V { Leaf() } } // = M.Leaf
public struct Outer: V { public var body: some V { Screen() } } // = M.Screen
public struct Row<T: V>: V { var t: T; public var body: some V { t } } // = $0_0
