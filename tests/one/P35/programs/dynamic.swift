import Foundation
class A: NSObject {
  @objc dynamic var shown: Int = 0
  @objc dynamic var made: String { "" }
  @objc dynamic func act() {}
  @objc dynamic class func all() {}
  @objc dynamic init(x: Int) { super.init() }
  @objc dynamic override init() { super.init() }
}
class B: A { override dynamic func act() {}; override dynamic var made: String { "b" } }
extension A { @objc dynamic func more() {} }
