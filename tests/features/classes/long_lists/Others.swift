/// Classes that look like lists and are none, and lists that somebody else holds on to.

final class Step {
    let before: Mark
    var next: Step?
    let after: Mark
    let id: Int
    init(_ id: Int, _ next: Step?) {
        self.id = id
        self.next = next
        before = Mark("before \(id)")
        after = Mark("after \(id)")
    }
    deinit { trail.append("step \(id)") }
}

final class Tree {
    var left: Tree?
    var right: Tree?
    let id: Int
    init(_ id: Int, _ left: Tree? = nil, _ right: Tree? = nil) { self.id = id; self.left = left; self.right = right }
    deinit { trail.append("tree \(id)") }
}

class Other<A, B> {
    var next: Other<B, A>?
    let id: Int
    init(_ id: Int, _ next: Other<B, A>?) { self.id = id; self.next = next }
    deinit { trail.append("other \(id) \(A.self)") }
}

class Root {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { trail.append("root \(id)") }
}

final class Leaf: Root {
    var parent: Root?
    init(_ id: Int, _ parent: Root?) { self.parent = parent; super.init(id) }
    deinit { trail.append("leaf \(id)") }
}

final class Twice {
    var next: Twice??
    let id: Int
    init(_ id: Int, _ next: Twice??) { self.id = id; self.next = next }
    deinit { trail.append("twice \(id)") }
}

final class Fails {
    var next: Fails?
    let id: Int
    init?(_ id: Int, _ next: Fails?) {
        self.id = id
        self.next = next
        if id < 0 { return nil }
    }
    deinit { trail.append("fails \(id)") }
}

struct Refused: Error {}

class Checked {
    let id: Int
    init(_ id: Int) throws {
        self.id = id
        if id < 0 { throw Refused() }
    }
    deinit { trail.append("checked \(id)") }
}

/// Its fields are set before the init of the superclass throws, so somebody other than its deinit destroys them.
final class Shelf: Checked {
    let first: Mark
    var next: Shelf?
    let last: Mark
    init(shelf: Int, _ next: Shelf?) throws {
        first = Mark("first \(shelf)")
        last = Mark("last \(shelf)")
        self.next = next
        try super.init(shelf)
    }
    deinit { trail.append("shelf \(id)") }
}

class Row<Value>: Checked {
    var value: Value
    var next: Row<Value>?
    let last: Mark
    init(row: Int, _ value: Value, _ next: Row<Value>?) throws {
        self.value = value
        self.next = next
        last = Mark("last \(row)")
        try super.init(row)
    }
}

/// Nothing stands behind the end of its deinit.
final class Stuck {
    var next: Stuck?
    deinit { fatalError("nobody makes one") }
}

func report(_ what: String) {
    print(what, trail.joined(separator: ", "))
    trail = []
}
