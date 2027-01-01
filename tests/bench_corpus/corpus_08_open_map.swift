import Darwin

enum Slot<Key, Value> {
    case empty
    case removed
    case occupied(Key, Value)
}

// Linear probing must keep searching beyond the first tombstone on updates.
struct OpenMap<Key: Equatable, Value> {
    private let hash: (Key) -> Int
    private var slots: [Slot<Key, Value>]
    private var used = 0
    private(set) var count = 0

    init(hash: @escaping (Key) -> Int) {
        self.hash = hash
        slots = Array(repeating: .empty, count: 16)
    }

    private func locate(_ key: Key) -> Int {
        let mask = slots.count - 1
        let start = hash(key) & mask
        var vacant: Int?
        for offset in slots.indices {
            let index = (start + offset) & mask
            switch slots[index] {
            case .empty:
                return vacant ?? index
            case .removed:
                if vacant == nil { vacant = index }
            case .occupied(let candidate, _):
                if candidate == key { return index }
            }
        }
        preconditionFailure("missing empty slot after a full probe cycle")
    }

    private mutating func rebuild() {
        let old = slots
        let capacity = count * 2 > old.count ? old.count * 2 : old.count
        slots = Array(repeating: .empty, count: capacity)
        used = 0
        for entry in old {
            if case .occupied(let key, _) = entry {
                let i = locate(key)
                slots[i] = entry
                used += 1
            }
        }
        precondition(used == count)
    }

    func get(_ key: Key) -> Value? {
        let i = locate(key)
        if case .occupied(_, let value) = slots[i] { return value }
        return nil
    }

    @discardableResult
    mutating func put(_ key: Key, value: Value) -> Value? {
        if (used + 1) * 4 >= slots.count * 3 { rebuild() }
        let i = locate(key)
        let old = slots[i]
        slots[i] = .occupied(key, value)
        switch old {
        case .empty:
            used += 1
        case .removed:
            break
        case .occupied(_, let previous):
            return previous
        }
        count += 1
        return nil
    }

    mutating func remove(_ key: Key) -> Value? {
        let index = locate(key)
        guard case .occupied(_, let value) = slots[index] else { return nil }
        slots[index] = .removed
        count -= 1
        return value
    }
}

struct StockID: Equatable {
    let depot: Int
    let item: Int

    var bucket: Int {
        // Deliberately let adjacent product variants start in the same bucket.
        (item / 3) &* 16777619 ^ (depot &* 65599)
    }
}

func catalog(_ size: Int) -> [StockID] {
    var keys: [StockID] = []
    for i in 0..<size { keys.append(StockID(depot: i % 23, item: i / 23)) }
    return keys
}

@inline(never)
func auditStock(_ keys: [StockID]) -> UInt64 {
    var stock = OpenMap<StockID, Int> { $0.bucket }
    var digest: UInt64 = 0
    for i in keys.indices { stock.put(keys[i], value: i + 1) }
    precondition(stock.count == keys.count)

    for cycle in 0..<12 {
        var removed = 0
        for i in keys.indices where (i + cycle) % 3 == 0 {
            let previous = stock.remove(keys[i])!
            digest = digest &* 257 ^ UInt64(previous)
            removed += 1
        }
        precondition(stock.count == keys.count - removed)
        for i in keys.indices {
            let index = i * 421 % keys.count
            let key = keys[index]
            let old = stock.get(key)
            let quantity = (old ?? 0) + cycle + index % 97
            let replaced = stock.put(key, value: quantity)
            precondition(replaced == old)
            digest = digest &* 65537 &+ UInt64(quantity)
        }
        precondition(stock.count == keys.count)
    }
    for key in keys {
        digest = digest &* 31 ^ UInt64(stock.get(key)!)
    }
    return digest
}

let items = catalog(8192)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = auditStock(items)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
