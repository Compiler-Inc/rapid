func pop(_ stack: inout [String]) -> String? {
    guard let top = stack.last else { return nil }
    defer { stack.removeLast() }
    return "\(top) of \(stack.count)"
}

func visit(_ door: Door, _ counter: inout Counter) -> String {
    var note = "ticket \(counter.next())"
    defer { note = "never returned" }
    note += door.enter { inner in
        " open=\(inner.isOpen) visits=\(inner.visits)"
    }
    return note
}
