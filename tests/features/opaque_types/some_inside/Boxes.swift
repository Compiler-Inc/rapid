struct Box<Value: Hashable> {
    let value: Value
    let mark: (some Hashable)? = 7

    func wrapped() -> (some Collection<Value>)? { [value, value] }

    var both: (first: some Hashable, second: some Hashable) { (value, [value]) }
}

func same<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }

// The default values are bodies of the function too, and say nothing about its result.
func padded(_ text: String = "x", by count: Int = 2) -> some Collection<Character> {
    text + String(repeating: ".", count: count)
}

extension Collection {
    func ends(_ other: [Element] = []) -> some Collection<Element> { Array(prefix(1)) + Array(suffix(1)) + other }
}
