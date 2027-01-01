import Foundation
public class Part: NSObject {
  @objc public var plain: Int = 1
  @objc public var made: Int { get { plain * 10 } set { plain = newValue / 10 } }
  @objc public var isOn: Bool { @objc(isItOn) get { plain > 0 } }
  @objc public final var last: Int = 4
  public override init() {}
}
public struct Holder { public var part: Part }
