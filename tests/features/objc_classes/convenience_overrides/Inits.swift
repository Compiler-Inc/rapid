import Foundation
class A: NSObject { var n: Int; init(x: Int) { n = x; super.init() } }
class B: A { init(a: Int) { super.init(x: a) }; public override convenience init(x: Int) { self.init(a: x + 100) }; func g() -> String { "B.g" } }
func here() -> String { "\(B(x: 1).n) \(B(a: 1).g())" }
