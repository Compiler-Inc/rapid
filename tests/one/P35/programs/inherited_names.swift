import Foundation
@objc protocol P { @objc(fooP:) func foo(_ x: Int); @objc(valueP) var value: Int { get set }; @objc optional func opt(_ x: Int); @objc(initP:) init(p: Int); var getter: Int { @objc(isGetter) get } }
class A: NSObject, P {
  func foo(_ x: Int) {}
  var value: Int = 0
  func opt(_ x: Int) {}
  required init(p: Int) { super.init() }
  var getter: Int { 3 }
  @objc(bar:) func baz(_ x: Int) {}
  @objc(custom) var prop: Int = 0
  @objc var acc: Int { @objc(getAcc) get { 1 } @objc(putAcc:) set {} }
  override init() { super.init() }
}
class B: A {
  override func foo(_ x: Int) {}
  override func baz(_ x: Int) {}
  override var prop: Int { get { 3 } set {} }
  override var acc: Int { get { 3 } set {} }
}
class C: B { override func baz(_ x: Int) {}; override func opt(_ x: Int) {} }
@objc protocol Q { func inExt(_ y: Int); @objc optional var maybe: Int { get } }
class D: NSObject {}
extension D: Q { func inExt(_ y: Int) {}; var maybe: Int { 3 }; func other() {} }
