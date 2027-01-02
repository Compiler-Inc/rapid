@inline(never)
func values(_ r: Range<Int>, _ seed: Int) -> (Int, Int?, Int?) {
    (r.reduce(seed, &+), r.min(), r.max())
}

@inline(never)
func withEffects(_ r: Range<Int>, _ limit: Int) -> [Int] {
    var seen: [Int] = []
    for x in r {
        if x == limit { break }
        seen.append(x)
    }
    return seen
}

@inline(never)
func fromBuffer(_ a: ContiguousArray<Int>) -> (Int?, Int?) {
    (a.min(), a.max())
}

func check(_ lo: Int, _ hi: Int, _ seed: Int) {
    var sum = seed
    var i = lo
    while i < hi {
        sum = sum &+ i
        i += 1
    }
    let result = values(lo..<hi, seed)
    precondition(result.0 == sum)
    if lo == hi {
        precondition(result.1 == nil && result.2 == nil)
    } else {
        precondition(result.1 == lo && result.2 == hi - 1)
    }
}
for delta in 0...31 {
    check(Int.min, Int.min + delta, Int.min)
    check(Int.max - delta, Int.max, Int.max)
    check(-13, -13 + delta, -71)
}
precondition(withEffects(-3..<8, 1) == [-3, -2, -1, 0])
let empty = fromBuffer([])
precondition(empty.0 == nil && empty.1 == nil)
let both = fromBuffer([3, -1, 7, -101, 82, 0, 0])
precondition(both.0 == -101 && both.1 == 82)
print(values(-7..<9, 1).0)
