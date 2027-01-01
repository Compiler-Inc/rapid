func sameElements<S1: Sequence, S2: Sequence>(_ left: S1, _ right: S2) -> Bool
where S1.Element == S2.Element, S1.Element: Equatable {
    Array(left) == Array(right)
}

func sameElements<S1: Sequence, S2: Sequence, A: Equatable, B: Equatable>(_ left: S1, _ right: S2) -> Bool
where S1.Element == (key: A, value: B), S2.Element == (key: A, value: B) {
    Array(left).elementsEqual(Array(right), by: { $0.key == $1.key && $0.value == $1.value })
}

func checkEmptySameType() -> String {
    let empty: [Int] = []
    let one: [Int] = [1]
    return "\(sameElements(empty, [])) \(sameElements(one, []))"
}
