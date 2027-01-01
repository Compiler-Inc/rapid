struct WrappedAsync<Base: Sequence>: AsyncSequence where Base: Sendable, Base.Element: Sendable {
    typealias Element = Base.Element
    let base: Base

    struct Iterator: AsyncIteratorProtocol {
        var iter: Base.Iterator
        mutating func next() async -> Element? {
            iter.next()
        }
    }

    func makeAsyncIterator() -> Iterator {
        Iterator(iter: base.makeIterator())
    }
}

func run() async {
    var sum = 0
    for await x in WrappedAsync(base: [2, 4, 6]) {
        sum += x
    }
    print(sum)
}

await run()
