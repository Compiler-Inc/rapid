public struct Note: ExpressibleByStringLiteral, Sendable {
    public let text: String
    public init(stringLiteral value: String) { self.text = value }
    public init(_ text: String, detail: String? = nil) { self.text = text }
}

public protocol ScalarArg {
    static var zero: Self { get }
}

extension Int: ScalarArg {
    public static var zero: Int { 0 }
}

@propertyWrapper
public struct Toggle<Value> {
    public var wrappedValue: Value
    public init(raw: Value) { self.wrappedValue = raw }
}

extension Toggle: Decodable where Value: Decodable {
    public init(from decoder: any Decoder) throws {
        let c = try decoder.singleValueContainer()
        self.wrappedValue = try c.decode(Value.self)
    }
}

extension Toggle where Value == Bool {
    public init(wrappedValue: Bool, tag: String = "default", note: Note? = nil) {
        self.init(raw: wrappedValue)
    }
}

@propertyWrapper
public struct Setting<Value> {
    public var wrappedValue: Value
    public init(raw: Value) { self.wrappedValue = raw }
}

extension Setting: Decodable where Value: Decodable {
    public init(from decoder: any Decoder) throws {
        let c = try decoder.singleValueContainer()
        self.wrappedValue = try c.decode(Value.self)
    }
}

extension Setting where Value: ScalarArg {
    public init(wrappedValue: Value, note: Note? = nil) {
        self.init(raw: wrappedValue)
    }
}

extension Setting {
    public init<T>(wrappedValue: T?, note: Note? = nil) where Value == T? {
        self.init(raw: wrappedValue)
    }
}
