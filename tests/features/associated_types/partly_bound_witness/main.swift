struct Pairs<S: Sequence> {
    let values: [S.Element]

    init<L: Sequence, R: Sequence>(_ left: L, _ right: R) where S == Zip2Sequence<L, R> {
        values = Array(zip(left, right))
    }
}

func pair<A: Sequence, B: Sequence>(_ a: A, _ b: B) -> (A.Element, B.Element) {
    Pairs(a, b).values[0]
}

let items = Pairs([1, 2], [true, false])
print(items.values[1].0, items.values[1].1)
print(pair(["a"], [42]))
