public protocol Node {
    func render(depth: Int) -> String
}

public struct TextNode: Node {
    public let text: String
    public init(_ text: String) { self.text = text }
    public func render(depth: Int) -> String {
        String(repeating: " ", count: depth) + text
    }
}

public struct GroupNode: Node {
    public let label: String
    public let children: [any Node]
    public init(_ label: String, @NodeBuilder _ content: () -> [any Node]) {
        self.label = label
        self.children = content()
    }
    public func render(depth: Int) -> String {
        let head = String(repeating: " ", count: depth) + label + ":"
        let body = children.map { $0.render(depth: depth + 1) }
        return ([head] + body).joined(separator: "\n")
    }
}
