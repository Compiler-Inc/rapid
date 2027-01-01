public final class Obj { public let n: Int; public init(_ n: Int) { self.n = n }; deinit { print("gone", n) } }
public protocol P { var n: Int { get } }
extension Obj: P {}
public enum E: Equatable { case a, b(Int) }
public struct Big { public var a = 1, b = 2, c = 3, d = 4, e = 5; public init() {} }
open class A { public init() {}
    open func s(_ x: String) -> String { x }
    open func o(_ x: Obj) -> Int { x.n }
    open func p(_ x: any P) -> Int { x.n }
    open func e(_ x: E) -> Int { x == .a ? 1 : 2 }
    open func b(_ x: Bool, _ y: UInt8) -> Int { x ? Int(y) : 2 }
    open func big(_ x: Big) -> Int { x.a + x.e }
    open func arr(_ x: [Int]) -> Int { x.count }
    open func any(_ x: Any) -> String { "\(x)" }
    open func fl(_ x: Float, _ y: Double) -> Double { Double(x) + y } }
open class B: A {
    open override func s(_ x: String?) -> String { "B" + (x ?? "none") }
    open override func o(_ x: Obj?) -> Int { 10 + (x?.n ?? 0) }
    open override func p(_ x: (any P)?) -> Int { 20 + (x?.n ?? 0) }
    open override func e(_ x: E?) -> Int { x == .a ? 31 : x == nil ? 30 : 32 }
    open override func b(_ x: Bool?, _ y: UInt8?) -> Int { x == true ? Int(y ?? 99) + 40 : 42 }
    open override func big(_ x: Big?) -> Int { 50 + (x?.a ?? 0) + (x?.e ?? 0) }
    open override func arr(_ x: [Int]?) -> Int { 60 + (x?.count ?? 0) }
    open override func any(_ x: Any?) -> String { "B\(x!)" }
    open override func fl(_ x: Float?, _ y: Double?) -> Double { 70 + Double(x ?? 100) + (y ?? 100) } }
public func use(_ a: A) {
    print(a.s("a string that is on the heap for sure"), a.o(Obj(1)), a.p(Obj(2)), a.e(.a), a.e(.b(3)), a.b(true, 5), a.big(Big()), a.arr([1, 2]), a.any(4), a.any("x"), a.fl(1, 2)) }
