typealias Entry = (target: Substring, deps: [Substring])

func entriesEqual(_ actual: [Entry], _ expected: [Entry]) -> Bool {
    actual.count == expected.count && zip(actual, expected).allSatisfy(==)
}
