class K { static let wait = 2.0; static func cleared(_ x: Int) -> Int { x }; var p = 1
  func f() -> Double { let e = 1 + Self.wait; return e }
  func g() -> Int { Self.cleared(3) } }
final class L { static let wait = 2.0; func f() -> Double { 1 + Self.wait } }
class M: K { class var kind: String { "M" }; func h() -> String { Self.kind + "\(Self.wait)" } }
class N: M { override class var kind: String { "N" } }
