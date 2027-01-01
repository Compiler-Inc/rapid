import Foundation
@objc protocol OP { }
final class V: NSObject, OP { }
class A { var o: AnyObject? { nil }; var p: (any OP)? { nil }; subscript(_ i: AnyObject) -> Int { 1 }; init(k: AnyObject) { } ; init() { }; var s: AnyObject? { get throws { nil } } }
class B: A {
  override var o: AnyObject { self }; override var p: any OP { V() }
  override subscript(_ i: AnyObject?) -> Int { i == nil ? 2 : 3 }
  override init(k: AnyObject?) { super.init(k: k ?? V()) }
  override init() { super.init() }
  override var s: AnyObject { self }
  func own() -> String { "B.own" }
}
func here(_ b: B) -> String { "\(b.o === b) \(b[nil]) \(b[b]) \(b.s === b) \(b.own())" }
