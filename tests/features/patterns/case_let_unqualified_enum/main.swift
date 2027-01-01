enum MatchErr: Equatable {
    case badInput(String)
    case badRule(String)

    static func == (lhs: MatchErr, rhs: MatchErr) -> Bool {
        switch lhs {
        case let badInput(a):
            if case let badInput(b) = rhs { return a == b }
            return false
        case let .badRule(a):
            if case let badRule(b) = rhs { return a == b }
            return false
        }
    }
}

print(MatchErr.badInput("x") == MatchErr.badInput("x"))
print(MatchErr.badRule("a") == MatchErr.badRule("b"))
