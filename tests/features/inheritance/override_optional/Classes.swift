open class A { public init() {}; open func f(_ x: Int, _ y: Int) -> Int { x + y } }
open class B: A { open override func f(_ x: Int?, _ y: Int?) -> Int { (x ?? 1000) + (y ?? 2000) } }
public func use(_ a: A) { print(a.f(3, 4), a.f(0, 0)) }
