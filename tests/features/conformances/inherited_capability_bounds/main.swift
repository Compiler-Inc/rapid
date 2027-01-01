protocol Envelope {
    associatedtype Element
    var payload: Element? { get }
}

protocol Readable: Envelope {}
protocol Nullable: Readable, ExpressibleByNilLiteral {}

extension Optional: Nullable {
    typealias Element = Wrapped
    var payload: Wrapped? { self }
}

struct Slot<Storage: ~Copyable, Key: Equatable> {
    let key: Key
}

extension Slot: Readable where Key: Equatable {
    typealias Element = Key
    var payload: Key? { key }
}

func read<T: Envelope>(_ item: T) -> T.Element? { item.payload }

print(read(17 as Int?) ?? 0, read(nil as Int?) ?? 0)
print(read(Slot<Int, Int>(key: 4)) ?? 0)
