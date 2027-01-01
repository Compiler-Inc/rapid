final class Label {
    let text: String
    init(_ text: String) { self.text = text }
}

extension Label: Codable {}

struct Position {
    let offset: Int
}

extension Position: Codable {}
