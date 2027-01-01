protocol Marker {
    var id: Int { get }
}

struct Token: Marker {
    let id: Int
}

func drain(
    _ items: [(any Marker, (any Sendable, @Sendable (any Sendable) -> (any Marker, any Sendable) -> Int))]
) -> Int {
    var it = items.makeIterator()
    var sum = 0
    while let (marker, (payload, apply)) = it.next() {
        sum += apply(payload)(marker, payload)
    }
    return sum
}

func run() {
    let items: [(any Marker, (any Sendable, @Sendable (any Sendable) -> (any Marker, any Sendable) -> Int))] = [
        (Token(id: 3), (4, { _ in { m, p in m.id + ((p as? Int) ?? 0) } })),
        (Token(id: 5), (6, { _ in { m, p in m.id + ((p as? Int) ?? 0) } })),
    ]
    print(drain(items))
    print(drain([]))
}
