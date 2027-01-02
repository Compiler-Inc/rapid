@resultBuilder
public struct NodeBuilder {
    public static func buildBlock(_ parts: [any Node]...) -> [any Node] {
        parts.flatMap { $0 }
    }
    public static func buildExpression(_ node: any Node) -> [any Node] { [node] }
    public static func buildExpression(_ text: String) -> [any Node] { [TextNode(text)] }
    public static func buildOptional(_ part: [any Node]?) -> [any Node] { part ?? [] }
    public static func buildEither(first: [any Node]) -> [any Node] { first }
    public static func buildEither(second: [any Node]) -> [any Node] { second }
    public static func buildArray(_ groups: [[any Node]]) -> [any Node] { groups.flatMap { $0 } }
}

public typealias TreeSpec = () -> any Node
