protocol Record {
    associatedtype Payload
    var payload: Payload { get }
}

struct Entry: Record {
    let payload: Int
}

extension Collection where Iterator.Element: Record {
    func fold<A>(_ initial: A, _ combine: (A, Self.Iterator.Element.Payload) throws -> A) rethrows -> A {
        var value = initial
        for record in self { value = try combine(value, record.payload) }
        return value
    }

    func choose<B>(_ transform: @escaping (Iterator.Element.Payload) -> B?) -> [B] {
        var result: [B] = []
        for record in self {
            if let value = transform(record.payload) { result.append(value) }
        }
        return result
    }
}
