import Foundation
public class A { public init() {}; @objc public func f() {}; public var n: Int = 1; @objc var s: String = "" }
class B: A { var k: AnyObject? = nil; @objc func g(_ x: NSObject) -> NSObject { x } }
final class C: B { deinit { print("c") } }
class D { let v: Int; init(v: Int) { self.v = v }; deinit { print("d") } }
public actor E { var x: Int = 0; public init() {}; @objc nonisolated func f() {} }
private class F { var a: AnyObject? = nil }
struct S { class In { var z: Int = 0 } }
extension A { @objc func ext() {} }
extension D: Equatable { static func == (a: D, b: D) -> Bool { true } }
func use() -> [AnyObject] { [F(), S.In()] }
