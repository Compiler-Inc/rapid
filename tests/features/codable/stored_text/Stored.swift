import Foundation

extension Array: @retroactive RawRepresentable where Element: Codable {
    public init?(rawValue: String) {
        guard let made = try? JSONDecoder().decode([Element].self, from: Data(rawValue.utf8)) else { return nil }
        self = made
    }

    public var rawValue: String {
        guard let data = try? JSONEncoder().encode(self) else { return "[]" }
        return String(decoding: data, as: UTF8.self)
    }
}

protocol Kept: Codable {
    static var key: String { get }
    init()
}

extension Kept {
    static var key: String { String(describing: Self.self) }

    static func read(_ store: [String: Data]) -> Self {
        guard let data = store[key], let made = try? JSONDecoder().decode(Self.self, from: data) else { return Self() }
        return made
    }

    func write(_ store: inout [String: Data]) { store[Self.key] = try? JSONEncoder().encode(self) }
}
