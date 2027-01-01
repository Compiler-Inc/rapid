// Collections whose subscripts and modifying methods come from extensions of protocols of the library. For some of them the
// library has no `modify`: the file that needs one makes it from the `get` and `set` in the interface.
struct List: RangeReplaceableCollection, RandomAccessCollection, MutableCollection {
    private var items: [Int] = []
    init() {}
    var startIndex: Int { items.startIndex }
    var endIndex: Int { items.endIndex }
    subscript(position: Int) -> Int {
        get { items[position] }
        set { items[position] = newValue }
    }
    mutating func replaceSubrange<C: Collection>(_ range: Range<Int>, with new: C) where C.Element == Int {
        items.replaceSubrange(range, with: new)
    }
}

func change<T: MutableCollection>(_ list: inout T, at i: T.Index, _ body: (inout T.Element) -> Void) { body(&list[i]) }

func changeRange<T: MutableCollection>(_ list: inout T, _ range: Range<T.Index>, _ body: (inout T.SubSequence) -> Void) {
    body(&list[range])
}

struct Stop: Error {}

// What the body did before it failed is written back.
func failing<T: MutableCollection>(_ list: inout T, _ range: Range<T.Index>, _ body: (inout T.SubSequence) throws -> Void) rethrows {
    try body(&list[range])
}

final class Counted {
    let n: Int
    init(_ n: Int) { self.n = n }
    deinit { print("end", n) }
}

struct Objects: MutableCollection, RandomAccessCollection {
    var items = [Counted(1), Counted(2), Counted(3)]
    var startIndex: Int { 0 }
    var endIndex: Int { items.count }
    subscript(i: Int) -> Counted {
        get { items[i] }
        set { items[i] = newValue }
    }
}

func numbers() -> [Int] {
    var objects = Objects()
    changeRange(&objects, 0..<2) { $0[1] = Counted(9); $0.swapAt(0, 1) }
    return objects.map(\.n)
}
