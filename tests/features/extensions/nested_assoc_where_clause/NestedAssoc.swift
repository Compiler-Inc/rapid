protocol BaseSeq: AsyncSequence {
    associatedtype AsyncIterator: BaseIter where AsyncIterator.Element == Element
}

protocol BaseIter: AsyncIteratorProtocol {
    associatedtype Buffer: Collection where Buffer.Element == Element
}

struct Wrapper<Base: BaseSeq>: BaseSeq {
    typealias Element = Base.Element
    struct AsyncIterator: BaseIter {
        typealias Buffer = ArraySlice<Element>
        mutating func next() async throws -> Element? { nil }
        mutating func nextBuffer(suggested: Int) async throws -> ArraySlice<Element>? { nil }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator() }
}

private extension Wrapper.AsyncIterator where Element == UInt8 {
    mutating func label() -> Int { 7 }
}

struct ByteSeq: BaseSeq {
    typealias Element = UInt8
    struct AsyncIterator: BaseIter {
        typealias Buffer = ArraySlice<UInt8>
        mutating func next() async throws -> UInt8? { nil }
        mutating func nextBuffer(suggested: Int) async throws -> ArraySlice<UInt8>? { nil }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator() }
}

func runNestedAssocWhereClause() -> Int {
    var iter = Wrapper<ByteSeq>.AsyncIterator()
    return iter.label()
}
