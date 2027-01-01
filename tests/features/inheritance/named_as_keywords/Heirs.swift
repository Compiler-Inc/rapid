final class Counter: `class`, `protocol` {
    override func doubled() -> Int { super.doubled() + 1 }
    func answer() -> Int { doubled() + count }
}

class Box<Item>: `class` {
    let item: Item
    init(_ item: Item) { self.item = item }
}

final class Square: Shapes.`class` {
    override func sides() -> Int { 4 }
}

enum Level: `struct` {
    case low = 4, high
}

// This one has no superclass, only the bound to classes.
protocol Shared: AnyObject {
    var total: Int { get set }
}

final class Total: Shared {
    var total = 1
}
