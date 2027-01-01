nonisolated(unsafe) var log: [String] = []

func made<T>(_ name: String, _ value: T) -> T {
    log.append(name)
    return value
}

func taken() -> String {
    defer { log = [] }
    return log.joined(separator: " ")
}

struct Gauge {
    var first = made("first", 1)
    private var stored: Int
    var level: Int = made("level", 7) {
        @storageRestrictions(initializes: stored)
        init(initial) {
            log.append("init(\(initial))")
            stored = initial * 10
        }
        get { stored }
        set { log.append("set(\(newValue))"); stored = newValue }
    }
    var last = made("last", "z")
}

struct Pair {
    var low: Int
    private var kept: [Int]
    var high: Int {
        @storageRestrictions(initializes: kept, accesses: low)
        init(top) { kept = [low, top] }
        get { kept[1] }
        set { kept[1] = newValue }
    }
    var all: [Int] { kept }
}

struct Wrapped<Value> {
    private var box: [Value]
    let label: String
    var value: Value {
        @storageRestrictions(initializes: box)
        init(first) { box = [first, first] }
        get { box[1] }
        set { box.append(newValue); box.swapAt(1, box.count - 1) }
    }
    var count: Int { box.count }
}

struct Written {
    private var stored: Int
    var level: Int = made("level", 3) {
        @storageRestrictions(initializes: stored)
        init(initial) { log.append("init(\(initial))"); stored = initial }
        get { stored }
        set { log.append("set(\(newValue))"); stored = newValue }
    }

    init() {}
    init(twice value: Int) {
        level = value
        level = value * 2
    }
    init(other value: Int) {
        self.init()
        level = value
    }
}

final class Counter {
    private var stored: Int
    let name: String
    var count: Int = made("count", 5) {
        @storageRestrictions(initializes: stored)
        init(initial) { log.append("init(\(initial))"); stored = initial }
        get { stored }
        set { log.append("set(\(newValue))"); stored = newValue }
    }

    init(name: String) { self.name = name }
    init(name: String, count: Int) {
        self.count = count
        self.name = name
        self.count += 1
    }
}
