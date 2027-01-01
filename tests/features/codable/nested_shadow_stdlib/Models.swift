import Foundation

struct ShadowOuter {
    struct String: Codable, Equatable {
        var raw: Swift.String
    }

    struct Inner: Equatable {
        var x: String
    }

    struct Decoder {}

    struct Plain: Equatable {
        var count: Int
    }

    enum Tag: Codable, Equatable {
        case named(String)
        case empty
    }
}

extension ShadowOuter.Inner: Codable {}
extension ShadowOuter.Plain: Codable {}

func roundTripShadow<T: Codable>(_ value: T) throws -> T {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    let data = try encoder.encode(value)
    return try JSONDecoder().decode(T.self, from: data)
}
