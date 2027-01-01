open class A { public init() {}
    open func a(_ t: (Int, Double), _ y: Int) -> String { "A.a \(t) \(y)" }
    open func b(_ y: String, _ t: (String, Int)) -> String { "A.b \(y) \(t)" }
    open func c(_ t: (Int, Int), _ u: (Int, Int)) -> String { "A.c \(t) \(u)" } }
open class B: A {
    open override func a(_ t: (Int, Double)?, _ y: Int?) -> String { "B.a \(t!.0) \(t!.1) \(y!)" }
    open override func b(_ y: String?, _ t: (String, Int)?) -> String { "B.b \(y!) \(t!.0) \(t!.1)" }
    open override func c(_ t: (Int, Int), _ u: (Int, Int)?) -> String { "B.c \(t.0) \(t.1) \(u!.0) \(u!.1)" } }
public func use(_ x: A) { print(x.a((5, 0.5), 7), x.b("long enough to be on the heap", ("second long string on the heap", 3)), x.c((1, 2), (3, 4))) }
