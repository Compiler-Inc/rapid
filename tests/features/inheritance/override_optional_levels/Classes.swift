open class A { public init() {}; open func f(_ x: Int) -> Int { x } }
open class B: A { open override func f(_ x: Int?) -> Int { (x ?? 100) + 1 } }
open class C: B { open override func f(_ x: Int?) -> Int { (x ?? 200) + 2 } }
public func use(_ a: A) { print(a.f(1)) }
public func useB(_ b: B) { print(b.f(1), b.f(nil)) }
