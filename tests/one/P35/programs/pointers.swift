import Foundation
import CoreGraphics
class A: NSObject {
  @objc func a(_ p: UnsafePointer<Int>) {}
  @objc func b(_ p: UnsafeRawPointer, _ q: UnsafeMutableRawPointer, _ r: OpaquePointer) {}
  @objc func c(_ p: UnsafeMutablePointer<UnsafePointer<Int>>) {}
  @objc func d(_ p: UnsafePointer<UnsafeMutablePointer<Int>>) {}
  @objc func e(_ p: UnsafePointer<UnsafePointer<Int>>) {}
  @objc func f(_ p: UnsafeMutablePointer<UnsafeMutablePointer<CGRect>>) {}
  @objc func g(_ p: UnsafePointer<CGRect>) {}
  @objc func h(_ p: UnsafeMutablePointer<UnsafeRawPointer>) {}
  @objc func i(_ p: UnsafeMutablePointer<UnsafePointer<Int8>?>) {}
  @objc func j(_ p: UnsafePointer<UnsafeMutablePointer<Int8>?>) {}
  @objc func k(_ p: UnsafeMutablePointer<Bool>, _ q: UnsafeMutablePointer<ObjCBool>, _ r: UnsafePointer<UInt8>) {}
  @objc func l(_ p: UnsafeMutablePointer<NSObject?>, _ q: UnsafePointer<NSObject>) {}
  @objc func m(_ f: @escaping (UnsafePointer<Int>, UnsafeMutablePointer<UnsafePointer<Int>>, UnsafeRawPointer) -> UnsafePointer<Int8>?) {}
  @objc func n() -> UnsafePointer<Int>? { nil }
  @objc func o() -> UnsafeMutablePointer<CGPoint>? { nil }
  @objc func p(_ p: UnsafeMutablePointer<Selector>) {}
  @objc var pp: UnsafePointer<Int>? = nil
  @objc var pr: UnsafeMutablePointer<UnsafePointer<CGRect>>? = nil
  @objc var cb: (UnsafePointer<Int>) -> Void = { _ in }
  @objc var raw: UnsafeRawPointer? = nil
}
@objc protocol InBlocks {
  func a(_ f: @escaping (UnsafePointer<Int>, UnsafeMutablePointer<UnsafePointer<Int8>>, UnsafeRawPointer) -> UnsafePointer<Int8>?)
  func b(_ f: @escaping (UnsafePointer<CGRect>, UnsafeMutablePointer<UnsafePointer<CGRect>>, CGRect) -> Void)
  func c(_ p: UnsafePointer<NSObject>, _ q: UnsafeMutablePointer<UnsafePointer<CGRect>>, _ g: (@convention(c) (Int) -> Void)?)
  func d(_ f: @escaping ((UnsafePointer<Int>) -> NSString) -> Selector)
  var e: (UnsafePointer<Int>) -> NSObject { get }
}
class Fields: NSObject {
  @objc var blocks: (@convention(block) (NSObject) -> NSString)? = nil
  @objc var functions: UnsafePointer<@convention(c) (Int) -> Void>? = nil
  @objc var opaque: UnsafePointer<OpaquePointer>? = nil
  @objc var raw: UnsafePointer<UnsafeRawPointer>? = nil
  @objc var ranges: UnsafeMutablePointer<UnsafeMutablePointer<UnsafePointer<NSRange>>>? = nil
}
