import Foundation

protocol Parseable: Decodable {
    init()
}

@propertyWrapper
struct Box<Value>: Decodable where Value: Decodable {
    var wrappedValue: Value
    init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
    init(from decoder: any Decoder) throws {
        let c = try decoder.singleValueContainer()
        self.wrappedValue = try c.decode(Value.self)
    }
}

struct Entry: Parseable {
    var other: Int = 0
    @Box var count: Int = 7
    let note = "kept"

    enum CodingKeys: String, CodingKey {
        case other
    }

    init() {}
}

func run() {
    let e = try! JSONDecoder().decode(Entry.self, from: Data(#"{"other":1}"#.utf8))
    print(e.count, e.note, e.other)
}
