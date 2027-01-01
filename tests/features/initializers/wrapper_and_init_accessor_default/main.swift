@propertyWrapper struct Box<T> {
    var wrappedValue: T
}

final class Stats {
    var writes = 0
}

struct Entry {
    @Box var tag: Int
    private var storage: Int
    private var stats: Stats
    var count: Int = 7 {
        @storageRestrictions(initializes: storage, stats)
        init(initialValue) {
            storage = initialValue
            stats = Stats()
            stats.writes += 1
        }
        get { storage }
        set {
            storage = newValue
            stats.writes += 1
        }
    }
    var writes: Int { stats.writes }
}

var first = Entry(tag: 1, count: 5)
print(first.count, first.writes)
first.count = 3
print(first.count, first.writes)
let second = Entry(tag: 2)
print(second.count, second.writes)
