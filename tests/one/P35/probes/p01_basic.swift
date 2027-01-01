import Foundation

public class A: NSObject {
  var n: Int = 7
  @objc var s: String = "x"
  @objc func go() {}
  func plain() -> Int { return n }
}
