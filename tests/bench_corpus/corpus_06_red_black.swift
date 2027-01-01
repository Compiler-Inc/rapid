import Darwin

// Left-leaning red links encode 3-nodes. Subtree counts support order statistics.
final class Branch<Key: Comparable, Value> {
    let key: Key
    var value: Value
    var red = true
    var size = 1
    var left: Branch<Key, Value>?
    var right: Branch<Key, Value>?

    init(_ key: Key, _ value: Value) {
        self.key = key
        self.value = value
    }

    func refresh() {
        size = 1 + (left?.size ?? 0) + (right?.size ?? 0)
    }

    func rotateLeft() -> Branch<Key, Value> {
        let top = right!
        right = top.left
        top.left = self
        top.red = red
        red = true
        refresh()
        top.refresh()
        return top
    }

    func rotateRight() -> Branch<Key, Value> {
        let top = left!
        left = top.right
        top.right = self
        top.red = red
        red = true
        refresh()
        top.refresh()
        return top
    }

    func blackHeight() -> Int {
        precondition(right?.red != true)
        precondition(!red || left?.red != true)
        let l = left?.blackHeight() ?? 0
        let r = right?.blackHeight() ?? 0
        precondition(l == r)
        return l + (red ? 0 : 1)
    }
}

struct RankedMap<Key: Comparable, Value> {
    typealias Node = Branch<Key, Value>
    var root: Node?

    private func insert(_ subtree: Node?, _ key: Key, _ value: Value) -> Node {
        guard var node = subtree else { return Node(key, value) }
        if key < node.key {
            node.left = insert(node.left, key, value)
        } else if node.key < key {
            node.right = insert(node.right, key, value)
        } else {
            node.value = value
        }

        if node.right?.red == true && node.left?.red != true {
            node = node.rotateLeft()
        }
        if node.left?.red == true && node.left?.left?.red == true {
            node = node.rotateRight()
        }
        if node.left?.red == true && node.right?.red == true {
            node.red.toggle()
            node.left!.red.toggle()
            node.right!.red.toggle()
        }
        node.refresh()
        return node
    }

    mutating func update(_ key: Key, _ value: Value) {
        root = insert(root, key, value)
        root?.red = false
    }

    func rank(of key: Key) -> Int {
        var total = 0
        var cursor = root
        while let node = cursor {
            if key <= node.key {
                cursor = node.left
            } else {
                total += 1 + (node.left?.size ?? 0)
                cursor = node.right
            }
        }
        return total
    }

    func select(_ rank: Int) -> Node? {
        var cursor = root
        var offset = rank
        while let node = cursor {
            let leftCount = node.left?.size ?? 0
            if offset == leftCount { return node }
            if offset < leftCount {
                cursor = node.left
            } else {
                offset -= leftCount + 1
                cursor = node.right
            }
        }
        return nil
    }
}

@inline(never)
func leaderboard(_ entries: Int) -> UInt64 {
    var scores = RankedMap<Int, Int>()
    var seed: UInt32 = 91
    var result: UInt64 = 1
    for tick in 0..<entries {
        seed = seed &* 1664525 &+ 1013904223
        let score = Int(seed >> 17)
        scores.update(score, tick)
        if tick % 7 == 0 {
            let place = scores.rank(of: score)
            let found = scores.select(place)!
            precondition(found.key == score && found.value == tick)
            result = result &* 131 ^ UInt64(place)
        }
    }

    let root = scores.root!
    let depth = root.blackHeight()
    var last = -1
    for i in 0..<root.size {
        let item = scores.select(i)!
        precondition(item.key > last)
        last = item.key
        result = (result &* 65599) ^ UInt64(item.key * 31 + item.value)
    }
    precondition(scores.select(root.size) == nil)
    return result ^ UInt64(depth)
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = leaderboard(16000)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
