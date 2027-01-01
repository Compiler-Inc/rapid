// A nil that the wanted type has too stays a nil. One in a level too many makes the cast fail.
class Base { var n = 1 }
final class Derived: Base {}
func text(_ x: Any?) -> String { "\(x is String) \(String(reflecting: x as? String))" }
func textOptional(_ x: Any?) -> String { "\(x is String?) \(String(reflecting: x as? String?))" }
func inner(_ x: Any??) -> String { "\(x is Int?) \(String(reflecting: x as? Int?))" }
func deeper(_ x: Any?) -> String { "\(x is Int??) \(String(reflecting: x as? Int??))" }
func forced(_ x: Any??) -> Int? { x as! Int? }
func derived(_ x: Base??) -> String { (x as? Derived?).map { $0.map { "derived \($0.n)" } ?? "nil" } ?? "failed" }
func forcedDerived(_ x: Base?) -> Derived? { x as! Derived? }
func list(_ x: [Any]??) -> String { "\(x is [Int]?) \(String(reflecting: x as? [Int]?))" }
func forcedList(_ x: [Any]?) -> [Int]? { x as! [Int]? }
func table(_ x: [String: Any]?) -> [String: Int]? { x as? [String: Int] }
func pair(_ x: Any?) -> String { (x as? (Int, String)).map { "\($0.0) \($0.1)" } ?? "no pair" }
func function(_ x: Any?) -> Int { (x as? (Int) -> Int)?(3) ?? -1 }
func functionOptional(_ x: Any??) -> String {
    guard let found = x as? ((Int) -> Int)? else { return "failed" }
    if let call = found { return "\(call(4))" }
    return "nil"
}
func type(_ x: Any.Type?) -> String {
    if let found = x as? Base.Type { return "\(found)" }
    return "no"
}
func ignored(_ x: Any??) { _ = x as? Int?; _ = x as? Derived?; _ = x is String? }
