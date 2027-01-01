@inline(never)
func rank(_ a: [Substring], _ b: [Substring], _ rounds: Int) -> Int {
    var score = 0
    for _ in 0..<rounds {
        if a.lexicographicallyPrecedes(b) { score &+= 3 }
    }
    return score
}

let words = "one/two/three".split(separator: "/")
precondition(rank(words, words, 9) == 0)
precondition(rank(["one"], words, 7) == 21)
precondition(rank(words, ["one"], 4) == 0)
precondition(rank([], words, 0) == 0)

@inline(never)
func tally(_ values: [Int], _ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let hits = values.count { $0 + 1 > 0 }
        total &+= hits
    }
    return total
}

precondition(tally([-1, 0, 2], 8) == 16)
precondition(tally([Int.max], 0) == 0)

// A noncapturing predicate can still have observable effects.
var visits = 0
let samples = [2, 3, 4]
@inline(never)
func observe(_ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let hits = samples.count { value in
            visits += 1
            return value > visits
        }
        total += hits
    }
    return total
}
precondition(observe(4) == 3 && visits == 12)

var changing = [1, 2]
@inline(never)
func update(_ rounds: Int) -> Int {
    var total = 0
    for _ in 0..<rounds {
        let hits = changing.count { $0 > 0 }
        total += hits
        changing.append(1)
    }
    return total
}
precondition(update(4) == 14)

var comparisons = 0
struct Key: Comparable {
    var value: Int
    static func < (a: Key, b: Key) -> Bool {
        comparisons += 1
        return a.value < b.value
    }
}
let left = [Key(value: 1)]
let right = [Key(value: 9)]
for _ in 0..<6 {
    precondition(left.lexicographicallyPrecedes(right))
}
precondition(comparisons == 6)
