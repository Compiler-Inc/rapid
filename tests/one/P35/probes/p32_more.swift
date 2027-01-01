import Foundation
class A: NSObject {
  @objc func move(x: Int) {}
  @objc func moveTo(x: Int) {}
  @objc func moveto(x: Int) {}
  @objc func to(x: Int) {}
  @objc func m1(above x: Int) {}
  @objc func m2(after x: Int) {}
  @objc func m3(along x: Int) {}
  @objc func m4(alongside x: Int) {}
  @objc func m5(as x: Int) {}
  @objc func m6(before x: Int) {}
  @objc func m7(below x: Int) {}
  @objc func m8(following x: Int) {}
  @objc func m9(given x: Int) {}
  @objc func n1(in x: Int) {}
  @objc func n2(including x: Int) {}
  @objc func n3(inside x: Int) {}
  @objc func n4(into x: Int) {}
  @objc func n5(matching x: Int) {}
  @objc func n6(of x: Int) {}
  @objc func n7(on x: Int) {}
  @objc func n8(passing x: Int) {}
  @objc func n9(preceding x: Int) {}
  @objc func o1(since x: Int) {}
  @objc func o2(to x: Int) {}
  @objc func o3(until x: Int) {}
  @objc func o4(using x: Int) {}
  @objc func o5(via x: Int) {}
  @objc func o6(when x: Int) {}
  @objc func o7(within x: Int) {}
  @objc func o8(during x: Int) {}
  @objc func o9(than x: Int) {}
  @objc func q1(against x: Int) {}
  @objc func q2(toString x: Int) {}
  @objc func q3(tostring x: Int) {}
  @objc func q4(byURL x: Int) {}
  @objc func q5(To x: Int) {}
  @objc func q6(inURL x: Int) {}
  @objc func q7(INx x: Int) {}
  @objc func q8(near x: Int) {}
  @objc func q9(under x: Int) {}
  @objc func r1(over x: Int) {}
  @objc func r2(through x: Int) {}
  @objc func r3(without x: Int) {}
  @objc func r4(between x: Int) {}
  @objc func r5(about x: Int) {}
  @objc func r6(x: Int) async throws {}
  @objc func r7(x: Int, f: (() -> Void)?) throws {}
  @objc func r9() async -> String? { nil }
  @objc var blk: @convention(block) () -> Void = {}
  @objc var oblk: (@convention(block) () -> Void)? = nil
  @objc var err: Error = NSError()
  @objc var nn: Notification.Name = .init("")
  @objc var arr: [NSObject]? = nil
  @objc var cf: CFString = "" as CFString
  @objc var cfn: @convention(c) () -> Void = {}
  @objc var pc: P? = nil
  @objc var url: URL? = nil
  @objc var num: NSNumber? = nil
  @objc var any: AnyObject = NSObject()
  @objc unowned(unsafe) var uw: NSObject
  @objc @NSCopying var cp: NSString? = nil
  @objc let ls: String = ""
  @objc weak var pw: P?
  @objc var cb: ComparisonResult = .orderedSame
  override init() { uw = NSObject(); super.init() }
}
class C {}
@objc protocol P {}
class T1: UITestBase { override var isOn: Bool { get { true } set {} }; override func foo(_ x: Int) {}; override var plain: Int { didSet {} } }
class UITestBase: NSObject { @objc(isOn) var isOn: Bool = false; @objc(fooBar:) func foo(_ x: Int) {}; @objc var plain = 0 }
class T2: Operation { override var isFinished: Bool { true }; override var name: String? { get { nil } set {} }; override var queuePriority: Operation.QueuePriority { get { .normal } set {} } }
