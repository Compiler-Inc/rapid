class Tracked {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { print("  end of", id) }
}

final class Special: Tracked {}

indirect enum Shape {
    case one(Tracked)
    case two(Tracked, Tracked)
    case counted(Int, Tracked)
    case empty
}

indirect enum Holder<Value> {
    case value(Value)
    case both(Value, Value)
}

func one(_ id: Int) -> Shape { .one(Tracked(id)) }
func two(_ id: Int) -> Shape { .two(Tracked(id), Tracked(id + 1)) }

struct Shapes: Sequence, IteratorProtocol {
    var left: Int
    mutating func next() -> Shape? {
        if left == 0 { return nil }
        left -= 1
        return left == 1 ? one(left) : two(left)
    }
}
