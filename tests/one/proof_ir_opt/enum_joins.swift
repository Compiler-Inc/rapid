var observations: [Int] = []

enum Source {
    static let values = sequence(first: 1) { n -> Int? in
        observations.append(n)
        if n == 4 { return nil }
        if n < 0 { return 4 }
        return n < 3 ? n &+ 1 : -1
    }
}

@inline(never)
func visit<S: Sequence>(_ input: S) -> Int where S.Element == Int {
    var total = 0
    for n in input { total = total &* 3 &+ n }
    return total
}

@inline(never)
func read() -> Int {
    visit(Source.values)
}

let order = [1, 2, 3, -1, 4]
precondition(read() == 163 && observations == order)
precondition(read() == 163 && observations == order + order)
print(observations)
