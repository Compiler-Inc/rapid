class Node {
    var value: Int
    let name: String
    var next: Node?
    init(value: Int, name: String) {
        self.value = value
        self.name = name
    }
    convenience init(value: Int) { self.init(value: value, name: "node") }
    deinit { value = 0 }
}
class Empty {}
class Counter {
    var count = 0
    var label = "c"
}
final class Loop {
    weak var owner: Node?
    unowned let parent: Node
    init(parent: Node) { self.parent = parent }
}
class Base {
    let x: Int
    init(x: Int) { self.x = x }
    init?(maybe: Int) {
        if maybe == 0 { return nil }
        x = maybe
    }
}
class Derived: Base {
    var extra: String
    init(extra: String) {
        self.extra = extra
        super.init(x: 1)
    }
    init?(failing: Int) {
        extra = "f"
        super.init(maybe: failing)
    }
}
class Inherits: Base {
    var more = 4
}
class Box<T> {
    var item: T
    init(_ item: T) { self.item = item }
}
class ImplicitSuper: Counter {
    var z: Int
    init(z: Int) { self.z = z }
}
