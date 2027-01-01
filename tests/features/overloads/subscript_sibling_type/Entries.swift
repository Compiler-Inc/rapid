struct Entry {
    var key: String
    var value: String
}

protocol Parseable: Equatable {
    init?(raw: String)
}

extension Int: Parseable {
    init?(raw: String) {
        self.init(raw)
    }
}

enum Kind: String, Parseable {
    case alpha
    init?(raw: String) {
        self.init(rawValue: raw)
    }
}

extension Array where Element == Entry {
    subscript(_ key: String) -> String? {
        first { $0.key == key }?.value
    }

    subscript<T: Parseable>(_ key: String, as type: T.Type = T.self) -> T? {
        guard let text = first(where: { $0.key == key })?.value else { return nil }
        return T(raw: text)
    }
}

func same<T: Equatable>(_ a: @autoclosure () throws -> T, _ b: @autoclosure () throws -> T) rethrows -> Bool {
    try a() == b()
}

func checkEntries() -> (Bool, Bool, Bool) {
    let entries = [Entry(key: "n", value: "42"), Entry(key: "k", value: "alpha")]
    return (
        same(entries["n"], 42),
        same(entries["k"], "alpha"),
        same(entries["k"], Kind.alpha)
    )
}
