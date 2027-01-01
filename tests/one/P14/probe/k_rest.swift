import Foundation
protocol P {}
struct PX: P {}
func p1(_ a: (any P).Type, _ b: (any P).Type?) -> (any P).Type { a }
func p2(_ a: Any.Protocol, _ b: Int.Type.Type, _ c: K.Type.Type, _ d: (() -> Void).Type, _ e: (Int, K).Type) {}
class K { init() {} }
final class FK: Q { func f() {}; required init() {} }
class NK: Q { func f() {}; required init() {} }
protocol Q { init(); func f(); func d1(); func d2() -> Self; func d3<T>(_ x: T, _ s: Self) -> T; static func d4(); static func d5() -> Self; var d6: Int { get set } }
extension Q { func d1() {}; func d2() -> Self { self }; func d3<T>(_ x: T, _ s: Self) -> T { x }; static func d4() {}; static func d5() -> Self { Self() }; var d6: Int { get { 1 } set {} } }
struct SQ: Q { init() {}; func f() {} }
class GQ<A: P>: Q { func f() {}; required init() {} }
class OK: NSObject {}
struct UW1 { unowned var a: OK; init(_ x: OK) { a = x } }
struct UW2 { unowned var a: K; init(_ x: K) { a = x } }
struct UW3<T: AnyObject> { unowned var a: T; init(_ x: T) { a = x } }
struct UW4<T: K> { unowned var a: T; init(_ x: T) { a = x } }
struct UW5 { weak var a: K?; init(_ x: K) { a = x } }
struct UW6 { unowned(unsafe) var a: OK; init(_ x: OK) { a = x } }
func uw(_ a: UW1, _ b: UW2, _ e: UW5, _ f: UW6) {}
func uwg<T: AnyObject, U: K>(_ c: UW3<T>, _ d: UW4<U>) {}
enum TE: Error { case a, b }
func te() throws(TE) -> Int { 1 }
struct TG { var x: Int { get throws(TE) { 1 } }; var y: String { get async throws { "" } } }
class Cv { func a() -> K? { nil }; func b() -> K { K() }; func c(_ x: KK) {}; func d(_ f: @escaping (KK) -> K) {} }
class KK: K {}
class Cw: Cv { override func a() -> KK { KK() }; override func b() -> KK { KK() }; override func c(_ x: K?) {}; override func d(_ f: @escaping (KK) -> K?) {} }
enum Cases { case a(Int, String), b((Int, String)), c(any P), d(x: K), e(() -> Void), f(Int.Type), g; indirect case h(Cases, Int) }
func casesv() { let _: (Int, String) -> Cases = Cases.a; let _: (any P) -> Cases = Cases.c; let _: (@escaping () -> Void) -> Cases = Cases.e }
var gv: Int = 1; var gs: String = "a"; let gt: (Int, String) = (1, "b"); weak var gw: K?; var gc: Int { get { 1 } set {} }; var gf: () -> Int = { 1 }
var go: Int = 1 { didSet {} willSet {} }
class WS { weak var w: K?; unowned var u: K = K(); var t: (Int, K) = (1, K()); var f: () -> Void = {}; lazy var z: K = K(); var e: any P = PX(); static var s: K = K(); static let l: Int = 1; var o: Int?; var n: K! }
struct Sub1 { subscript<T>(_ i: T, x x: String = "a") -> T { get { i } set {} }; static subscript(_ i: Int) -> Int { 1 }; subscript(a: Int, b: K) -> String { _read { yield "" } _modify { var x = ""; yield &x } } }
extension Q where Self: K { var ks: Int { get { 1 } set {} }; mutating func km() {} }
extension Q where Self == SQ { static var one: SQ { SQ() }; func two() {} }
extension Array where Element == Int { func ai() {} }
extension Array { func at<U>(_ x: U) -> Element? { nil }; mutating func am() {} }
extension Dictionary where Value: P { func dp(_ k: Key) -> Value? { nil } }
struct NCx: ~Copyable { var n: Int; var m: String; consuming func c() {}; borrowing func b() {}; mutating func u() {}; deinit {} ; init() { n = 1; m = "" }; var g: Int { n }; subscript(_ i: Int) -> Int { n } }
struct NCh: ~Copyable { var a: NCx = NCx(); var b: NCx { _read { yield a } } }
func ncp(_ a: borrowing NCx, _ b: consuming NCx, _ c: inout NCx) -> NCx { NCx() }
func ncg<T: ~Copyable>(_ a: borrowing T, _ b: consuming T) -> T { b }
enum NCe: ~Copyable { case a(NCx), b }
struct NCb<T: ~Copyable>: ~Copyable { var t: T; init(_ t: consuming T) { self.t = t }; consuming func take() -> T { t } }
extension NCb: Copyable where T: Copyable {}
func ncb(_ a: NCb<Int>, _ b: borrowing NCb<NCx>) {}
struct IA { var a: Int { @storageRestrictions(initializes: _a, accesses: b) init(newValue) { _a = newValue } get { _a } set { _a = newValue } }; var _a: Int; var b: String; init(q: Int) { b = ""; a = q } }
class DS { func a() -> Self? { self }; var d: Self { self }; func e(_ f: (DS) -> Void) -> Self { self }; static func f() -> Self? { nil } }
func cv1(_ f: @escaping () -> Int) -> () throws -> Int { f }
func cv2(_ f: @escaping () async -> Int) -> () async throws -> Int { f }
func cv3(_ f: @escaping () -> Int) -> () async -> Int { f }
func cv4(_ f: @escaping () -> K) -> () -> K? { f }
func cv5(_ f: @escaping (K) -> Void) -> (KK) -> Void { f }
func cv6(_ f: @escaping () -> String) -> () -> String? { f }
func cv7(_ f: @escaping () -> Int) -> () throws(TE) -> Int { f }
func cv8(_ f: @escaping () -> K) -> () -> AnyObject { f }
func cv9(_ f: @escaping () -> K.Type) -> () -> AnyObject.Type { f }
func cv10(_ f: @escaping (K?) -> Void) -> (K) -> Void { f }
func cv11(_ f: @escaping (@escaping () -> K) -> Void) -> (@escaping () -> KK) -> Void { f }
func cv12(_ f: @escaping () -> (Int, K)) -> () -> (Int, K?) { f }
func cv13(_ f: @escaping () -> Unmanaged<K>) -> () -> Unmanaged<K>? { f }
class OT: NSObject {
  @objc func a(_ x: Int, done: @escaping () -> Void) throws {}
  @objc func b(done: @escaping () -> Void, more: @escaping (Int) -> Void) throws -> K2 { K2() }
  @objc func c(_ f: @escaping (NSString) -> String, _ g: @escaping () -> String?) {}
  @objc func d(_ x: K2, _ f: (() -> Void)?) throws {}
  @objc override var description: String { "" }
  override func copy() -> Any { self }
  override func isEqual(_ o: Any?) -> Bool { true }
  @objc var p: P2? { get { nil } set {} }
  @objc subscript(_ i: Int) -> String { get { "" } set {} }
  @objc var fl: (Int, Bool) -> Void = { _, _ in }
  @objc @IBAction func act(_ s: Any?) {}
  @objc func e(_ e: OE) -> OE { e }
  @objc func rng(_ r: NSRange, _ c: CGRect, _ u: UInt8, _ d: [String: Any], _ i: IndexPath, _ n: Notification) -> CGSize { CGSize() }
  @objc func q(_ p: @escaping @convention(block) (Bool) -> Void, _ c: @convention(c) (Int) -> Int) {}
  @objc dynamic func dy() -> [Int]? { nil }
  @objc func ty(_ t: AnyClass, _ u: AnyClass?) -> AnyClass? { nil }
  @objc func un(_ u: Unmanaged<K2>, _ p: OpaquePointer?, _ s: Selector, _ v: UnsafeMutablePointer<Int>?) {}
  @objc nonisolated func me() -> Self { self }
  @objc func me2() -> Self? { self }
}
class K2: NSObject {}
@objc protocol P2 { @objc var z: Bool { get set }; @objc func g(_ f: @escaping (Bool, String) -> Bool); @objc static func st(_ s: String) -> String; init(a: String) }
@objc enum OE: Int { case a, b }
func useimp(_ s: NSString, _ m: NSMutableArray, _ c: NSCache<NSString, NSString>, _ d: DateFormatter, _ fm: FileManager, _ p: P2) throws {
  _ = s.substring(from: 1); _ = s.components(separatedBy: ","); m.add(1); _ = m.object(at: 0); _ = c.object(forKey: "a"); c.setObject("a", forKey: "b")
  _ = d.string(from: Date()); _ = d.dateFormat; d.dateFormat = "x"; try fm.removeItem(atPath: ""); _ = try fm.contentsOfDirectory(atPath: ""); _ = fm.fileExists(atPath: "")
  m.sort(comparator: { a, b in .orderedSame }); m.enumerateObjects { a, i, st in }; _ = NSClassFromString("a"); _ = NSStringFromClass(K2.self); NSSetUncaughtExceptionHandler { _ in }
  _ = p.z; p.g { _, _ in true }; _ = type(of: p).st("a"); _ = NSString(string: "a").copy(); _ = CFStringCreateCopy(nil, s); _ = CFGetRetainCount(s); _ = NSMutableDictionary(capacity: 1); _ = s.length; _ = s.utf8String
  _ = NSNumber(value: true); _ = NSNumber(value: 1).boolValue; _ = Bundle.main.infoDictionary; _ = UserDefaults.standard.dictionary(forKey: ""); UserDefaults.standard.set(1, forKey: "a"); _ = ProcessInfo.processInfo.environment
  _ = NSHomeDirectory(); _ = NSSearchPathForDirectoriesInDomains(.documentDirectory, .userDomainMask, true); _ = sqrt(2.0); memcpy(malloc(1), malloc(1), 1); _ = strlen("a"); qsort(nil, 0, 0) { a, b in 0 }
}
