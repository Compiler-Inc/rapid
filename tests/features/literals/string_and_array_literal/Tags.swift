struct Tag: ExpressibleByStringLiteral {
    let text: String
    let weight: Double

    init(stringLiteral value: String) {
        text = value
        weight = Double(value.count) / 2
    }
}

struct TagList: ExpressibleByArrayLiteral {
    private(set) var tags: [Tag]
    var pinned = false

    init(arrayLiteral elements: Tag...) {
        tags = elements
    }

    mutating func add(_ tag: Tag) {
        tags.append(tag)
    }

    var text: String {
        return tags.map { "\($0.text)(\($0.weight))" }.joined(separator: ",")
    }
}
