func collect(base: Int, below limit: Int) async -> [Int] {
    var found: [Int] = []
    for await value in Multiples(base: base) {
        if value % 2 == 0 { continue }
        if value >= limit { break }
        found.append(value)
    }
    found.append(-found.count)
    return found
}

func meeting(_ a: Int, _ b: Int) async -> Int? {
    outer: for await x in Multiples(base: a) {
        for await y in Multiples(base: b) {
            if x == y { return x }
            if y > x { continue outer }
            if x > 500 { break outer }
        }
    }
    return nil
}

func firstSquare(over limit: Int) async -> Int {
    for await n in Multiples(base: 1) where n * n > limit {
        return n
    }
    return -1
}
