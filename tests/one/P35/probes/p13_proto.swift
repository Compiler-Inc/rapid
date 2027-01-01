import Foundation
@objc public protocol P1 { func m1(_ x: Int) -> String }
@objc public protocol P2: P1 {
  var p: Int { get }
  var q: String? { get set }
  static func s1()
  static var sp: Int { get }
  init(z: Int)
  @objc optional func o1(_ x: String, h: @escaping (Int) -> Void)
  @objc optional var op: Int { get }
  @objc optional static func os()
}
@objc(XProto) protocol P3: NSObjectProtocol {}
protocol SW { func sw() }
class A: NSObject, P1, SW { public func m1(_ x: Int) -> String { "" }; func sw() {} }
public class B: NSObject, P2, NSCopying, NSCoding, P3 {
  public func m1(_ x: Int) -> String { "" }
  public var p: Int { 3 }
  public var q: String?
  public static func s1() {}
  public static var sp: Int { 3 }
  public required init(z: Int) { super.init() }
  public func copy(with zone: NSZone? = nil) -> Any { self }
  public func encode(with coder: NSCoder) {}
  public required init?(coder: NSCoder) { nil }
}
class C: A, NSCacheDelegate {}
class D: NSObject {}
extension D: P1 { public func m1(_ x: Int) -> String { "" } }
extension D: SW { func sw() {} }
extension D { @objc func ex() {}; @objc class func cex() {}; @objc var exv: Int { 3 }; @objc convenience init(q: Int) { self.init() } }
extension NSArray: P1 { public func m1(_ x: Int) -> String { "" } }
extension NSString { @objc func mine() {} ; @objc static var stp: Int { 3 } }
func useP(_ x: AnyObject) -> Bool { x is P1 }
