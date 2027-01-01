final class Shelf {
    var lines: [String] = []
    subscript(_ key: () -> Int) -> Int {
        get { lines.append("get \(key())"); return 100 }
        set { lines.append("set \(key()) \(newValue)") }
    }
    subscript(kept key: @escaping () -> Int) -> Int {
        get { lines.append("get kept \(key())"); return 100 }
        set { lines.append("set kept \(key()) \(newValue)") }
    }
}

struct Counter {
    var value = 1
    mutating func next() -> Int { value += 10; return value }
}

func places(_ shelf: Shelf) -> Int {
    var counter = Counter(), last = 0
    (shelf[{ [value = counter.value] in value }], last) = (counter.next(), 2)
    (shelf[kept: { [value = counter.value] in value }], last) = (counter.next(), last + 1)
    (shelf[{ counter.value }], last) = (counter.next(), last + 1)
    return last
}

func generic<T>(_ shelf: Shelf, _ start: T, _ later: T, _ number: @escaping (T) -> Int) -> Int {
    var held = start, count = 0
    func change() -> Int { held = later; return 5 }
    (shelf[{ [held] in number(held) }], count) = (change(), 1)
    (shelf[{ [n = number(held), count] in n + count }], count) = (change(), 2)
    return count
}
