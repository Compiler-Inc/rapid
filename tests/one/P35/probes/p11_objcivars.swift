import Foundation
import CoreGraphics
@objc enum E3: Int { case a, b }
@objc enum E4: UInt8 { case a, b }
class V: NSObject {
  @objc var i8: Int8 = 0
  @objc var u8: UInt8 = 0
  @objc var i16: Int16 = 0
  @objc var u16: UInt16 = 0
  @objc var i32: Int32 = 0
  @objc var u32: UInt32 = 0
  @objc var i64: Int64 = 0
  @objc var u64: UInt64 = 0
  @objc var n: Int = 0
  @objc var u: UInt = 0
  @objc var b: Bool = false
  @objc var d: Double = 0
  @objc var f: Float = 0
  @objc var cg: CGFloat = 0
  @objc var e3: E3 = .a
  @objc var e4: E4 = .a
  @objc var s: String = ""
  @objc var os: String? = nil
  @objc var arr: [Int] = []
  @objc var dic: [String: Int] = [:]
  @objc var se: Set<String> = []
  @objc var ob: NSObject? = nil
  @objc var no: NSObject = NSObject()
  @objc var ns: NSString = ""
  @objc var an: AnyObject? = nil
  @objc var ay: Any = 0
  @objc var ayo: Any? = nil
  @objc var pr: NSCopying? = nil
  @objc var pr2: (NSCopying & NSCoding)? = nil
  @objc var np: (NSObject & NSCopying)? = nil
  @objc weak var wo: NSObject?
  @objc weak var wp: NSCacheDelegate?
  @objc unowned var uo: NSObject
  @objc unowned(unsafe) var uu: NSObject
  @objc var bl: () -> Void = {}
  @objc var obl: ((Int, String) -> Bool)? = nil
  @objc var pt: CGPoint = .zero
  @objc var rc: CGRect = .zero
  @objc var rg: NSRange = NSRange()
  @objc var up: UnsafeMutablePointer<Int>? = nil
  @objc var urp: UnsafeRawPointer? = nil
  @objc var op: OpaquePointer? = nil
  @objc var ty: AnyClass? = nil
  @objc var pm: NSObject.Type = NSObject.self
  @objc var sel: Selector = #selector(getter: V.i8)
  @objc var col: CGColor? = nil
  @objc var date: NSDate = NSDate()
  @objc var me: V? = nil
  @objc let le: Int = 4
  @objc let lo: NSString = ""
  @objc lazy var lz: Int = 3
  @objc private(set) var ps: Int = 3
  @objc dynamic var dy: Int = 3
  @objc dynamic var dys: String = ""
  @objc var comp: Int { 3 }
  @objc var comp2: Int { get { 3 } set {} }
  @objc(isOn) var on: Bool = true
  @objc var g2: Bool { @objc(isG2) get { true } @objc(putG2:) set {} }
  @objc var obs: Int = 0 { didSet {} }
  @NSCopying @objc var cp: NSString = ""
  @objc static var sv: Int = 3
  @objc class var cv: Int { 3 }
  @objc static let sl: NSString = ""
  @nonobjc var nn: Int = 0
  @objc var URLString: String = ""
  @objc var é: Int = 0
  @objc init(_ o: NSObject) { uo = o; uu = o; super.init() }
}
