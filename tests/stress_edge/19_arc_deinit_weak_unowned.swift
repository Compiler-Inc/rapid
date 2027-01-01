var trace: [String] = []

class Node {
    let name: String
    weak var weakRef: Node?
    unowned(unsafe) var unownedTag: Tag?
    init(_ name: String) {
        self.name = name
        trace.append("init:\(name)")
    }
    deinit {
        trace.append("deinit:\(name)")
    }
}

class Tag {
    let val: Int
    init(_ v: Int) { self.val = v }
    deinit { trace.append("deinit:tag\(val)") }
}

func run() {
    weak var w1: Node?
    do {
        let a = Node("a")
        w1 = a
        let b = Node("b")
        a.weakRef = b
        trace.append("w1_alive:\(w1 != nil)")
        trace.append("b_alive:\(a.weakRef != nil)")
        let t = Tag(7)
        a.unownedTag = t
        trace.append("tag:\(a.unownedTag!.val)")
        a.unownedTag = nil
    }
    // Independent locals at scope exit have unspecified deinit order; verify the exact set.
    let deinitEvents = trace.filter { $0.hasPrefix("deinit:") }.sorted()
    trace.removeAll { $0.hasPrefix("deinit:") }
    trace.append("deinit_set:\(deinitEvents.joined(separator: "+"))")
    trace.append("w1_after:\(w1 == nil)")

    var arr: [Node] = [Node("x"), Node("y")]
    weak var wx = arr[0]
    arr.remove(at: 0)
    trace.append("wx_nil:\(wx == nil)")
    var dict: [Int: Node] = [1: Node("d1")]
    weak var wd = dict[1]
    dict.removeValue(forKey: 1)
    trace.append("wd_nil:\(wd == nil)")
}

run()
print(trace.joined(separator: ","))
