protocol FromText { init?(text: String) }
extension Int: FromText { init?(text: String) { self.init(text) } }
extension String: FromText { init?(text: String) { self = text } }
extension FromText where Self: RawRepresentable, RawValue: FromText {
  init?(text: String) {
    guard let raw = RawValue(text: text), let v = Self(rawValue: raw) else { return nil }
    self = v
  }
}
protocol Named { associatedtype Mark; static var mark: Mark { get } }
protocol Titled {}
struct Mark { var outer = true }
extension Titled where Self: Named & CaseIterable, Mark == String, AllCases == [Self] {
  func title(_ m: Mark) -> Mark { Self.mark + m }
  static func first() -> AllCases.Element { allCases[0] }
  static func all() -> AllCases { let x: AllCases = allCases; return x }
}
enum Level: Int, FromText { case low = 1, high }
enum Tint: String, FromText, Titled, Named, CaseIterable { case red, blue; static var mark: String { "tint " } }
protocol Maker { func make(_ s: String) -> String }
extension Maker where Self: RawRepresentable, RawValue == String {
  func make(_ s: String) -> String { let r: RawValue = rawValue; return s + r }
}
extension Tint: Maker {}
