func merged(_ a: Load, _ b: Load) -> Load {
    switch (a, b) {
    case (.idle, let other), (let other, .idle):
        return other
    case (.failed(let first, _), .failed(let second, _)):
        return .failed(code: first * 1000 + second, retry: nil)
    case (.failed, _):
        return a
    case (_, .failed):
        return b
    case let (.done(.value(x)), .done(.value(y))):
        if let first = x, let second = y {
            return .done(.value(first + second))
        }
        return .done(.value(x ?? y))
    case let (.done(.list(x)), .done(.list(y))):
        return .done(.list(x + y))
    case (.done(.list), .done(.value)), (.done(.value), .done(.list)):
        return .idle
    }
}

func depth(_ value: Int??) -> String {
    switch value {
    case .none: return "outer nil"
    case .some(.none): return "inner nil"
    case .some(.some(let n)): return "\(n)"
    }
}
