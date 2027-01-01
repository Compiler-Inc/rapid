class Box<T> {
    let value: T
    init(_ value: T) { self.value = value }
    class func tag() -> String { "box of \(T.self)" }
    static func show(_ value: T) -> String { "[\(value)]" }
    func text() -> String { Self.tag() + " " + Self.show(value) }
    func later() -> () -> String { { [value] in Self.show(value) } }
}

final class Words: Box<String> {
    override class func tag() -> String { "words" }
    func both() -> String { Self.show(value) + Self.tag() }
}

@MainActor final class Model {
    private static func trimmed(_ s: String) -> String { String(s.drop { $0 == " " }) }
    private(set) var text = ""
    func set(_ s: String?) {
        guard let s else { return }
        let short = Self.trimmed(s)
        text = short
    }
}
