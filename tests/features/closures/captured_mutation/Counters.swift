func makeCounter(from start: Int, step: Int) -> () -> Int {
    var current = start
    return {
        current += step
        return current
    }
}

func makePair() -> (add: (Double) -> Void, read: () -> String) {
    var total = 0.5
    var calls: Int8 = 0
    var names = ["start"]
    let add: (Double) -> Void = { amount in
        total += amount
        calls += 1
        names.append("n\(calls)")
    }
    let read: () -> String = {
        "\(total) \(calls) \(names)"
    }
    return (add, read)
}
