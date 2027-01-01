struct TextKey: ExpressibleByStringInterpolation, Equatable {
    let text: String
    init(stringLiteral value: String) { self.text = "lit(\(value))" }
    init(stringInterpolation: StringInterpolation) { self.text = "interp(\(stringInterpolation.buf))" }
    struct StringInterpolation: StringInterpolationProtocol {
        var buf = ""
        init(literalCapacity: Int, interpolationCount: Int) {}
        mutating func appendLiteral(_ literal: String) { buf += literal }
        mutating func appendInterpolation(_ value: Double) { buf += "D(\(value))" }
        mutating func appendInterpolation<T>(_ value: T) { buf += "T(\(value))" }
    }
}

struct AltText {
    let text: String
}

struct Target {
    func show(_ alt: AltText) -> String { "alt:\(alt.text)" }
    func show(_ key: TextKey) -> String { "key:\(key.text)" }
    @_disfavoredOverload
    func show<S: StringProtocol>(_ value: S) -> String { "sp:\(value)" }

    func showPlain(_ key: TextKey) -> String { "key:\(key.text)" }
    func showPlain<S: StringProtocol>(_ value: S) -> String { "sp:\(value)" }

    func showString(_ key: TextKey) -> String { "key:\(key.text)" }
    func showString(_ value: String) -> String { "str:\(value)" }
}

func run() {
    let value: Double? = 66.0
    let missing: Double? = nil
    let fallback: String = "none"
    let keyFallback: TextKey = "fb"
    let t = Target()
    let flag = true

    print(t.show(value.map { "\($0)" } ?? ""))
    print(t.show(missing.map { "\($0)" } ?? ""))
    print(t.show(value.map { "\($0)" } ?? fallback))
    print(t.show(value.map { "\($0)" } ?? keyFallback))
    print(t.show(value.flatMap { "\($0)" } ?? ""))
    print(t.show(missing.flatMap { "\($0)" } ?? ""))
    print(t.show(value.map({ "\($0)" }) ?? ""))
    print(t.show(value.map { x in return "\(x)" } ?? ""))
    print(t.show(value.map { flag ? "\($0)" : "z" } ?? ""))
    print(t.show(missing.map { flag ? "\($0)" : "z" } ?? ""))
    print(t.showPlain(value.map { "\($0)" } ?? ""))
    print(t.showPlain(value.map { "\($0)" } ?? keyFallback))
    print(t.showString(value.map { "\($0)" } ?? ""))
    print(t.showString(value.map { "\($0)" } ?? keyFallback))
    let k1: TextKey = value.map { "\($0)" } ?? ""
    let k2: TextKey = missing.map { "\($0)" } ?? ""
    print(k1.text, k2.text)
    let plain = value.map { "\($0)" } ?? ""
    print(type(of: plain), plain)
}
