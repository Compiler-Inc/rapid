/// Sequences that are no collections, and the collections that wrap another one: their members are those of Sequence and
/// Collection, whatever the wrapper is.
func ticks(_ to: Double) -> [String] { stride(from: 0, through: to, by: 0.5).map { "\($0)" } }

func down(_ n: Int) -> (all: [Int], even: [Int], sum: Int) {
    let steps = stride(from: n, to: 0, by: -1)
    return (steps.map { $0 }, steps.filter { $0 % 2 == 0 }, steps.reduce(0, +))
}

func paired(_ a: [Int], _ b: String) -> [String] { zip(a, b).map { n, c in "\(n)\(c)" } }

func dot(_ a: [Double], _ b: [Double]) -> Double { zip(a, b).map { $0 * $1 }.reduce(0, +) }

func numbered(_ words: [String]) -> [String] {
    words.enumerated().filter { $0.offset > 0 }.map { "\($0.offset). \($0.element)" }
}

func countdown(_ n: Int) -> String {
    var text = ""
    for i in (1...n).reversed() where i != 2 { text += "\(i) " }
    return text + (1...n).reversed().map { "\($0)" }.joined(separator: "<")
}

func rest(_ a: [Int]) -> [Int] { a.dropFirst().filter { $0 > 1 } }

func spread<S: Sequence>(_ s: S) -> (Int, Int)? where S.Element == Int {
    guard let low = s.min(), let high = s.max(), s.contains(low) else { return nil }
    return (low, high)
}

func firsts<C: Collection>(_ c: C) -> [String] where C.Element: Comparable {
    c.sorted().prefix(2).map { "\($0)" } + [c.first.map { "\($0)" } ?? "empty"]
}
