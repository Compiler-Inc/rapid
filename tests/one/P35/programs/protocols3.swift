import Foundation
import CoreGraphics
@objc protocol A {
  static func s(_ x: Int) throws -> NSObject
  func t(_ f: ((NSObject) -> CGRect)?) async throws -> (Int, String)
  func u() async
  @objc optional func v(_ e: Error?) throws
  @objc optional static var w: NSObject? { get set }
  var x: NSObject? { get set }
  weak var y: NSObject? { get set }
  var z: (() -> Void)? { get }
  @objc(yy) func why()
  init(q: String) throws
  func aa(_ a: A, _ b: any A & B, _ c: NSObject & A, _ d: AnyObject, _ e: A.Type)
  @objc optional subscript(i: Int) -> NSObject? { get }
  func bb(_ r: NSRange) -> Self
}
@objc protocol B {}
@objc private protocol C: B, A {}
@objc protocol D: B { func d(_ c: K) }
class K: NSObject {}
@objc protocol Empty {}
