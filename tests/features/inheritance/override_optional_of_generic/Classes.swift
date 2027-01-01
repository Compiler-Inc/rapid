open class Base<T> { public init() {}
    open func f(_ x: Int) -> Int { x }
    open func g(_ x: T, _ y: Double) -> T { x } }
open class Derived: Base<Int> {
    open override func f(_ x: Int?) -> Int { (x ?? 100) + 1 }
    open override func g(_ x: Int?, _ y: Double?) -> Int { (x ?? 100) + Int(y ?? 9) } }
public func use(_ b: Base<Int>) { print(b.f(1), b.g(2, 3)) }
