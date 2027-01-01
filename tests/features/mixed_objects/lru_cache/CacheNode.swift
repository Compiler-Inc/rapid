final class CacheNode {
    let key: String
    var value: Double
    var next: CacheNode?
    weak var previous: CacheNode?

    init(key: String, value: Double) {
        self.key = key
        self.value = value
    }
}

final class CacheList {
    private(set) var head: CacheNode?
    private(set) weak var tail: CacheNode?

    func pushFront(_ node: CacheNode) {
        node.next = head
        node.previous = nil
        head?.previous = node
        head = node
        if tail == nil { tail = node }
    }

    func unlink(_ node: CacheNode) {
        let next = node.next
        let previous = node.previous
        if let previous { previous.next = next } else { head = next }
        if let next { next.previous = previous } else { tail = previous }
        node.next = nil
        node.previous = nil
    }
}
