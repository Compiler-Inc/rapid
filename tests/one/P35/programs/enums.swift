import Foundation
@objc enum U: UInt8 { case a, b }
@objc enum I: Int32 { case a }
@objc enum S: Int16 { case a }
@objc enum L: UInt { case a }
class A: NSObject {
  @objc func a(_ u: U, _ i: I, _ s: S, _ l: L) -> U { u }
  @objc var u: U = .a
  @objc var i: I = .a
  @objc func b(_ f: @escaping (U, I) -> S) {}
  @objc func c(_ p: UnsafeMutablePointer<I>) {}
  @objc func d(_ a: Int8, _ b: UInt8, _ c: Int16, _ d: UInt16, _ e: UInt32, _ f: Bool, _ g: Int8) {}
  @objc func e(_ a: [String], _ b: [String: Int], _ c: Set<Int>, _ d: Data, _ e: Date) -> [String: Any] { [:] }
}
