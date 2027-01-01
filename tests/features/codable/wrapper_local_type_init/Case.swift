import Foundation

struct Note: ExpressibleByStringLiteral {
    let text: String
    init(stringLiteral value: String) { self.text = value }
    init(_ text: String) { self.text = text }
}

@propertyWrapper
struct Arg<Value: Decodable>: Decodable {
    var wrappedValue: Value
    init(wrappedValue: Value, note: Note? = nil) { self.wrappedValue = wrappedValue }
    init(from decoder: any Decoder) throws {
        let c = try decoder.singleValueContainer()
        self.wrappedValue = try c.decode(Value.self)
    }
}

struct Scope {}

extension Scope {
    private struct PathVal: Decodable {
        let raw: String
        init(_ value: String) { self.raw = value }
        init?(parsed: String) { self.raw = parsed }
    }

    private struct Cmd: Decodable {
        @Arg(note: .init("first"))
        var p1 = PathVal("a")

        @Arg(note: "second")
        var p2 = PathVal("b")
    }

    static func run() -> String {
        let json = Data(#"{"p1":{"raw":"x"},"p2":{"raw":"y"}}"#.utf8)
        let cmd = try! JSONDecoder().decode(Cmd.self, from: json)
        return "\(cmd.p1.raw) \(cmd.p2.raw)"
    }
}
