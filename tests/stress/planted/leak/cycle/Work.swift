/// The fault: an object that holds itself.
final class Node: @unchecked Sendable {
    var me: Node?
}

func work(disturbed: Bool) async -> String {
    for _ in 0..<(disturbed ? 20 : 0) {
        let node = Node()
        node.me = node
        await Task.yield()
    }
    return "done"
}
