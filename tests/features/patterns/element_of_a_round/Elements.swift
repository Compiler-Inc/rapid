final class Tracked {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { print("  end of", id) }
}

indirect enum Boxed {
    case two(Tracked, Tracked)
    case none
}

struct Rounds<Element>: Sequence, IteratorProtocol {
    var left: Int
    let make: (Int) -> Element

    mutating func next() -> Element? {
        if left == 0 { return nil }
        left -= 1
        return make(left * 10)
    }
}

func pair(_ id: Int) -> (Tracked, Tracked) { (Tracked(id), Tracked(id + 1)) }
