import Foundation

extension KeyedDecodingContainer {
    func flexibleInt(forKey key: Key) throws -> Int {
        if let number = try? decode(Int.self, forKey: key) { return number }
        let text = try decode(String.self, forKey: key)
        guard let number = Int(text) else {
            throw DecodingError.dataCorruptedError(forKey: key, in: self, debugDescription: "not a number: \(text)")
        }
        return number
    }

    func lossy<T: Decodable>(_ type: T.Type, forKey key: Key, default value: T) -> T {
        (try? decodeIfPresent(type, forKey: key)) ?? value
    }
}

struct Item: Decodable, Identifiable {
    let id: Int
    let title: String
    let tags: [String]
    let kind: Kind

    enum Kind: String, Decodable {
        case a, b, unknown

        init(from decoder: any Decoder) throws {
            let raw = try decoder.singleValueContainer().decode(String.self)
            self = Kind(rawValue: raw) ?? .unknown
        }
    }

    private enum CodingKeys: String, CodingKey { case id, title = "name", tags, kind }
}

extension Item {
    init(from decoder: any Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        id = try values.flexibleInt(forKey: .id)
        title = values.lossy(String.self, forKey: .title, default: "untitled")
        tags = values.lossy([String].self, forKey: .tags, default: [])
        kind = try values.decodeIfPresent(Kind.self, forKey: .kind) ?? .a
    }
}
