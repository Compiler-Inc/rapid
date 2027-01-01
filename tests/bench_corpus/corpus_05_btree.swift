import Darwin

// Top-down splits keep the page being descended into non-full.
final class Page<Key: Comparable, Value> {
    var keys: [Key] = []
    var values: [Value] = []
    var children: [Page<Key, Value>] = []

    func lowerBound(_ key: Key) -> Int {
        var low = 0
        var high = keys.count
        while low < high {
            let mid = low + (high - low) / 2
            if keys[mid] < key {
                low = mid + 1
            } else {
                high = mid
            }
        }
        return low
    }

    func splitChild(_ index: Int, degree: Int) {
        let left = children[index]
        let right = Page<Key, Value>()
        let median = degree - 1
        keys.insert(left.keys[median], at: index)
        values.insert(left.values[median], at: index)
        children.insert(right, at: index + 1)

        right.keys = Array(left.keys[degree...])
        right.values = Array(left.values[degree...])
        left.keys.removeLast(degree)
        left.values.removeLast(degree)
        if !left.children.isEmpty {
            right.children = Array(left.children[degree...])
            left.children.removeLast(degree)
        }
    }

    func entries(from lower: Key, to upper: Key, into result: inout [Value]) {
        var i = lowerBound(lower)
        while i < keys.count && keys[i] < upper {
            if !children.isEmpty { children[i].entries(from: lower, to: upper, into: &result) }
            result.append(values[i])
            i += 1
        }
        if !children.isEmpty { children[i].entries(from: lower, to: upper, into: &result) }
    }

    func validate(degree: Int, root: Bool) -> Int {
        precondition(keys.count == values.count && keys.count < 2 * degree)
        precondition(root || keys.count >= degree - 1)
        for i in 1..<keys.count { precondition(keys[i - 1] < keys[i]) }
        if children.isEmpty { return 1 }
        precondition(children.count == keys.count + 1)
        var height = 0
        for child in children {
            let depth = child.validate(degree: degree, root: false)
            precondition(height == 0 || depth == height)
            height = depth
        }
        return height + 1
    }
}

final class BTree<Key: Comparable, Value> {
    let degree: Int
    var root = Page<Key, Value>()

    init(degree: Int) {
        precondition(degree >= 2)
        self.degree = degree
    }

    func put(_ key: Key, value: Value) {
        let limit = 2 * degree - 1
        if root.keys.count == limit {
            let parent = Page<Key, Value>()
            parent.children.append(root)
            parent.splitChild(0, degree: degree)
            root = parent
        }
        var node = root
        while true {
            var slot = node.lowerBound(key)
            if slot < node.keys.count && node.keys[slot] == key {
                node.values[slot] = value
                return
            }
            if node.children.isEmpty {
                node.keys.insert(key, at: slot)
                node.values.insert(value, at: slot)
                return
            }
            if node.children[slot].keys.count == limit {
                node.splitChild(slot, degree: degree)
                if key == node.keys[slot] {
                    node.values[slot] = value
                    return
                }
                if node.keys[slot] < key { slot += 1 }
            }
            node = node.children[slot]
        }
    }

    func get(_ key: Key) -> Value? {
        var node = root
        while true {
            let i = node.lowerBound(key)
            if i < node.keys.count && node.keys[i] == key { return node.values[i] }
            if node.children.isEmpty { return nil }
            node = node.children[i]
        }
    }
}

@inline(never)
func queryPages(_ count: Int) -> UInt64 {
    var digest: UInt64 = 0
    for degree in [4, 12, 32] {
        let tree = BTree<Int, Int>(degree: degree)
        for i in 0..<count {
            let key = i * 4451 % count
            tree.put(key, value: key + 1)
        }
        for i in 0..<(count / 4) { tree.put(i * 4, value: i * 17) }
        let height = tree.root.validate(degree: degree, root: true)
        digest = digest &* 33 &+ UInt64(height)
        for i in 0..<count {
            let key = (i * 127) % (count + 257)
            let value = tree.get(key) ?? -1
            let expected = key % 4 == 0 ? key / 4 * 17 : key + 1
            precondition(value == (key < count ? expected : -1))
            digest = digest &* 65599 ^ UInt64(value + 1)
        }
        for i in 0..<256 {
            let start = i * 421 % (count - 47)
            var values: [Int] = []
            tree.root.entries(from: start, to: start + 47, into: &values)
            precondition(values.count == 47)
            for value in values { digest = digest &* 31 &+ UInt64(value) }
        }
    }
    return digest
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = queryPages(8192)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
