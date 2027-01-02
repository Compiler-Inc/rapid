enum Progression {
    static let signed = sequence(first: -3) { $0 < 6 ? $0 &+ 1 : nil }
    static let upper = sequence(first: Int.max &- 2) { $0 < Int.max ? $0 &+ 1 : nil }
    static let single = sequence(first: -7) { $0 < -7 ? $0 &+ 1 : nil }
    static let uneven = sequence(first: 2) { $0 < 7 ? $0 &+ 3 : nil }
    static let descending = sequence(first: 3) { $0 > -4 ? $0 &- 1 : nil }
}

@inline(never)
func bounds<S: Sequence>(_ s: S, _ low: Int, _ high: Int) -> Bool where S.Element == Int {
    let first = s.min()
    let last = s.max()
    return first == low && last == high
}

@inline(never)
func check() -> [Bool] {
    [bounds(Progression.signed, -3, 6), bounds(Progression.upper, Int.max - 2, Int.max),
     bounds(Progression.single, -7, -7), bounds(Progression.uneven, 2, 8),
     bounds(Progression.descending, -4, 3)]
}

let result = check()
precondition(result == [true, true, true, true, true])
print(result)
