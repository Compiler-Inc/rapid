protocol FromText: Equatable {
    init?(text: String)
}

extension Int: FromText {
    init?(text: String) { self.init(text) }
}

extension String: FromText {
    init?(text: String) { self = text }
}

struct Reader {
    let parts: [String]

    func read<each T: FromText>(of type: (repeat each T).Type = (repeat each T).self) -> (repeat each T) {
        var i = 0
        return (repeat takeOne(of: (each T).self, at: &i))
    }

    private func takeOne<T: FromText>(of type: T.Type, at index: inout Int) -> T {
        defer { index += 1 }
        return T(text: parts[index])!
    }
}

func checkReader() -> (Bool, Bool) {
    let r = Reader(parts: ["7", "ok"])
    return (r.read() == (7, "ok"), r.read() == (7))
}
