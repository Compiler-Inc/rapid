import Foundation
import CoreGraphics
class C0 {}
struct S0 {}
struct S1 { var a: Int8; var b: Int32 }
struct S2 { var a: Int; var r: AnyObject }
enum E1 { case a, b }
enum E2: Int { case a, b }
@objc enum E3: Int { case a, b }
protocol PP {}
protocol PC: AnyObject {}
class V: NSObject {
  var i8: Int8 = 0
  var i16: Int16 = 0
  var i32: Int32 = 0
  var b: Bool = false
  var d: Double = 0
  var f: Float = 0
  var cg: CGFloat = 0
  var ch: Character = "a"
  var oi: Int? = nil
  var os: String? = nil
  var e0: S0 = S0()
  var s1: S1 = S1(a: 0, b: 0)
  var s2: S2? = nil
  var en: E1 = .a
  var e2: E2 = .a
  var e3: E3 = .a
  var arr: [Int] = []
  var dic: [String: Int] = [:]
  var ob: NSObject? = nil
  var no: NSObject = NSObject()
  var cl: C0? = nil
  var an: AnyObject? = nil
  var ay: Any = 0
  var pp: PP? = nil
  var pc: PC? = nil
  weak var wo: NSObject?
  weak var wc: C0?
  unowned var uo: NSObject
  unowned(unsafe) var uu: NSObject
  unowned var uc: C0
  var fn: () -> Void = {}
  var ofn: (() -> Void)? = nil
  var bl: (@convention(block) () -> Void)? = nil
  var cf: (@convention(c) () -> Void)? = nil
  var pt: CGPoint = .zero
  var rc: CGRect = .zero
  var tp: (Int8, Int) = (0, 0)
  var up: UnsafeMutablePointer<Int>? = nil
  var ty: AnyClass? = nil
  var mt: C0.Type = C0.self
  let le: Int = 4
  lazy var lz: Int = 3
  lazy var ls: String = "z"
  static var st: Int = 3
  var comp: Int { 3 }
  init(_ o: NSObject, _ c: C0) { uo = o; uu = o; uc = c; super.init() }
}
