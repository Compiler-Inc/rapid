// A discarded value keeps the previous accumulator. An accepted value
// forwards its payload before combining it with the accumulator.
@inline(never)
func fold(_ values: [Int], _ seed: Int) -> Int {
    let stream = values.lazy.compactMap { n -> Int? in
        if n < 0 { return nil }
        if n == 0 { return 7 }
        if n >= 10 { return nil }
        return 10 - n
    }
    return stream.reduce(into: seed) { $0 = $0 * 10 + $1 }
}

precondition(fold([], 5) == 5)
precondition(fold([-3, 11, -2, 10], 4) == 4)
precondition(fold([-5, 2, 0, -1, 9, 12, 5], 3) == 38715)
precondition(fold([1, 2, 3], 0) == 987)
