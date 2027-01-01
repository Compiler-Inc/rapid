enum OuterSpace {
    struct SeqBox<Base: Sequence> {
        var base: Base
        init(_ base: Base) { self.base = base }
    }
    typealias InnerAlias = SeqBox
    enum Deep {
        struct Cell<Value> {
            var value: Value
            init(_ value: Value) { self.value = value }
        }
    }
}

extension OuterSpace.SeqBox: Sequence {
    struct Iterator: IteratorProtocol {
        var iterator: Base.Iterator
        mutating func next() -> Base.Element? { iterator.next() }
    }
    func makeIterator() -> Iterator { Iterator(iterator: base.makeIterator()) }
}

struct ExtSpace {
    struct Entry<Item> {
        var item: Item
        init(_ item: Item) { self.item = item }
    }
}

extension ExtSpace {
    typealias EntryAlias = Entry
}

typealias TopSeqAlias = OuterSpace.SeqBox
typealias TopChainedAlias = OuterSpace.InnerAlias
typealias TopDeepAlias = OuterSpace.Deep.Cell
typealias TopExtAlias = ExtSpace.EntryAlias

func useAliases() {
    let wrapped: TopSeqAlias<[Int]> = TopSeqAlias([1, 2, 3])
    let mapped = wrapped.map { $0 + 10 }
    let chained = [[4, 5], [6]].map(TopChainedAlias.init).flatMap { $0.base }
    let cells = [7, 8].map(TopDeepAlias.init).map { $0.value }
    let entry: TopExtAlias<String> = TopExtAlias("yes")
    print(mapped, chained, cells, entry.item)
}
