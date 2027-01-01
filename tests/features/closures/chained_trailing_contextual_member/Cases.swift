enum Token: Equatable {
    case tag(String)

    var text: String {
        switch self {
        case .tag(let value): return value
        }
    }
}

struct Entry {
    let token: Token
    let label: String
}

func runChainedTrailing() -> String {
    let items = ["first", "second"]
    let entries: [Entry] = items.enumerated().map {
        (.tag("k\($0)"), $1)
    }.map {
        Entry(token: $0, label: $1)
    }
    return entries.map { "\($0.token.text)=\($0.label)" }.joined(separator: ",")
}
