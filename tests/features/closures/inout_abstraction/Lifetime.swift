final class Counter {
    var released = 0
}

private final class Token {
    let counter: Counter
    init(_ counter: Counter) { self.counter = counter }
    deinit { counter.released += 1 }
}

private func clear(_ action: inout (() -> Int)?) throws {
    action = nil
    throw Stop.here
}

func removed(_ counter: Counter) -> Bool {
    let token = Token(counter)
    let action: (() -> Int)? = { token.counter.released }
    return changed(action, clear) == nil
}
