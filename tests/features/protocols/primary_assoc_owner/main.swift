struct Chunk: Sendable {
    var value: Int
}

struct Basket: Sequence, Sendable {
    typealias Element = Chunk
    private let items: [Chunk]
    private let source: @Sendable () -> [Chunk]

    init(items: [Chunk]) {
        self.items = items
        self.source = { items }
    }

    init(_ seq: some Sequence<Element> & Sendable) {
        let collected = Array(seq)
        self.items = collected
        self.source = { collected }
    }

    func makeIterator() -> IndexingIterator<[Chunk]> {
        source().makeIterator()
    }
}

let b = Basket([Chunk(value: 3), Chunk(value: 7)])
print(b.map(\.value))
