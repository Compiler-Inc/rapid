protocol Scalable {
    associatedtype Factor
    static func * (value: Self, by: Factor) -> Self
    func scaled(_ by: Factor) -> Self
}

extension Scalable {
    static func * (value: Self, by: Factor) -> Self { return value.scaled(by) }
}

/* What the operator takes does not say what Factor is, scaled(_:) does. */
struct Length: Scalable {
    var meters: Double
    static func * (value: Length, by: Int) -> Length { return Length(meters: value.meters * 100 * Double(by)) }
    func scaled(_ by: Double) -> Length { return Length(meters: meters * by) }
}

struct Word: Scalable {
    var text: String
    func scaled(_ by: Int) -> Word { return Word(text: String(repeating: text, count: by)) }
    static func * (value: Word, by: Int) -> Word { return Word(text: "[" + value.scaled(by).text + "]") }
    static func * (value: Word, by: String) -> Word { return Word(text: value.text + by) }
}
