import Foundation

struct TopTag: Codable, Equatable {
    var code: Int
}

struct Outer {
    struct Sibling: Codable, Equatable {
        var label: String
    }

    struct Inner: Equatable {
        var name: String
        var tag: TopTag
        var sib: Sibling
        var extra: Extra
    }

    enum Kind: Equatable {
        case text(String)
        case num(Int)
    }
}

extension Outer {
    struct Extra: Codable, Equatable {
        var flag: Bool
    }
}

extension Outer.Inner: Codable {}
extension Outer.Kind: Codable {}

struct Box<T> {
    struct Entry {
        var value: T
    }
}

extension Box.Entry: Equatable where T: Equatable {}
extension Box.Entry: Decodable where T: Decodable {}
extension Box.Entry: Encodable where T: Encodable {}

func roundTrip<T: Codable>(_ value: T) throws -> T {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    let data = try encoder.encode(value)
    return try JSONDecoder().decode(T.self, from: data)
}
