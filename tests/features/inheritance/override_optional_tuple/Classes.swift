open class A { public init() {}; open func c(_ t: (Int, Double)) -> Int { t.0 } }
open class B: A { open override func c(_ t: (Int, Double)?) -> Int { t?.0 ?? 50 } }
public func use(_ x: A) { print(x.c((5, 0.5))) }
