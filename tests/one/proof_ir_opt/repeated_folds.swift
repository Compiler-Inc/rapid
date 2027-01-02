@inline(never)
func sum(_ values: [Int], _ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let squares = values.lazy.map { $0 * $0 }
        total = total &+ squares.reduce(2, &+)
    }
    return total
}

precondition(sum([-3, 4, 0], 7) == 189)
precondition(sum([], 6) == 12)
precondition(sum([Int.max], 0) == 0)

@inline(never)
func seeded(_ values: [Int], _ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let doubled = values.lazy.map { $0 &* 2 }
        total = doubled.reduce(total, &+)
    }
    return total
}
precondition(seeded([2, 3], 4) == 40)

var visits = 0
@inline(never)
func counted(_ values: [Int], _ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let steps = values.lazy.map { x -> Int in
            visits += 1
            return x + visits
        }
        total = total &+ steps.reduce(0, &+)
    }
    return total
}
precondition(counted([1, 2], 3) == 30 && visits == 6)

@inline(never)
func combined(_ values: [Int], _ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let terms = values.lazy.map { $0 &+ 1 }
        total = total &+ terms.reduce(1) { a, b in
            visits += 1
            return a &* b
        }
    }
    return total
}
visits = 0
precondition(combined([1, 2], 5) == 30 && visits == 10)

@inline(never)
func changing(_ rounds: Int) -> Int {
    var values = [1]
    var result = 0
    for i in 0..<rounds {
        let view = values.lazy.map { $0 &+ 1 }
        result = result &+ view.reduce(0, &+)
        values.append(i)
    }
    return result
}
precondition(changing(4) == 18)
print("ok")
