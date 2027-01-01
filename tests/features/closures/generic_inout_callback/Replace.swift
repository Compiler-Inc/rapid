enum Stop: Error { case here }

func replace<Value>(_ current: inout Value, with next: Value, thenThrow: Bool) throws -> Value {
    let old = current
    current = next
    if thenThrow { throw Stop.here }
    return old
}

final class Counter {
    var released = 0
}

final class Token {
    let counter: Counter
    init(_ counter: Counter) { self.counter = counter }
    deinit { counter.released += 1 }
}

private func action(_ counter: Counter) -> (Int) -> Int {
    let token = Token(counter)
    return { $0 + token.counter.released }
}

func clear(_ counter: Counter) {
    var value: ((Int) -> Int)? = action(counter)
    for _ in 0..<3 {
        do { _ = try replace(&value, with: action(counter), thenThrow: true) } catch {}
    }
    do { _ = try replace(&value, with: nil, thenThrow: true) } catch {}
    print(value == nil)
}
