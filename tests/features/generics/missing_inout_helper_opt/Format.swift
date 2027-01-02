public let defaultClosed: Set<String> = ["br", "hr"]

public func format(_ nodes: [Tree], closed: Set<String> = defaultClosed) -> String {
    nodes.reduce(into: "") { $0.append(format($1, closed: closed)) }
}

public func format(_ node: Tree, closed: Set<String> = defaultClosed) -> String {
    var out = ""
    format(node, into: &out, closed: closed)
    return out
}

func format(_ node: Tree, into out: inout String, closed: Set<String>) {
    switch node {
    case let .leaf(s):
        out.append(s)
    case let .branch(tag, attrs, children):
        out.append("<")
        out.append(tag)
        format(attrs, into: &out)
        out.append(">")
        if !children.isEmpty || !closed.contains(tag) {
            out.append(format(children, closed: closed))
            out.append("</")
            out.append(tag)
            out.append(">")
        }
    case let .group(children):
        out.append(format(children, closed: closed))
    }
}

func format(_ attrs: [(String, String?)], into out: inout String) {
    attrs.forEach { k, v in
        guard let v = v else { return }
        out.append(" ")
        out.append(k)
        out.append("=\"")
        out.append(v)
        out.append("\"")
    }
}
