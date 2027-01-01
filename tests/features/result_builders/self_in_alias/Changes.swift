struct Framed: Change {
    let isDouble: Bool

    func lines(content: Content) -> [String] {
        "----"
        content.text
        if isDouble { twice(content) }
        "----"
    }
    func twice(_ content: Content) -> String { content.text + content.text }
}

struct Plain: Change {
    func lines(content: Inside<Plain>) -> [String] {
        content.text
        "\(type(of: content))"
    }
}
