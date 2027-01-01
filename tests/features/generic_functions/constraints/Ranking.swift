protocol Scored {
    var score: Int { get }
    func bonus(_ rounds: Int) -> Int
}

func largest<T: Comparable>(_ values: [T], startingAt first: T) -> T {
    var best = first
    for value in values where value > best {
        best = value
    }
    return best
}

func position<T: Equatable>(of target: T, in values: [T]) -> Int {
    for index in values.indices where values[index] == target {
        return index
    }
    return -1
}

func totalScore<S: Scored>(_ entries: [S], rounds: Int) -> Int {
    var total = 0
    for entry in entries {
        total += entry.score + entry.bonus(rounds)
    }
    return total
}
