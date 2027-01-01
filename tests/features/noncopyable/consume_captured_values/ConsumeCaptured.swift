public final class UniqueBox {
    public var value: Int
    public init(_ value: Int) { self.value = value }
}

private func runNow(_ body: () -> Void) { body() }

public func consumeCapturedLet(_ items: [Int]) -> Int {
    let snapshot = items
    var count = 0
    runNow {
        let moved = consume snapshot
        count = moved.count
    }
    return count + snapshot.count
}

public func consumeCapturedVarReassignUnique() -> (Bool, Int) {
    var box = UniqueBox(10)
    var wasUnique = false
    runNow {
        var moved = consume box
        wasUnique = isKnownUniquelyReferenced(&moved)
        moved.value += 5
        box = moved
    }
    return (wasUnique, box.value)
}

public func consumeCapturedTrivialVar() -> Int {
    var n = 42
    var out = 0
    runNow {
        out = consume n
    }
    return out
}

public func runConsumeCapturedChecks() -> String {
    let a = consumeCapturedLet([1, 2, 3])
    let b = consumeCapturedVarReassignUnique()
    let c = consumeCapturedTrivialVar()
    return "\(a)|\(b.0),\(b.1)|\(c)"
}
