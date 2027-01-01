final class Cache {
    private let list = CacheList()
    private var nodes: [String: CacheNode] = [:]
    let capacity: Int
    private(set) var hits = 0
    private(set) var misses = 0
    var onEvict: ((String, Double) -> Void)?

    init?(capacity: Int) {
        guard capacity > 0 else { return nil }
        self.capacity = capacity
    }

    func value(for key: String, make: () -> Double) -> Double {
        if let node = nodes[key] {
            hits += 1
            list.unlink(node)
            list.pushFront(node)
            return node.value
        }
        misses += 1
        let value = make()
        insert(value, for: key)
        return value
    }

    private func insert(_ value: Double, for key: String) {
        if nodes.count == capacity, let last = list.tail {
            list.unlink(last)
            nodes[last.key] = nil
            onEvict?(last.key, last.value)
        }
        let node = CacheNode(key: key, value: value)
        nodes[key] = node
        list.pushFront(node)
    }

    var keys: [String] {
        var result: [String] = []
        var current = list.head
        while let node = current {
            result.append(node.key)
            current = node.next
        }
        return result
    }
}
