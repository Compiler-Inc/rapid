struct SyncSeq<Base: Sequence>: AsyncSequence {
    typealias Element = Base.Element
    struct Iterator: AsyncIteratorProtocol { mutating func next() async -> Base.Element? { nil } }
    func makeAsyncIterator() -> Iterator { Iterator() }
}
extension Sequence { var asAsync: SyncSeq<Self> { SyncSeq() } }
struct Concat<A: AsyncSequence, B: AsyncSequence>: AsyncSequence where A.Element == B.Element {
    typealias Element = A.Element
    struct Iterator: AsyncIteratorProtocol { mutating func next() async -> A.Element? { nil } }
    func makeAsyncIterator() -> Iterator { Iterator() }
}
func concat<A: AsyncSequence, B: AsyncSequence>(_ a: A, _ b: B) -> Concat<A, B> where A.Element == B.Element { Concat() }
struct Merge<A: AsyncSequence, B: AsyncSequence>: AsyncSequence where A.Element == B.Element {
    typealias Element = A.Element
    struct Iterator: AsyncIteratorProtocol { mutating func next() async -> A.Element? { nil } }
    func makeAsyncIterator() -> Iterator { Iterator() }
}
func combine<A: AsyncSequence, B: AsyncSequence>(_ a: A, _ b: B) -> Merge<A, B> where A.Element == B.Element { Merge() }
struct MapSeq<Base: AsyncSequence, T>: AsyncSequence {
    typealias Element = T
    struct Iterator: AsyncIteratorProtocol { mutating func next() async -> T? { nil } }
    func makeAsyncIterator() -> Iterator { Iterator() }
}
extension AsyncSequence { func mapped<T>(_ f: (Element) -> T) -> MapSeq<Self, T> { MapSeq() } }
struct Runner<Base: AsyncSequence, Sig: AsyncSequence> {
    enum Event { case value(Base.Element), done, tick }
    let base: Base
    let sig: Sig
    func build() {
        _ = combine(
            concat(base.mapped { Event.value($0) }, [.done].asAsync),
            sig.mapped { _ in Event.tick }
        ).makeAsyncIterator()
    }
}
print("ok")
