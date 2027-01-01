struct Steps {
    let two: () -> Int = { 2 }
    var next: (Int) -> Int = { $0 + 1 }
    var note: ((String) -> Void)? = { _ in }
    let nested: () -> () -> Int = { { 5 } }
    let table: [(String, (Int) -> Int)] = [("add", { $0 + 1 }), ("double", { $0 * 2 })]
    static let shared: @Sendable (Int) -> Int = { $0 * 10 }
}

final class Box {
    var words: [String] = { var a = ["x"]; a.append("y"); return a }()
    let below: (Int, Int) -> Bool = { $0 < $1 }
    var twice = { (n: Int) in n * 2 }
    var count = [1, 2, 3].filter { $0 > 1 }.count
}

struct Pair<T: Equatable> {
    var value: T
    var same: (T, T) -> Bool = { $0 == $1 }
    var all: (T) -> [T] = { [$0, $0] }
}

actor Counter {
    let step: @Sendable (Int) -> Int = { $0 + 3 }
    func apply(_ f: @Sendable (Int) -> Int = { $0 * 3 }) -> Int { step(f(2)) }
}

func each(_ n: Int, _ f: (Int) -> Int = { $0 + 1 }, done: @escaping () -> Void = {}) -> Int {
    done()
    return f(n)
}

struct Maker {
    var n: Int
    init(_ make: () -> Int = { 6 }) { n = make() }
    func go(_ f: (Int) -> Int = { $0 * 2 }) -> Int { f(n) }
}

func steps() -> [Int] {
    var s = Steps()
    let first = s.next(1)
    s.next = { $0 * 9 }
    s.note?("a")
    return [s.two(), first, s.next(2), s.nested()(), s.table[0].1(5), s.table[1].1(5), Steps.shared(4)]
}
