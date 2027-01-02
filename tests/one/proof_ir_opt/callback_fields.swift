enum Samples {
    static let small = sequence(first: 2) { $0 < 8 ? $0 &+ 2 : nil }
    static let large = sequence(first: 6) { $0 < 8 ? $0 &+ 2 : nil }
    static let reverse = sequence(first: 6) { $0 > 0 ? $0 &- 3 : nil }
    static var selected = small
}

@inline(never)
func score<S: Sequence>(_ values: S) -> Int where S.Element == Int {
    var total = 0
    for n in values { total = total &* 10 &+ n }
    return total
}

@inline(never)
func read() -> [Int] {
    [score(Samples.small), score(Samples.large), score(Samples.reverse),
     score(Samples.small), score(Samples.selected)]
}

let first = read()
precondition(first == [2468, 68, 630, 2468, 2468])
Samples.selected = Samples.reverse
let second = read()
precondition(second == [2468, 68, 630, 2468, 630])
print(first, second)
