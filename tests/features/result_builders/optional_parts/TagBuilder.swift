@resultBuilder
struct TagBuilder {
    static func buildBlock(_ parts: String...) -> String {
        return parts.joined(separator: "/")
    }

    static func buildOptional(_ part: String?) -> String {
        return part ?? "-"
    }

    static func buildFinalResult(_ joined: String) -> Tag {
        return Tag(text: joined, size: joined.count)
    }
}

struct Tag {
    var text: String
    var size: Int
}

func makeTag(@TagBuilder _ body: () -> Tag) -> Tag {
    var tag = body()
    tag.size *= 10
    return tag
}
