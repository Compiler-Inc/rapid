func text(_ event: Event) -> String {
    switch event {
    case .tick:
        return "tick"
    case .key(let code):
        return "key \(code)"
    case .move(let x, let y):
        return "move \(x) \(y)"
    case .message(let body):
        return "message [\(body)]"
    case let .batch(items):
        return "batch \(items.count) \(items[items.count - 1])"
    case let .resize(width, animated, height):
        return "resize \(width) \(animated) \(height)"
    case .stop:
        return "stop"
    }
}

func doubled(_ event: Event) -> Event {
    switch event {
    case .key(let code): return .key(code / 2)
    case .move(let x, let y): return .move(x * 2, y * 2)
    case .message(let body): return .message(body + body)
    case .batch(let items): return .batch(items + items)
    default: return event
    }
}
