open class A { public init() {}
    open func a(_ t: (Int, String)) -> String { "A.a \(t)" } }
open class B: A { open override func a(_ t: (Int?, String?)) -> String { "B.a \(t.0!) \(t.1!)" } }
public func use(_ x: A) { print(x.a((5, "five and more than sixteen bytes"))) }
