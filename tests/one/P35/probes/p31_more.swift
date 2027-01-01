import Foundation
class A: NSObject {
  @objc func a(b: Int) {}
  @objc func with(_ x: Int) {}
  @objc func set(with x: Int) {}
  @objc func set(at x: Int, _ y: Int) {}
  @objc func set(by x: Int, using y: Int) {}
  @objc func set(from x: Int) {}
  @objc func set(value x: Int) {}
  @objc func set(URLString x: Int) {}
  @objc func thr(_ x: Int) throws {}
  @objc func thr(x: Int) throws {}
  @objc func thr2(done x: Int, h: @escaping () -> Void) throws {}
  @objc func thr3(done x: Int, h: @escaping () -> Void) throws -> NSObject { self }
  @objc func thr4(h: @escaping () -> Void) throws {}
  @objc func thr5() throws -> NSObject { self }
  @objc func thr6(x: Int, h: @escaping () -> Void, g: () -> Void) throws {}
  @objc func asy(x: Int) async {}
  @objc func asy2() async throws {}
  @objc func asy3() async throws -> (Int, String) { (1, "") }
  @objc func asy4() async throws -> Int { 1 }
  @objc func asy5() async -> NSObject? { nil }
  @objc func asy6(_ f: @escaping (String) -> Void) async -> [Int] { [] }
  @objc init(_ x: Int, y: Int) { super.init() }
  @objc init(with x: String) { super.init() }
  @objc init(x: String) throws { super.init() }
  @objc init(for x: Int) throws { super.init() }
  @objc init(withX x: Int) { super.init() }
  @objc(initHow:) init(how: Int) { super.init() }
  @objc init(noThing: ()) { super.init() }
  @objc override init() { super.init() }
  @objc subscript(x: String) -> Int { get { 1 } set {} }
  @objc var `class_`: Int = 0
  @objc var ABC: Int = 0
  @objc var _x: Int = 0
  @objc func returnsVoidBlock() -> () -> Void { {} }
  @objc func bl(_ f: @escaping (NSObject, String, [Int], CGRect, A, Error?) -> Void, _ g: @convention(block) (Int) -> Int) {}
  @objc func nested(_ f: @escaping ((Int) -> String) -> Void) {}
  @objc @discardableResult func disc() -> Int { 1 }
  @objc func opt(_ x: Int, _ y: Int = 3) {}
  @objc func ptr(_ x: UnsafePointer<Int>, _ y: UnsafeRawPointer, _ z: UnsafeMutablePointer<UnsafeMutablePointer<Int>>) {}
}
@objc protocol P {
  func bl(_ f: @escaping (NSObject, String, [Int], CGRect, A, Error?) -> Void, _ g: @convention(block) (Int) -> Int)
  func a(_ x: A?, _ y: P, _ z: Any, _ w: NSObject & P, _ v: AnyClass, _ u: Error)
  func thr() throws -> String
  func asy() async throws -> Int
  func ptr(_ x: UnsafePointer<Int>, _ y: UnsafeRawPointer, _ z: AutoreleasingUnsafeMutablePointer<NSString?>)
  static var q: String { get set }
  @objc(isR) var r: Bool { get }
  @objc optional subscript(i: Int) -> String { get set }
  func own(_ x: URL, _ y: Notification.Name) -> [String: Any]
}
