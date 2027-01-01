import Foundation
import UIKit
@available(iOS 26.4, *) class A1: NSObject { @objc var x = 0; @objc func f() {} }
class A2: NSObject {
  @available(iOS 26.4, *) @objc func f() {}
  @available(iOS 26.4, *) @objc var y: Int { 0 }
  @available(*, unavailable) @objc func g() {}
  @available(*, unavailable) override init() { super.init() }
  @available(*, deprecated) @objc func h() {}
  @available(iOS, introduced: 13.0, obsoleted: 14.0) @objc func ob() {}
  init(z: Int) { super.init() }
}
@available(*, unavailable) class A3: NSObject { @objc func f() {} }
@available(iOS 26.4, *) @objc protocol AP { func ap() }
extension A2 { @available(iOS 26.4, *) @objc func ext() {} }
@available(iOS 26.4, *) extension A2: AP { func ap() {} }
