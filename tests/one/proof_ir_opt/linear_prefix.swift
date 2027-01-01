// Check both induction directions, wrapping accumulators and multiple
// values live on the last iteration.
@inline(never)
func accumulate(_ n: Int, _ seed: Int, _ step: Int) -> Int {
    var value = seed
    for _ in 0..<n { value &+= step }
    return value
}

@inline(never)
func span(_ first: Int, _ stop: Int, _ initial: Int) -> (Int, Int, Int) {
    var i = first, x = initial
    repeat {
        let previous = x
        x += 1
        if i == stop { return (i, previous, x) }
        i &+= 1
    } while true
}

@inline(never)
func remaining(_ n: Int, _ seed: UInt) -> UInt {
    var value = seed
    for _ in 1...n { value -= 1 }
    return value
}

@inline(never)
func descend(_ n: Int, _ seed: Int) -> Int {
    var value = seed
    for _ in 1...n { value -= 1 }
    return value
}

precondition(accumulate(0, 9, 3) == 9)
precondition(accumulate(3, Int.max, 2) == Int.min + 5)
precondition(accumulate(91, -7, -50) == -4557)
precondition(remaining(8, 8) == 0)
precondition(remaining(1, UInt.max) == UInt.max - 1)
precondition(descend(1024, Int.min + 1024) == Int.min)
precondition(span(8, 8, -3) == (8, -3, -2))
precondition(span(-9, 20, -13) == (20, 16, 17))
precondition(span(Int.max - 3, Int.min + 2, Int.max - 7) == (Int.min + 2, Int.max - 1, Int.max))

// The arbitrary checked step must still trap if it overflows, even when
// its wrapping product with the trip count would be small.
@inline(never)
func checked(_ n: Int, _ delta: Int) -> Int {
    var value = 3
    for _ in 0..<n { value += delta }
    return value
}
precondition(checked(37, -2) == -71)
