import Foundation

struct BoxScope {
    struct Swift {}

    struct Record: Codable, Equatable, Hashable {
        var title: String
        var count: Int
    }

    enum Payload: Codable, Equatable, Hashable {
        case note(String)
        case empty
    }

    enum Rank: CaseIterable, Comparable, Equatable, Hashable {
        case low
        case high
    }

    enum KeyName: String, RawRepresentable, CodingKey, CaseIterable {
        case first
        case second
    }
}

extension BoxScope {
    struct Extra: Codable, Equatable, Hashable {
        var flag: Bool
        var tag: String
    }
}

func roundTripBox<T: Codable>(_ value: T) throws -> T {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    let data = try encoder.encode(value)
    return try JSONDecoder().decode(T.self, from: data)
}
