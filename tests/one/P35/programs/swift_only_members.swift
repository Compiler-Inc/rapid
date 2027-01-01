import Foundation
struct Pair { var a: Int = 0 }
protocol Swiftly {}
@objcMembers class M: NSObject {
  private var hidden: Int = 0
  fileprivate func quiet() {}
  func tuple(_ x: (Int, Int)) {}
  func pair() -> Pair { Pair() }
  func generic<T>(_ x: T) {}
  func swiftly(_ x: any Swiftly) {}
  func change(_ x: inout Int) {}
  @nonobjc func never() {}
  @objc func marked() {}
}
