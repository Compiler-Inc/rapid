import Darwin

// A path-compressed byte trie. Splitting an edge preserves the complete
// suffix subtree and its prefix frequency, including duplicate insertions.
final class TrieNode {
    var label: [UInt8]
    var children: [UInt8: TrieNode] = [:]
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
            let leaf = TrieNode(Array(key))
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
            let fork = TrieNode(Array(child.label.prefix(length)))
            child.label.removeFirst(length)
            fork.children[child.label[0]] = child
            fork.frequency = child.frequency
            children[first] = fork
            fork.insert(remainder)
        }
    }

    func matches(_ prefix: ArraySlice<UInt8>, exact: Bool) -> Int {
        var node = self
        var remaining = prefix
        while let byte = remaining.first {
            guard let child = node.children[byte] else { return 0 }
            let matched = child.sharedLength(remaining)
            if matched == remaining.count && !exact { return child.frequency }
            if matched < child.label.count { return 0 }
            remaining = remaining.dropFirst(matched)
            node = child
        }
        return exact ? node.terminal : node.frequency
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

func paths(_ count: Int) -> [[UInt8]] {
    let groups = ["events", "event", "entries", "errors", "images", "imports"]
    var keys: [[UInt8]] = []
    for n in 0..<count {
        let group = groups[n % groups.count]
        let path = "/\(group)/\(n % 41)/item-\(n / 7)"
        keys.append(Array(path.utf8))
        if n % 9 == 0 { keys.append(Array("/\(group)/".utf8)) }
    }
    return keys
}

@inline(never)
func search(_ keys: [[UInt8]]) -> UInt64 {
    let root = TrieNode([])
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
            let removed = root.remove(key[...])
            precondition(removed)
            deleted += 1
        }
    }
    let count = root.validate()
    precondition(count == keys.count - deleted)
    for key in keys {
        let remaining = root.matches(key[...], exact: true)
        digest = digest &* 257 &+ UInt64(remaining)
    }
    return digest ^ UInt64(count)
}

let endpoints = paths(7000)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = search(endpoints)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
