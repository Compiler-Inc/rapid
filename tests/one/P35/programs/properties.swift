import Foundation
import CoreGraphics
class A: NSObject {
  @objc var plain: NSObject = NSObject()
  @objc let fixed: NSObject = NSObject()
  @objc let n: Int = 3
  @objc static var st: Int = 3
  @objc static var so: NSObject = NSObject()
  @objc static let sl: NSObject = NSObject()
  @objc class var cv: Int { 3 }
  @objc weak var w: NSObject?
  @objc unowned var u: NSObject
  @objc unowned(unsafe) var uu: NSObject
  @objc private(set) var ps: Int = 0
  @objc fileprivate(set) var fs: NSObject? = nil
  @objc var ob: Int = 0 { didSet {} }
  @objc var wo: NSObject = NSObject() { willSet {} didSet {} }
  @objc var bl: () -> Void = {}
  @objc var obl: ((Int) -> String)? = nil
  @objc var cbl: (@convention(block) (Int) -> Void)? = nil
  @objc var cf: (@convention(c) (Int) -> Void)? = nil
  @objc var str: String = ""
  @objc var arr: [Int] = []
  @objc var err: Error? = nil
  @objc var anyv: Any = 0
  @objc var ao: AnyObject? = nil
  @objc var cls: AnyClass? = nil
  @objc var sel: Selector? = nil
  @objc var rc: CGRect = .zero
  @objc var rg: NSRange = NSRange()
  @objc var bo: Bool = false
  @objc var oc: ObjCBool = false
  @objc dynamic var dy: Int = 0
  @objc final var fi: Int = 0
  @objc(renamed) var ren: Int = 0
  @objc var e: Bool { @objc(isE) get { true } @objc(putE:) set {} }
  @objc var ro: Bool { @objc(isRo) get { true } }
  @IBOutlet weak var outlet: NSObject!
  @IBOutlet var outlet2: NSObject!
  @objc @NSCopying var cp: NSString = ""
  override init() { fatalError() }
}
