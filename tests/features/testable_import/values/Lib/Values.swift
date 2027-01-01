struct Pair { var a: Int; var b = "b" }
public struct Counted { var count = 0; private(set) var steps = 0; mutating func step() { count += 2; steps += 1 } }
enum Way { case up, down(Int) }
enum Fault: Error, Equatable { case negative(Int), empty }
struct Money: Equatable, Sendable {
    var cents: Int
    fileprivate var tag = 0
    init(cents: Int) { self.cents = cents }
    static let zero = Money(cents: 0)
}
func parse(_ s: String) throws -> Money {
    guard let n = Int(s) else { throw Fault.empty }
    if n < 0 { throw Fault.negative(n) }
    return Money(cents: n)
}
func largest<T: Comparable>(_ a: [T]) -> T? {
    var best: T?
    for x in a { if let b = best { if x > b { best = x } } else { best = x } }
    return best
}
extension Int { var squared: Int { self * self } }
extension String { static let mark = "#" }
