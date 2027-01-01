// The iterator's end flag travels with the current element and next
// position. Forwarding it must not add or skip a predicate evaluation.
var calls = 0
@inline(never)
func mark(_ x: Int) -> Int {
    calls += 1
    return x
}

@inline(never)
func tally(_ values: [Int], _ repeatCount: Int) -> Int {
    var total = 0
    for _ in 0..<repeatCount {
        let positives = values.count { mark($0) > 0 }
        total += positives
    }
    return total
}

precondition(tally([], 10) == 0 && calls == 0)
precondition(tally([3], 0) == 0 && calls == 0)
precondition(tally([4, -1, 2], 3) == 6 && calls == 9)
precondition(tally([-2, 0], 2) == 0 && calls == 13)
