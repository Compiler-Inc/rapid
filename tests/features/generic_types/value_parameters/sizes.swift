@available(macOS 26, iOS 26, *)
struct Grid<let rows: Int, let columns: Int>: Equatable {
    var cells: [Int]
    static var size: Int { rows * columns }
    var text: String { "\(rows)x\(columns)" }
    func turned() -> Grid<columns, rows> { Grid<columns, rows>(cells: cells) }
}

@available(macOS 26, iOS 26, *)
extension Grid where rows == columns {
    var trace: Int { (0..<rows).reduce(0) { $0 + cells[$1 * columns + $1] } }
}

@available(macOS 26, iOS 26, *)
extension Grid where rows == 1 { var isLine: Bool { columns > 1 } }

protocol Sized { static var count: Int { get } }

@available(macOS 26, iOS 26, *)
struct Fixed<let n: Int>: Sized, Hashable { static var count: Int { n } }

func total<A: Sized, B: Sized>(_ a: A, _ b: B) -> Int { A.count + B.count }

@available(macOS 26, iOS 26, *)
class Buffer<let capacity: Int, Element> {
    var items: [Element] = []
    func add(_ x: Element) -> Bool {
        guard items.count < capacity else { return false }
        items.append(x)
        return true
    }
}

@available(macOS 26, iOS 26, *)
final class Pair: Buffer<2, String> { override func add(_ x: String) -> Bool { super.add(x + "!") } }

@available(macOS 26, iOS 26, *)
func value<let n: Int>(_ x: Fixed<n>) -> Int { n }
