func transform(_ values: [Int], _ change: (Int) -> Int) -> [Int] {
    var result: [Int] = []
    for value in values {
        result.append(change(value))
    }
    return result
}

func changes(for tally: Tally) -> [(Int) -> Int] {
    return [triple, Offset(amount: -8).apply, Offset.negate, tally.add]
}

func addTwice(_ tally: Tally, _ value: Int) -> Int {
    let method = Tally.add
    let bound = method(tally)
    return bound(value) + bound(value)
}

func buildAll(_ make: (Int) -> Offset, _ amounts: [Int]) -> Int {
    var sum = 0
    for amount in amounts {
        sum += make(amount).apply(100)
    }
    return sum
}
