protocol CacheObserver: AnyObject {
    func cacheDropped(_ description: String)
}

struct CacheKey<Owner: Hashable>: Hashable {
    let owner: Owner
    let page: Int8
}

final class Cache<Key: Hashable, Value> {
    private var values: [Key: Value] = [:]
    private var order: [Key] = []
    private(set) var misses = 0
    let capacity: Int
    weak var observer: (any CacheObserver)?

    init(capacity: Int) {
        self.capacity = capacity
    }

    func value(for key: Key, make: (Key) throws -> Value) rethrows -> Value {
        if let found = values[key] {
            return found
        }
        misses += 1
        let made = try make(key)
        values[key] = made
        order.append(key)
        if order.count > capacity {
            let oldest = order.removeFirst()
            if let dropped = values.removeValue(forKey: oldest) {
                observer?.cacheDropped("\(dropped)")
            }
        }
        return made
    }

    subscript(key: Key) -> Value? {
        return values[key]
    }
}

extension Cache where Value: Comparable {
    var largest: Value? {
        return values.values.max()
    }
}
