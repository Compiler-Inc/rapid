enum LexTok {
    case open
    case close
    case colon
    case comma
    case text(String)
    case number(Int64)
    case flag(Bool)
    case empty
}

@inline(never)
func consumeTokens(_ items: [LexTok]) -> Int64 {
    var acc: Int64 = 0
    for i in 0..<items.count {
        let copy = items[i]
        switch copy {
        case .open: acc &+= 1
        case .close: acc &+= 2
        case .colon: acc &+= 3
        case .comma: acc &+= 5
        case .text(let s):
            acc &+= Int64(s.utf8.count) &* 7
        case .number(let n):
            acc &+= n
        case .flag(let b):
            acc &+= b ? 11 : 13
        case .empty:
            acc &+= 17
        }
    }
    return acc
}

@inline(never)
func runLexCheck() -> Int64 {
    var tokens: [LexTok] = [.open, .text("alpha_long_heap_string_0123456789"), .colon, .number(42), .comma]
    tokens.append(.text("beta_long_heap_string_9876543210"))
    tokens.append(.flag(true))
    tokens.append(.flag(false))
    tokens.append(.empty)
    tokens.append(.close)
    return consumeTokens(tokens)
}
