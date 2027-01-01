open class A { public init() {}
    open func f(_ g: @escaping (Int) -> Int) -> Int { g(1) }
    open func h(_ g: (String) -> Int) -> Int { g("abc") }
    open func k(_ g: @escaping (Int?) -> Int) -> Int { g(1) } }
open class B: A {
    open override func f(_ g: ((Int) -> Int)?) -> Int { 10 + (g?(1) ?? 0) }
    open override func k(_ g: ((Int?) -> Int)?) -> Int { 20 + (g?(nil) ?? 0) } }
public func use(_ a: A) { print(a.f { $0 + 1 }, a.h { $0.count }, a.k { $0 ?? 5 }) }
