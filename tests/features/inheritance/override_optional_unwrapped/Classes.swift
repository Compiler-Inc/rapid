open class A { public init() {}; open func f(_ x: Int, _ y: String) -> String { y } }
open class B: A { open override func f(_ x: Int!, _ y: String!) -> String { "\(x!) \(y!)" } }
public func use(_ a: A) { print(a.f(1, "one")) }
