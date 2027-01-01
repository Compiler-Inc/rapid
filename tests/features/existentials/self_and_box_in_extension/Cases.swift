protocol Token {
    func tag() -> String
}

func classify<T>(_ value: T) -> String { "plain" }
func classify<T: Token>(_ value: T) -> String { "token:\(value.tag())" }

func classifyType<T>(_ type: T.Type) -> String { "plain-type" }
func classifyType<T: Token>(_ type: T.Type) -> String { "token-type" }

func onlyPlainType<T>(_ type: T.Type) -> String { "\(type)" }

extension Token {
    func compareWith(_ other: any Token) -> String {
        return "\(classify(other)) \(classify(self))"
    }

    func selfTypeResult() -> String {
        return classifyType(Self.self)
    }

    func exactProtoTypeResult() -> String {
        return onlyPlainType((any Token).self)
    }

    func runtimeTypes(_ other: any Token) -> String {
        return "\(type(of: other)) \(type(of: self))"
    }
}

protocol Boxed<Item> {
    associatedtype Item
    var item: Item { get }
}

extension Boxed {
    func readBox(_ other: any Boxed<Int>) -> Int {
        return other.item
    }

    func sendableTag(_ other: any Boxed & Sendable) -> String {
        return "\(type(of: other))"
    }

    func metaLabel() -> String {
        let m: (any Boxed<Int>).Type = (any Boxed<Int>).self
        return "\(m)"
    }
}

struct Alpha: Token {
    func tag() -> String { "a" }
}

struct Beta: Token {
    func tag() -> String { "b" }
}

struct IntBox: Boxed, Sendable {
    var item: Int
}
