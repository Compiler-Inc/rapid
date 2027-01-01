@resultBuilder
enum ListBuilder {
    static func buildBlock(_ parts: String...) -> [String] {
        return parts
    }
}

func list(_ title: String, @ListBuilder _ content: () -> [String]) -> String {
    var text = title + ":"
    for (index, part) in content().enumerated() {
        text += " \(index + 1).\(part)"
    }
    return text
}
