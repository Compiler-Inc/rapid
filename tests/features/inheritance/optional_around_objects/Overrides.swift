import Foundation
@objc protocol OP { func v() -> Int }
@objc protocol OQ: OP { }
protocol SP: AnyObject { func w() -> Int }
class R { }
final class V: NSObject, OQ, SP { func v() -> Int { 7 }; func w() -> Int { 8 } }
class A {
  func a(_ x: AnyObject) -> Int { 1 }
  func b() -> AnyObject? { nil }
  func d(_ x: (AnyObject, Int)) -> Int { 2 }
  func f(_ x: any OP & OQ) -> Int { 3 }
  func g(_ x: any NSObject & OP) -> Int { 4 }
  func h(_ x: any SP) -> Int { 5 }
  func i() -> (any SP)? { nil }
  func j(_ x: (any R & OP)?) -> Int { 6 }
  func k() -> (any R & OP)? { nil }
  func l(_ x: any AnyObject & Sendable) -> Int { 7 }
  func m(_ x: any NSObject & SP) -> Int { 8 }
  func n(_ x: (V, Int)?) -> Int { 9 }
  func z() -> String { "A.z" }
}
class RR: R, OP { func v() -> Int { 77 } }
class B: A {
  override func a(_ x: AnyObject?) -> Int { x == nil ? 10 : 11 }
  override func b() -> AnyObject { V() }
  override func d(_ x: (AnyObject?, Int)) -> Int { x.1 }
  override func f(_ x: (any OP & OQ)?) -> Int { x?.v() ?? 13 }
  override func g(_ x: (any NSObject & OP)?) -> Int { x?.v() ?? 14 }
  override func h(_ x: (any SP)?) -> Int { x?.w() ?? 15 }
  override func i() -> any SP { V() }
  override func k() -> any R & OP { RR() }
  override func l(_ x: (any AnyObject & Sendable)?) -> Int { x == nil ? 16 : 17 }
  override func m(_ x: (any NSObject & SP)?) -> Int { x == nil ? 18 : 19 }
  override func n(_ x: (NSObject, Int)?) -> Int { x?.1 ?? 20 }
  func own() -> String { "B.own" }
  func own2() -> String { "B.own2" }
}
func here(_ b: B) -> String { let v = V(); return "\(b.a(nil)) \(b.a(v)) \(b.b() is V) \(b.d((nil, 3))) \(b.f(nil)) \(b.f(v)) \(b.g(nil)) \(b.h(nil)) \(b.h(v)) \(b.i().w()) \(b.k().v()) \(b.l(nil)) \(b.m(nil)) \(b.n(nil)) \(b.own()) \(b.own2()) \(b.z())" }
func base(_ b: A) -> String { let v = V(); return "\(b.a(v)) \(b.b() is V) \(b.d((v, 4))) \(b.f(v)) \(b.g(v)) \(b.h(v)) \(b.i()!.w()) \(b.k()!.v()) \(b.m(v)) \(b.n((v, 5))) \(b.z())" }
