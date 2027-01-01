import Foundation
@objc protocol Unused { func u() }
@objc fileprivate protocol FP { func u() }
@objc public protocol Pub { @objc optional var z: Int { get set }; func thr() throws; func asy(_ x: Int) async -> String; init(); subscript(i: Int) -> Int { get } }
@objc protocol Emp: AnyObject {}
class A1: NSObject, FP { func u() {} }
class A2: A1, Emp {}
class A3: A1, FP2 { }
protocol FP2: Emp { }
@objc protocol X1 {}; @objc protocol X2: X1 {}; @objc protocol X3: X1, X2 {}
class A4: NSObject, X3, X1, Sendable {}
typealias Both = X1 & Emp
class A5: NSObject, Both {}
struct Outer { @objc protocol Nested {} }
class A6: NSObject, Outer.Nested {}
func ref() -> Protocol { Unused.self }
