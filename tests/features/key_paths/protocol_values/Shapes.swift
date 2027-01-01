protocol Named {
    var id: Int { get }
    var name: String { get set }
}

extension Named {
    var badge: String { "\(id):\(name)" }
}

struct Tag: Named {
    var id = 1
    var name = "tag"
}

final class Node: Named {
    let id = 7
    var name = "node"
}

protocol Counting: AnyObject {
    var count: Int { get set }
    subscript(step: Int) -> Int { get set }
}

extension Counting {
    var doubled: Int {
        get { count * 2 }
        set { count = newValue / 2 }
    }
}

final class Counter: Counting {
    var count = 1
    subscript(step: Int) -> Int {
        get { count + step }
        set { count = newValue - step }
    }
}
