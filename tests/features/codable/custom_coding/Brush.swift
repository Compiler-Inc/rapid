import Foundation

struct Millimeters: Codable, Equatable {
    var value: Double

    init(value: Double) {
        self.value = value
    }

    init(from decoder: any Decoder) throws {
        let container = try decoder.singleValueContainer()
        value = try container.decode(Double.self) / 10
    }

    func encode(to encoder: any Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(value * 10)
    }
}

struct Brush: Codable, Equatable {
    var width: Millimeters
    var tint: Tint
}

func brushText(_ brush: Brush) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return String(decoding: try encoder.encode(brush), as: UTF8.self)
}

func brush(from text: String) throws -> Brush {
    try JSONDecoder().decode(Brush.self, from: Data(text.utf8))
}
