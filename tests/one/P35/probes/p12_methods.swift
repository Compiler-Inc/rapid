import Foundation
import CoreGraphics
class V: NSObject {
  @objc func a0() {}
  @objc func a1(_ x: Int) {}
  @objc func a2(x: Int) {}
  @objc func a3(with x: Int, and y: String) -> Bool { true }
  @objc func a4(_ x: Int, _ y: Int) {}
  @objc func a5(_ r: CGRect, _ s: NSRange) -> CGSize { .zero }
  @objc func a6(_ f: Float, _ d: Double, _ b: Bool, _ i: Int8) {}
  @objc func a7(_ f: @escaping (Int) -> Void) {}
  @objc func a8(_ f: () -> Void) {}
  @objc func a9() throws {}
  @objc func b1(_ x: Int) throws -> String { "" }
  @objc func b2() async {}
  @objc func b3() async -> Int { 3 }
  @objc func b4(_ x: Int) async throws -> String { "" }
  @objc func b5(_ e: Error) {}
  @objc func b6(_ e: Error?) -> [String] { [] }
  @objc func b7() -> Self { self }
  @objc func b8(_ s: Selector) -> AnyClass { V.self }
  @objc func b9(_ s: UnsafeMutablePointer<ObjCBool>, _ p: AutoreleasingUnsafeMutablePointer<NSError?>?) {}
  @objc(doIt:with:) func c1(_ a: Int, _ b: Int) {}
  @objc dynamic func c2() {}
  @objc final func c3() {}
  @objc private func c4() {}
  @objc static func c5() {}
  @objc class func c6(_ x: Int) {}
  @IBAction func c7(_ s: Any) {}
  @objc subscript(i: Int) -> NSString { get { "" } set {} }
  @objc subscript(k: NSString) -> NSString { "" }
  @objc func c9() -> Unmanaged<NSObject> { Unmanaged.passRetained(self) }
  @objc func withX(_ x: Int) {}
  @objc func d1(for x: Int) {}
  @objc func d2(forKey x: Int, handler h: (() -> Void)?) {}
  @objc @MainActor func d3() {}
  @objc func d4(_ x: Int, completion: @escaping @Sendable (Data?, URLResponse?, Error?) -> Void) {}
  @objc func d5(_ v: V, _ d: NSDictionary, _ u: URL, _ dt: Date) {}
  @nonobjc func d6() {}
  override var description: String { "" }
  override func isEqual(_ o: Any?) -> Bool { true }
  override var hash: Int { 3 }
  override class func load2() {}
}
extension NSObject { @objc class func load2() {} }
