func tokens(_ source: String) throws -> [Token] {
    var tokenizer = Tokenizer(source)
    var out: [Token] = []
    while let token = try tokenizer.next() {
        out.append(token)
    }
    return out
}

func show(_ token: Token) -> String {
    switch token {
    case .number(let value): return "n\(value)"
    case .name(let name) where name.count > 8: return "long(\(name))"
    case .name(let name): return name
    case .symbol(let symbol): return "'\(symbol)'"
    case .text(let text): return "text(\(text.count))"
    }
}

func listing(_ source: String) -> String {
    do {
        return try tokens(source).map(show).joined(separator: " ")
    } catch TokenError.unexpected(let character, let offset) {
        return "unexpected \(character) at \(offset)"
    } catch TokenError.unterminated(let offset) {
        return "unterminated text at \(offset)"
    } catch {
        return "unknown failure"
    }
}
