// The transform must stay lazy, skip only the outer nil, and feed the
// reducer in input order. A rejected value must not reach the division.
@inline(never)
func digits(_ input: [Int]) -> Int {
    let kept = input.lazy.compactMap { x -> Int? in
        if x <= 0 { return nil }
        let digit = 12 / x
        return digit < 10 ? digit : nil
    }
    return kept.reduce(into: 1) { $0 = $0 * 10 + $1 }
}

@inline(never)
func nested(_ input: [Int]) -> Int {
    input.lazy.compactMap { x -> Int?? in
        if x < 0 { return nil }
        if x == 0 { return .some(nil) }
        return .some(x)
    }.reduce(0) { $0 + ($1 ?? 100) }
}

precondition(digits([]) == 1)
precondition(digits([-3, 0, 1]) == 1)
precondition(digits([0, 2, -3, 4, 1, 12, 90]) == 16310)
precondition(nested([-2, 3, 0, -1, 7]) == 110)

@inline(never)
func observe(_ input: [Int], _ transform: @escaping (Int) -> Int?) -> Int {
    let kept = input.lazy.compactMap(transform)
    return kept.reduce(into: 0) { $0 += $1 }
}

var seen: [Int] = []
let sum = observe([4, 0, 6]) { x in
    seen.append(x)
    return x == 0 ? nil : x
}
precondition(seen == [4, 0, 6] && sum == 10)
