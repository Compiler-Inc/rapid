// The accumulator can be carried through a single-access loop, including
// when a zero-trip path reaches the same return block.
public var total = 11
public var history = 0

@inline(never)
func advance(_ n: Int, _ step: Int) -> Int {
    for _ in 0..<n { total += step }
    return total
}
precondition(advance(0, 8) == 11)
precondition(advance(1, -2) == 9)
precondition(advance(4097, 3) == 12300)

@inline(never)
func mix(_ n: Int) {
    for i in 0..<n { total = (total &* 3) ^ i }
}
var expected = total
for i in 0..<200 { expected = (expected &* 3) ^ i }
mix(200)
precondition(total == expected)

@inline(never)
func sample() -> Int { total }

@inline(never)
func observed(_ n: Int) {
    for _ in 0..<n {
        total += 1
        history += sample()
    }
}
total = -3
observed(10)
precondition(total == 7 && history == 25)

// A body observing the same location twice must see its intermediate state.
@inline(never)
func repeatAccess(_ n: Int) {
    for _ in 0..<n {
        total += 1
        total *= 2
    }
}
repeatAccess(4)
precondition(total == 142)
