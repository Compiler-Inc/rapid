struct Tint: Equatable {
    var red: UInt8
    var green: UInt8
    var blue: UInt8
    var name: String?
}

extension Tint: Codable {
    private enum Keys: String, CodingKey {
        case channels
        case name
    }

    init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: Keys.self)
        var channels = try container.nestedUnkeyedContainer(forKey: .channels)
        red = try channels.decode(UInt8.self)
        green = try channels.decode(UInt8.self)
        blue = channels.isAtEnd ? 99 : try channels.decode(UInt8.self)
        name = try container.decodeIfPresent(String.self, forKey: .name)
    }

    func encode(to encoder: any Encoder) throws {
        var container = encoder.container(keyedBy: Keys.self)
        var channels = container.nestedUnkeyedContainer(forKey: .channels)
        try channels.encode(red)
        try channels.encode(green)
        try channels.encode(blue)
        try container.encode(name ?? "untitled", forKey: .name)
    }
}
