// Regression test: recursive prefix lookup inlined into a >32 KiB function
// triggers signed 14-bit tbz/tbnz branch-range relaxation in em_branch.c.
final class Node {
    var label: [UInt8]
    var children: [UInt8: Node] = [:]
    var terminal = 0
    var frequency = 0

    init(_ label: [UInt8]) {
        self.label = label
    }

    func sharedLength(_ key: ArraySlice<UInt8>) -> Int {
        let limit = min(key.count, label.count)
        var i = 0
        while i < limit && key[key.startIndex + i] == label[i] { i += 1 }
        return i
    }

    func insert(_ key: ArraySlice<UInt8>) {
        frequency += 1
        guard let first = key.first else {
            terminal += 1
            return
        }
        guard let child = children[first] else {
            let leaf = Node(Array(key))
            leaf.terminal = 1
            leaf.frequency = 1
            children[first] = leaf
            return
        }
        let length = child.sharedLength(key)
        let remainder = key.dropFirst(length)
        if length == child.label.count {
            child.insert(remainder)
        } else {
            let fork = Node(Array(child.label.prefix(length)))
            child.label.removeFirst(length)
            fork.children[child.label[0]] = child
            fork.frequency = child.frequency
            children[first] = fork
            fork.insert(remainder)
        }
    }

    func matches(_ prefix: ArraySlice<UInt8>, exact: Bool) -> Int {
        guard let byte = prefix.first else {
            return exact ? terminal : frequency
        }
        guard let child = children[byte] else { return 0 }
        let matched = child.sharedLength(prefix)
        if matched == prefix.count && !exact { return child.frequency }
        if matched < child.label.count { return 0 }
        return child.matches(prefix.dropFirst(matched), exact: exact)
    }

    func remove(_ key: ArraySlice<UInt8>) -> Bool {
        guard let first = key.first else {
            if terminal == 0 { return false }
            terminal -= 1
            frequency -= 1
            return true
        }
        guard let child = children[first] else { return false }
        let count = child.label.count
        guard child.sharedLength(key) == count, child.remove(key.dropFirst(count)) else {
            return false
        }
        frequency -= 1
        if child.frequency == 0 {
            children.removeValue(forKey: first)
        } else if child.terminal == 0 && child.children.count == 1 {
            let only = child.children.values.first!
            only.label = child.label + only.label
            children[first] = only
        }
        return true
    }

    func validate() -> Int {
        var words = terminal
        for (first, child) in children {
            precondition(first == child.label[0])
            precondition(child.terminal > 0 || child.children.count >= 2)
            words += child.validate()
        }
        precondition(words == frequency)
        return words
    }
}

@inline(never)
func run(_ keys: [[UInt8]]) -> UInt64 {
    let root = Node([])
    for key in keys { root.insert(key[...]) }
    precondition(root.validate() == keys.count)
    var digest: UInt64 = 29
    var deleted = 0
    for i in keys.indices {
        let key = keys[i]
        let prefix = key.prefix(1 + i % key.count)
        let size = root.matches(prefix, exact: false)
        let hits = root.matches(key[...], exact: true)
        precondition(size >= hits && hits > 0)
        digest = (digest &* 65537 &+ UInt64(size)) ^ UInt64(hits)
        if i % 3 == 0 {
            precondition(root.remove(key[...]))
            deleted += 1
        }
    }
    let count = root.validate()
    precondition(count == keys.count - deleted)
    for key in keys {
        digest = digest &* 257 &+ UInt64(root.matches(key[...], exact: true))
    }
    return digest ^ UInt64(count)
}

var keys: [[UInt8]] = []
let groups = ["events", "event", "entries", "errors"]
for n in 0..<40 {
    keys.append(Array("/\(groups[n % groups.count])/\(n % 7)/item-\(n / 3)".utf8))
}
print(run(keys))
