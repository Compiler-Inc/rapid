var releases = 0
final class Counter {
    var calls = 0
    deinit { releases += 1 }
}

@inline(never)
func transform(_ values: [Int]) -> Int {
    let state = Counter()
    let mapped = values.lazy.filter { $0 % 3 == 0 }.map { value in
        state.calls += 1
        return value + state.calls
    }
    let total = mapped.reduce(into: 0) { $0 += $1 }
    precondition(state.calls == (values.count + 2) / 3)
    return total
}

for end in 0..<100 {
    let n = (end + 2) / 3
    precondition(transform(Array(0..<end)) == n * (2 * n - 1))
    precondition(releases == end + 1)
}
