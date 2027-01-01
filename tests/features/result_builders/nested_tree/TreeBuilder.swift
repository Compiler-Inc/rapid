@resultBuilder
enum TreeBuilder {
    static func buildExpression(_ tree: Tree) -> [Tree] { [tree] }
    static func buildExpression(_ name: String) -> [Tree] { [.leaf(name, weight: name.count)] }
    static func buildBlock(_ parts: [Tree]...) -> [Tree] { parts.flatMap { $0 } }
    static func buildOptional(_ part: [Tree]?) -> [Tree] { part ?? [] }
    static func buildEither(first part: [Tree]) -> [Tree] { part }
    static func buildEither(second part: [Tree]) -> [Tree] { part }
    static func buildArray(_ parts: [[Tree]]) -> [Tree] { parts.flatMap { $0 } }
}

func branch(_ name: String, @TreeBuilder _ children: () -> [Tree]) -> Tree {
    return .branch(name, children())
}
