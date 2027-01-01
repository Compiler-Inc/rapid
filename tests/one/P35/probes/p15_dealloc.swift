import Foundation
class C0 {}
struct S2 { var a: Int; var r: AnyObject; var s: String }
class D1: NSObject {
  deinit { print("d") }
  @objc func after() {}
  var o: NSObject = NSObject()
  var c: C0 = C0()
  weak var w: NSObject?
  weak var wc: C0?
  unowned var u: NSObject
  unowned var uc: C0
  var st: S2?
  var f: () -> Void = {}
  var b: (@convention(block) () -> Void)?
  var a: [Int] = []
  var any: Any = 0
  var i = 0
  let k: String = ""
  init(_ x: NSObject, _ y: C0) { u = x; uc = y }
}
class D2: D1 { var z: NSObject? }
class D3: NSObject { weak var w: NSObject? }
class D4: NSObject { unowned(unsafe) var w: NSObject; init(_ x: NSObject) { w = x } }
@MainActor class D5: NSObject { var s = ""; isolated deinit { print(s) } }
@MainActor class D6: NSObject { var s = "" }
