struct Box<Content> {
    let code: Int8
    var content: Content
    var opened: Bool = false

    init(code: Int8, content: Content) {
        self.code = code
        self.content = content
    }

    mutating func swap(for other: Content) -> Content {
        let old = content
        content = other
        opened = true
        return old
    }
}

struct Pair<Left, Right> {
    var left: Left
    var right: Right

    var flipped: Pair<Right, Left> {
        return Pair<Right, Left>(left: right, right: left)
    }
}
