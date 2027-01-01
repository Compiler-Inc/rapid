import Foundation
import CoreGraphics
func dict(_ unit: String?, _ n: Double?) -> [String: Any] { ["unit": unit ?? NSNull(), "n": n ?? NSNull(), "s": "x"] }
func one(_ s: String?) -> Any { let v: Any = s ?? NSNull(); return v }
func assign(_ s: String?) -> Any { var v: Any; v = s ?? NSNull(); return v }
func arr(_ s: String?) -> [Any] { [s ?? NSNull(), 1] }
struct P { var x: Int }
protocol Q { }
extension P: Q { }
struct R: Q { }
func q(_ p: P?) -> any Q { p ?? R() }
func nest(_ a: Date?, _ b: Date?, c: Date) -> Date? { let r: Date? = c == Date(timeIntervalSince1970: 0) ? nil : (a ?? b); return r }
struct Row { var est: Date?; var k: Int }
func row(_ a: Date?, _ b: Date?, past: Bool) -> Row { Row(est: (past ? nil : (a ?? b)), k: 1) }
final class Box { var colors: [Any]? ; var values: [Any]?; var plain: [Any] = [] }
struct C { let v: Int; var cg: CGFloat { CGFloat(v) } }
class Shape { let n: Int; init(_ n: Int) { self.n = n } }
final class Sub: Shape { }
struct Drawn { let overlay: Sub }
func take(_ s: [Shape]) -> Int { s.reduce(0) { $0 + $1.n } }
func fill(_ b: Box, _ cs: [C]) {
    b.colors = cs.map { $0.cg }
    b.values = cs.map { NSNumber(value: $0.v) }
    b.plain = cs.map(\.cg)
}
func fillPath(_ b: Box, _ cs: [C]) { b.colors = cs.map(\.cg) }
func over(_ d: [Int: Drawn]) -> Int { take(d.values.map(\.overlay)) }
func over2(_ d: [Drawn]) -> Int { take(d.map { $0.overlay }) }
func ret(_ cs: [C]) -> [Any] { cs.map { $0.v } }
func opt(_ cs: [C]) -> [Int?] { cs.map { $0.v } }
func opt2(_ cs: [C]) -> [Int?]? { cs.map(\.v) }
