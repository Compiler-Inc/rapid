import Foundation
class A: NSObject {
  @objc var newThing: NSObject { NSObject() }
  @objc var copyThing: NSObject { get { NSObject() } set {} }
  @objc(newSel) func a1() -> NSObject { NSObject() }
  @objc(plainSel) func newPlain() -> NSObject { NSObject() }
  @objc func copy(with x: Int) -> NSObject { NSObject() }
  @objc func newer() -> NSObject { NSObject() }
  @objc func new() -> NSObject { NSObject() }
  @objc func newString() -> String { "" }
  @objc func newStr() -> String? { "" }
  @objc func newInt() -> Int { 1 }
  @objc func newFn() -> () -> Void { {} }
  @objc func _copyIt() -> NSObject { self }
  @objc func mutableCopyIt() -> NSObject { self }
  @objc func allocThing() -> NSObject { self }
  @objc func retainThing() -> NSObject { self }
  @objc func initThing() -> NSObject { self }
  @objc static func newStatic() -> NSObject { NSObject() }
  @objc func b1(_ f: @escaping (Bool) -> Bool) {}
  @objc func b2(_ f: @escaping (URL?, Error?, [String]) -> [Int]?) {}
  @objc func b3(_ f: @escaping (@escaping (String) -> Void) -> Void) {}
  @objc func t2() throws -> [Int] { [] }
  @objc func t3(_ a: Int, _ b: String) throws {}
  @objc func t4() throws -> NSObject { self }
  @objc func newErr() throws -> NSObject { self }
  @objc func s1() async {}
  @objc func s2() async -> Bool { true }
  @objc func s3() async -> (Int, String) { (1, "") }
  @objc func s4() async throws {}
  @objc func s5() async throws -> Bool { true }
  @objc func s6() async throws -> (Int, NSObject) { (1, self) }
  @objc func e1(_ e: Error) -> Error { e }
  @objc func e2(_ e: NSError?) -> Error? { e }
  @objc func v2(_ s: NSObject.Type, _ p: NSObjectProtocol, _ a: AnyObject) -> AnyObject { a }
  @objc func v3(_ s: Double, _ f: Float, _ c: CGFloat, _ i: Int8, _ r: NSRange, _ p: UnsafeRawPointer?) -> Unmanaged<NSObject> { fatalError() }
  @objc init(z: Int) {}
  @objc init?(y: String) { }
  @objc init(x: String) throws {}
  @objc convenience init(w: Any) { self.init(z: 1) }
  @objc weak var d: NSObject?
  @objc unowned var u: NSObject = NSObject()
  @objc var arr: [String]? = nil
  @objc lazy var lz: String = ""
  @objc static var st: String = ""
  @objc var bl: Bool = false
  @objc var date = Date()
  @objc func out(_ p: AutoreleasingUnsafeMutablePointer<NSString?>) {}
  @objc func gen(_ a: NSArray, _ s: Set<Int>) -> NSDictionary { NSDictionary() }
  @objc func noesc(_ f: (String, UnsafeMutablePointer<ObjCBool>) -> Void) {}
  @objc func deft(_ x: Int = 1) {}
  @MainActor @objc func ma() {}
  @objc func act(_ h: @escaping @Sendable (Data?, URLResponse?) -> Void) {}
  @objc func opt(_ a: Int8, _ c: NSNumber?) -> NSNumber { 1 }
}
@objc protocol OP: NSObjectProtocol { @objc optional var x: String { get }; func y() throws -> String; func z(_ a: [String]) async -> Bool }
class B: A { override func a1() -> NSObject { self }; override init(z: Int) { super.init(z: z) }; override var newThing: NSObject { self } }
class Und: UndoManager { }
func use(_ a: OP) async throws { _ = a.x; _ = try a.y(); _ = await a.z(["a"]) }
typealias CF = @convention(c) (UnsafePointer<Int8>, Bool, NSObject?) -> Bool
func cf(_ f: CF) -> Bool { f("a", true, nil) }
func blk(_ f: @convention(block) (Bool, Any, Error) -> Bool, _ g: @convention(block) (URL) -> Date) {}
class NoRoot { @objc func m(_ s: String) -> String { s } }
extension NSObject { @objc func extm(_ s: String) {}; func exts() {} }
