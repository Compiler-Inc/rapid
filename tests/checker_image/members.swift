import Foundation
class Base { class var tag: String { "b" }; func line() -> String { "x" } }
final class Derived: Base { override class var tag: String { "d" } }
protocol Labeled { var label: String { get } }
class Shape { var side = 1.0; func area() -> Double { side * side } }
final class Tile: Shape, Labeled { let label = "t" }
func grow(_ x: any Shape & Labeled) -> Double { x.side += 1; return x.area() + Double(x.label.count) }
struct Key: Hashable { var n = 1 }
enum Kind: Hashable { case a, b(Int) }
enum Raw: String { case p, q }
struct Item: Codable { var name = "n" }
actor Writer {
    var text = ""
    func put() { text += "x" }
    nonisolated func now() { assumeIsolated { $0.text += "y" } }
}
let h: Int = Key().hashValue, k: Int = Kind.b(2).hashValue, r = Raw.p.hashValue == Raw.p.hashValue
let m = NSMutableString(string: "copy")
let ten = NSDecimalNumber(value: 10)
let list = NSMutableArray(array: [1, 2])
class Duty: NSObject { @objc func work(_ s: String) -> String { s } ; @objc func none() {} }
let d = Duty()
let u = d.perform(#selector(Duty.work(_:)), with: "hard")
d.perform(#selector(Duty.none))
func save(_ e: any Encoder) throws { try Item().encode(to: e) }
let w = Writer()
print(grow(Tile()), h == Key().hashValue, k == Kind.b(2).hashValue, r, m, ten, u != nil)
_ = w.unownedExecutor
