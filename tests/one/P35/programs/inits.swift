import Foundation
class Base: NSObject {
  var x: Int
  override init() { x = 0; super.init() }
  init(x: Int) { self.x = x; super.init() }
  @objc init(y: Int) { self.x = y; super.init() }
  convenience init(c: String) { self.init(x: 1) }
  @objc convenience init(d: String) { self.init(x: 1) }
  required init(r: Int) { x = r; super.init() }
  init?(f: Int) { if f == 0 { return nil }; x = f; super.init() }
  @objc init(t: Int) throws { x = t; super.init() }
  deinit { print("bye") }
}
class Sub: Base {
  var s: String = "s"
  override init() { super.init() }
  override init(y: Int) { super.init(y: y) }
  override init(t: Int) throws { try super.init(t: t) }
  init(only: Int) { super.init(x: only) }
  required init(r: Int) { super.init(r: r) }
}
class Inh: Base { var k: NSObject = NSObject() }
class Ovr: NSObject { let z: Int; override init() { z = 3 } }
class Conv: NSObject { convenience init(q: Int) { self.init() } }
