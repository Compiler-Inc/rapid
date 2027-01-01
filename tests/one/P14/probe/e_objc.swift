import Foundation
import CoreGraphics
func cc(_ o: OBase, _ g: OGen<NSString>, _ p: OProto) {
  _ = c_int(1, 2, true); c_void()
  var a = CPlain(a: 1, b: 2), b = CPlain()
  _ = c_plain(a, &a, &b)
  _ = c_enum(.A, .A); _ = c_str("x", nil)
  c_fn({ _ in }, nil); c_blk({ _ in }, nil); c_blk_ne { _ in }
  _ = c_obj("a", ["b"], 1, nil)
  let cf = "x" as CFString
  _ = c_cf_get(cf); _ = c_cf_ret(cf, cf); _ = CMyCreateThing(cf); _ = CMyCopyThing(cf); _ = CMyGetThing(cf)
  _ = c_rect(.zero, 1); _ = c_cls(OBase.self); _ = c_sel(#selector(OBase.plain)); _ = c_name(KName(rawValue: "a")); _ = c_ret(o)
  _ = CGlobal
}
func mm(_ o: OBase, _ g: OGen<NSString>, _ p: OProto) async throws {
  _ = OBase(); _ = OBase(name: "a", count: 1); _ = try OBase(path: "x"); _ = OBase(number: 1); _ = OBase.shared()
  o.plain(); _ = o.str("a"); _ = o.ostr(nil); _ = o.arr(["a"], dict: ["a": 1]); _ = o.any(1)
  try o.save("x"); _ = try o.load(); _ = o.flag(true)
  o.cb { _, _ in }; o.cbne { _ in }
  _ = try await o.fetch(); await o.wait()
  _ = o.copyThing(); _ = o.newThing(); _ = o.mutableCopyThing(); _ = o.initThing(1); _ = o.retd(); o.eat(o); o.selfeat()
  _ = o.inner(); _ = o.utf(); _ = o.rect(.zero); _ = o.k(OBase.self); _ = o.proto(p); _ = o.nm(KName(rawValue: "a")); _ = o.en(.A, opt: .A)
  var s: NSString? = nil, n = 1; o.out(&s, num: &n); _ = o.blockret()
  _ = o.name; o.name = "b"; _ = o.next; o.next = nil; _ = o.del; o.del = p; o.count = 2; _ = o.count; o.handler = nil; _ = o.handler; _ = OBase.cur
  _ = o[0]; o[1] = 2
  _ = g.get(); g.put("a"); _ = g.all()
  p.req("x"); _ = p.opt?(1); _ = p.pname
}
class Sub: OBase {
  var plainSwift = 1
  @objc var os: String = ""
  @objc var oi: Int = 1
  @objc var oo: OBase? = nil
  @objc weak var ow: OBase?
  @objc var oc: (() -> Void)? = nil
  @objc func o1() {}
  @objc func o2(_ s: String, _ a: [Int], _ x: Any, _ o: OBase?) -> String { s }
  @objc func o3() throws {}
  @objc func o4(_ x: Int) throws -> String { "" }
  @objc func o5() async -> Int { 1 }
  @objc func o6(_ x: String) async throws -> String { x }
  @objc func o7(_ f: @escaping (String) -> Int) -> (() -> Void)? { nil }
  @objc func o8(_ f: (OBase) -> Void) {}
  @objc func copyIt() -> OBase { self }
  @objc func newOne() -> OBase { self }
  @objc static func o9(_ b: Bool) -> Bool { b }
  @objc func o10(_ x: AnyClass, _ y: Selector, _ r: CGRect) -> CGRect { r }
  @objc func o11(_ b: borrowing OBase, _ c: __owned OBase) {}
  @objc func o12() -> Self { self }
  @objc subscript(s: String) -> OBase { get { self } set {} }
  @objc dynamic func dyn(_ s: String) {}
  @objc init(q: String) { super.init(name: q, count: 1) }
  override init(name: String, count: Int) { super.init(name: name, count: count) }
  override func str(_ s: String) -> String { s }
  override func plain() {}
  func sw(_ s: String) {}
  deinit {}
}
class Adopt: NSObject, OProto { func req(_ s: String) {}; var pname: String = "" }
@objc protocol SP { func a(_ s: String); @objc optional func b() -> Int; var c: String { get set } }
func useSP(_ x: SP) { x.a("s"); _ = x.b?(); _ = x.c; x.c = "d" }
func useURL(_ u: URL, _ d: Date, _ x: Data, _ i: IndexPath, _ n: Notification, _ r: URLRequest, _ g: CGFloat, _ c: CGPoint) {}
func useLib(_ u: URL) async throws { _ = try Data(contentsOf: u); _ = u.path; _ = URL(string: "a"); _ = Date() ; _ = try await URLSession.shared.data(from: u); _ = "a".uppercased(); _ = [1].map { $0 }; print("a"); var a = [1]; a.append(2); _ = "a" + "b"; _ = a.sorted { $0 < $1 }; _ = a.first; _ = a.reduce(0, +); try JSONDecoder().decode(Int.self, from: Data()); NotificationCenter.default.post(name: .init("a"), object: nil) }
func fnc(_ f: @convention(block) (String, OBase?) -> [Int], _ g: @convention(c) (OBase) -> OBase, _ h: @escaping @convention(block) () -> Void) {}
@_cdecl("cd") public func cd(_ x: Int, _ p: UnsafePointer<Int8>) -> Int { x }
func conv(_ f: @escaping (String) -> Int) -> @convention(block) (String) -> Int { f }
func conv2(_ f: @escaping @convention(block) (String) -> Int) -> (String) -> Int { f }
@objc class ObjCRoot: NSObject { @objc @IBAction func act(_ s: Any?) {} }
@objc enum OE: Int { case a, b }
class Usage: NSObject { @objc func e(_ x: OE) -> OE { x }; @objc func u(_ u: URL, _ d: Date?) -> Data { Data() }; @objc func cp(_ x: NSString, _ s: Set<String>, _ d: [String: Any]) -> NSObject { x } }
func blkuse(_ b: Blk) async throws {
  b.mapString { a, c in a }; _ = b.lastProblem(); _ = b.when(); b.handler()("a"); _ = b.maker()(); b.title = "a"; _ = b.title; b.list = nil; _ = b.newest; _ = b.newThing
  _ = await b.load(1); _ = try await b.save(2)
}
func mt1(_ f: @escaping () -> KM2.Type) -> () -> KM1.Type { f }
func mt2(_ f: @escaping (KM1?) -> Void) -> (KM2?) -> Void { f }
func mt3(_ f: @escaping () -> KM1) -> () -> KM1?? { f }
func mt4(_ f: @escaping () -> KM1?) -> () -> KM1?? { f }
func mt5(_ f: @escaping (inout KM1) -> Void) -> (inout KM1) throws -> Void { f }
func mt6(_ f: @escaping @Sendable () -> Void) -> () -> Void { f }
class KM1 {}; class KM2: KM1 {}
