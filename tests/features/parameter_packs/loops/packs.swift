func names<each T>(_ value: repeat each T) -> [String] {
    var all: [String] = []
    for x in repeat each value { all.append("\(x)") }
    return all
}

func less<each T: Comparable>(_ a: (repeat each T), _ b: (repeat each T)) -> Bool {
    for (x, y) in repeat (each a, each b) {
        if x < y { return true }
        if x > y { return false }
    }
    return false
}

func equal<each T: Equatable>(_ a: (repeat each T), _ b: (repeat each T)) -> Bool {
    var same = true
    repeat (same = same && (each a) == (each b))
    return same
}

func firstInt<each T>(_ value: repeat each T) -> Int? {
    for x in repeat each value {
        guard let i = x as? Int else { continue }
        if i < 0 { break }
        return i
    }
    return nil
}

func together<each T>(_ value: repeat (each T)?) -> (repeat each T)? {
    for x in repeat each value { guard x != nil else { return nil } }
    return (repeat (each value)!)
}

struct Shelf {
    var count = 0
    mutating func add<each T>(_ type: repeat (each T).Type) { for _ in repeat each type { count += 1 } }
    subscript<each K: Hashable>(_ key: repeat each K) -> Int {
        var sum = 0
        for k in repeat each key { sum += "\(k)".count }
        return sum
    }
}

extension Array {
    func total<each S: Sequence>(with other: repeat each S) -> Int {
        var n = count
        for s in repeat each other { for _ in s { n += 1 } }
        return n
    }
}
