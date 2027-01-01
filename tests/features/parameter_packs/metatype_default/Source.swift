protocol Convertible {
    init(text: String)
}

extension Int: Convertible {
    init(text: String) { self = Int(text) ?? 0 }
}

extension String: Convertible {
    init(text: String) { self = text }
}

struct Parser {
    func parse<each P: Convertible>(
        of type: (repeat each P).Type = (repeat each P).self,
        items: [String]
    ) -> (repeat each P) {
        var idx = 0
        func one<T: Convertible>(_ t: T.Type) -> T {
            defer { idx += 1 }
            return T(text: items[idx])
        }
        return (repeat one((each P).self))
    }
}

func forward<each P: Convertible>(
    _ p: Parser,
    _ items: [String],
    _ fn: @escaping (Int, repeat each P) -> String
) -> String {
    let values = p.parse(of: (repeat each P).self, items: items)
    return fn(items.count, repeat each values)
}

func wrapForward<each P: Convertible>(
    _ p: Parser,
    _ items: [String],
    _ fn: @escaping (Int, repeat each P) -> String
) -> String {
    return forward(p, items, fn)
}

func runPackMetatype() -> [String] {
    let p = Parser()
    let b: (Int, String) = p.parse(of: (Int, String).self, items: ["7", "hi"])
    return ["\(b.0):\(b.1)"]
}
