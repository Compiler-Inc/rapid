import Foundation
import UIKit
import simd
class V: NSObject {
  @objc func a(_ p: UnsafePointer<CChar>) {}
  @objc func b(_ p: UnsafeMutablePointer<CChar>) {}
  @objc func c(_ p: UnsafePointer<UnsafePointer<CChar>?>?) {}
  @objc func d(_ p: UnsafeMutableRawPointer) {}
  @objc func e(_ p: UnsafePointer<CGRect>) {}
  @objc func f(_ p: UnsafePointer<UInt8>) {}
  @objc func g(_ o: UIView.AutoresizingMask) {}
  @objc func h(_ o: UIControl.State, _ e: UIView.ContentMode) {}
  @objc func i(_ o: ComparisonResult) {}
  @objc func j(_ q: DispatchQueue) {}
  @objc func k(_ s: Selector?) {}
  @objc func l(_ n: NSNumber?, _ a: [String: Any]) {}
  @objc func m(_ c: CFString) {}
  @objc func n(_ c: ObjCBool) {}
  @objc func o(_ t: CGAffineTransform, _ i: UIEdgeInsets, _ v: CATransform3D) {}
  @objc func p(_ f: @convention(c) (Int) -> Void) {}
  @objc func r(_ m: timeval) {}
  @objc func s(_ m: sockaddr) {}
  @objc func t(_ m: UnsafeMutablePointer<sockaddr>) {}
  @objc func u(_ n: Notification.Name) {}
  @objc func v(_ c: URLRequest, _ i: IndexPath, _ d: Decimal) {}
  @objc func w(_ a: NSArray, _ z: NSZone?) {}
  @objc func y(_ a: Protocol) {}
  @objc func z(_ a: CGFloat, _ b: TimeInterval, _ c: CChar, _ d: CLong, _ e: CUnsignedShort) {}
  @objc func aa(_ m: SIMD4<Float>) {}
  @objc func ab(_ s: String?, _ f: @escaping (Bool, String?, CGRect) -> NSObject?) {}
  @objc func ac() -> UnsafeMutablePointer<AnyObject?>? { nil }
  @objc func ad(_ x: NSObject.Type) {}
  @objc func ae(_ u: Unmanaged<V>) {}
}
