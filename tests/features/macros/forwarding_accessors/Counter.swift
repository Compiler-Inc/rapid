enum Depth {
    @TaskLocal static var current = 1
}

enum __Entry_count {
    static let key = 0
}

struct Counter {
    var value = 0
    var writes = 0

    subscript(index: Int) -> Int {
        get { value + index }
        set { value = newValue - index }
    }

    var count: Int {
        get { return self[__Entry_count.key] }
        set {
            writes += 1
            value = newValue
        }
    }
}

func recordWrites() -> Int {
    var counter = Counter()
    counter.count += Depth.current
    counter.count += 2
    return counter.writes * 10 + counter.count
}
