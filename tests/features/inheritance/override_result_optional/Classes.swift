public class Item { public init() {}; public var n: Int { 1 } }
public class Sub: Item { public override var n: Int { 2 } }
open class A { public init() {}
    open func a() -> Int? { nil }
    open func b() -> String? { nil }
    open func c() -> Item? { nil }
    open func d() -> (Int, Item)? { nil }
    open func e() -> (Int?, Item) { (nil, Item()) }
    open func f() -> ((Int) -> Int)? { nil }
    open func g(_ x: Int) -> Any? { nil } }
open class B: A {
    open override func a() -> Int { 1 }
    open override func b() -> String { "a string that is longer than fifteen bytes" }
    open override func c() -> Sub { Sub() }
    open override func d() -> (Int, Item) { (4, Item()) }
    open override func f() -> (Int) -> Int { { $0 + 5 } }
    open override func g(_ x: Int?) -> Any { "any \(x ?? 77)" } }
public func use(_ a: A) { print(a.a() as Any, a.b() as Any, a.c()?.n as Any, a.d()?.0 as Any, a.d()?.1.n as Any, a.e().1.n, a.f()?(1) as Any, a.g(3) as Any) }
