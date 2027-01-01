/* The element of a round is a value of its own that lasts until the round ends. What the pattern names are copies of its
 * parts, and a part without a name does not end any sooner. The optimizer may end them earlier, so this is for -Onone. */
func partsWithoutName() {
    for (_, b) in Rounds(left: 2, make: pair) { print("second", b.id) }
    for (_, _) in Rounds(left: 1, make: pair) { print("no name") }
    for case (_, 10) in Rounds(left: 1, make: { (Tracked($0), $0 + 10) }) { print("a number") }
}

func partsOfBoxes() {
    for case .two(_, let b) in Rounds(left: 2, make: { Boxed.two(Tracked($0), Tracked($0 + 1)) }) { print("second", b.id) }
    for case .two(_, _) in Rounds(left: 2, make: { $0 == 0 ? .none : Boxed.two(Tracked($0), Tracked($0 + 1)) }) { print("no name") }
}

func allParts() {
    for (a, b) in Rounds(left: 2, make: pair) { print("both", a.id, b.id) }
    for case let x? in Rounds(left: 2, make: { $0 == 0 ? nil : Tracked($0) }) { print("some", x.id) }
}

func changedVariables() {
    for var x in Rounds(left: 2, make: { Tracked($0) }) {
        x = Tracked(x.id + 5)
        print("changed", x.id)
    }
    for (var a, b) in Rounds(left: 1, make: pair) {
        a = b
        print("changed", a.id)
    }
}

func someParts<Value>(_ rounds: Rounds<(Value, Value)>) {
    for (_, b) in rounds { print("generic", type(of: b)) }
}
