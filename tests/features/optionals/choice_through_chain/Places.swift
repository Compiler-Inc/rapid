import Foundation
import AppKit
final class Lay { var alpha: CGFloat = 5; var constant: CGFloat = 5; var o: CGFloat? = 2; var name = ""; var d = 1.0 }
struct Col: Equatable { var n: Int; static let a = Col(n: 1), b = Col(n: 2); static var zero: Col { Col(n: 0) } }
struct Est { var at: Date?; var all: [Col] = [Col(n: 9)] }
extension CGFloat { static let space4: CGFloat = 4 }
final class Own { weak var l: Lay?; var k: Lay? = Lay()
  func f(_ c: Bool) { l?.alpha = c ? 1 : .zero; k?.constant = c ? .zero : -.space4; k?.alpha = c ? -.space4 : .zero; k?.o = c ? 1 : .zero; k?.d = c ? 1 : .zero
    let g = { [weak self] in self?.k?.alpha = c ? 7 : .zero; self?.k?.name = c ? "x" : .init() }; g() } }
func pal(_ e: Est, _ c: Bool) -> Col { let sky = e.all.isEmpty ? Col.b : e.all[min(Int((0.4 * Double(e.all.count - 1)).rounded()), e.all.count - 1)]; return sky }
func im(_ c: Bool) -> NSImage? { let logo = c ? NSImage(size: .zero) : NSImage(named: "none here"); return logo }
func take(_ s: String, style: Col, z: Col? = nil) -> Int { style.n + (z?.n ?? 0) }
func impl(_ c: Bool, _ l: [Int]) -> Int { take("a", style: c ? .a : .b, z: c ? .a : nil) + take("b", style: c ? .a : l.isEmpty ? .b : .zero) }
