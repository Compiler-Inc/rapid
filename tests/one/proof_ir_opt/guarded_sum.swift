// The first comparison supplies the invariant step. The inclusive
// upper bound, the seed and the direction of the comparison all matter.
@inline(never)
func score(_ a: [Int], _ b: [Int], _ lo: Int, _ hi: Int, _ seed: Int) -> Int {
    var total = seed
    for _ in lo...hi {
        if a.lexicographicallyPrecedes(b) { total &+= 1 }
    }
    return total
}

precondition(score([2], [3], 7, 7, 21) == 22)
precondition(score([3], [2], -8, 4, 21) == 21)
precondition(score([2], [2], -5, -1, 3) == 3)
precondition(score([], [3], -2, 2, Int.max - 1) == Int.min + 3)
precondition(score([1], [1, 2], Int.max - 2, Int.max, 9) == 12)

// A changing step and a second result must survive the backedge.
@inline(never)
func weighted(_ a: [Int], _ b: [Int], _ hi: Int) -> (Int, Int) {
    var total = 0
    var last = 0
    for i in 1...hi {
        if a.lexicographicallyPrecedes(b) { total &+= i }
        last = i
    }
    return (total, last)
}

let result = weighted([0], [1], 9)
precondition(result.0 == 45 && result.1 == 9)
