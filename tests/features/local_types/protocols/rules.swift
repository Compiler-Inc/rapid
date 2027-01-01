func total(_ numbers: [Int]) -> Int {
    protocol Rule {
        var weight: Int { get }
        func apply(_ n: Int) -> Int
    }
    struct Double: Rule {
        var weight = 2
        func apply(_ n: Int) -> Int { n * weight }
    }
    final class Counting: Rule {
        var weight = 0
        func apply(_ n: Int) -> Int {
            weight += 1
            return n + weight
        }
    }
    let rules: [any Rule] = [Double(), Counting()]
    return numbers.reduce(0) { sum, n in rules.reduce(sum) { $0 + $1.apply(n) } } + rules.map { $0.weight }.reduce(0, +)
}
