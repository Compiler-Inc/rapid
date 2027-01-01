enum Selection<A, B, C, D, E, F, G, H, Key, Value>: ExpressibleByDictionaryLiteral {
    case empty
    case pair(Key, Value)

    init(dictionaryLiteral elements: (Key, Value)...) {
        if let first = elements.first {
            self = .pair(first.0, first.1)
        } else {
            self = .empty
        }
    }
}

typealias Choice = Selection<Int, Int, Int, Int, Int, Int, Int, Int, String, Bool>

func describe(_ choice: Choice) -> String {
    switch choice {
    case .empty:
        return "empty"
    case .pair(let label, let enabled):
        return enabled ? label.uppercased() : label
    }
}
