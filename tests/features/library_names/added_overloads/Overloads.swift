/// Overloads that this module adds to library types. The arguments choose between them and the library's own.
extension Array where Element == Int {
    func map(_ factor: Int) -> [Int] { self.map { $0 * factor } }
    func contains(_ low: Int, _ high: Int) -> Bool { self.contains { $0 >= low && $0 <= high } }
    mutating func append(_ value: Int, twice: Bool) {
        append(value)
        if twice { append(value) }
    }
}

extension String {
    func hasPrefix(_ length: Int) -> String { String(self.prefix(length)) }
    func uppercased(_ first: Bool) -> String {
        first ? self.prefix(1).uppercased() + self.dropFirst() : self.uppercased()
    }
}

func chosen() -> [String] {
    var numbers = [3, 5]
    numbers.append(8, twice: true)
    numbers.append(1)
    let doubled = numbers.map(2)
    let texts = numbers.map { "\($0)" }
    return [
        "\(numbers)", "\(doubled)", texts.joined(separator: "+"),
        "\(numbers.contains(8)) \(numbers.contains(6, 7)) \(numbers.contains(4, 5))",
        "swift".hasPrefix(2), "\("swift".hasPrefix("sw"))", "swift".uppercased(true), "swift".uppercased(false),
        "swift".uppercased(),
    ]
}
