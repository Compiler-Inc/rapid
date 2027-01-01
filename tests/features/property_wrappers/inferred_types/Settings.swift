@propertyWrapper
struct Tracked<Value> {
    private var value: Value
    private(set) var reads = 0
    var wrappedValue: Value {
        mutating get { reads += 1; return value }
        set { value = newValue }
    }
    var projectedValue: Tracked<Value> {
        get { self }
        set { self = newValue }
    }

    init(wrappedValue: Value) { value = wrappedValue }
    init(wrappedValue: Value, start: Int) { value = wrappedValue; reads = start }
}

struct Entry {
    var key: String
    var weight = 1.5
}

func makeEntry(_ key: String) -> Entry { Entry(key: key) }

/* No type is written: each one follows from the value. */
struct Settings {
    @Tracked var entry = makeEntry("first")
    @Tracked var pairs = ["a": [1, 2], "b": []]
    @Tracked(start: 10) var ratio = 3 / 2.0
    @Tracked var pick = [1, 2, 3].map { $0 * 2 }.first
}

final class Store {
    @Tracked var name = "x" + "y"
    @Tracked private var hidden = (left: 1, right: "r")
    var both: String { "\(name) \(hidden.right)" }
}

func locals(_ n: Int) -> [String] {
    @Tracked var entry = makeEntry("local")
    @Tracked var sum = (0..<n).reduce(0) { $0 + $1 }
    entry.weight += 2
    sum += 1
    let more = { sum += 10; return sum }
    return [entry.key, "\(entry.weight)", "\(more())", "\(sum)", "\($sum.reads)"]
}
