// Reading an immutable static array can run code on the first access.
// A loop which never executes must leave that initialization pending.
var visits = 0
var initializedAt = -1
var starts = 0

@inline(never)
func makeValues() -> [Int] {
    initializedAt = visits
    starts += 1
    return [-1, 0, 2, 3]
}

enum Source {
    static let fixed = makeValues()
    static var changing = [1]
}

@inline(never)
func total(_ rounds: Int) -> Int {
    var result = 0
    for _ in 0..<rounds {
        visits += 1
        let count = Source.fixed.count { $0 > 0 }
        result += count
    }
    return result
}

@inline(never)
func grow(_ rounds: Int) -> Int {
    var result = 0
    for _ in 0..<rounds {
        let count = Source.changing.count { $0 > 0 }
        result += count
        Source.changing.append(2)
    }
    return result
}

precondition(total(0) == 0 && starts == 0)
precondition(total(5) == 10 && initializedAt == 1)
precondition(total(2) == 4 && starts == 1 && visits == 7)
precondition(grow(5) == 15)
