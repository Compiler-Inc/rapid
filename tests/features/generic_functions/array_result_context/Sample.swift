protocol Countable {
    var count: Int { get }
}

struct Sample<T>: Countable { let count: Int }

func total(_ parts: [Countable]) -> Int {
    parts.reduce(0) { $0 + $1.count }
}

extension Int {
    func sample<T>(_ n: Int) -> Sample<T> { Sample(count: n + self) }
}

enum Counter: Int {
    case first = 1

    func seed<T>(_ n: Int) -> Sample<T> { Sample(count: n) }

    func make<T>(_ n: Int) -> Sample<T> {
        let left = total([self.seed(n), Sample<T>(count: 3)])
        return Sample(count: total([Sample<T>(count: left), self.rawValue.sample(n)]))
    }
}
