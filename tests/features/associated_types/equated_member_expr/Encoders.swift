enum Expr: CustomStringConvertible {
    case leaf(String)
    indirect case member(Expr, name: String)
    indirect case call(String, [Expr])

    var description: String {
        switch self {
        case .leaf(let s): return s
        case .member(let base, let name): return "\(base).\(name)"
        case .call(let fn, let args): return "\(fn)(\(args.map(\.description).joined(separator: ", ")))"
        }
    }
}

protocol Encoder {
    associatedtype Node
    func encode(_ value: Node) -> String
}

protocol TextEncoder: Encoder where Node == Expr {
    func label(_ value: Node) -> String
}

extension TextEncoder {
    func readField(_ value: Node, field: String) -> Node {
        let accessed = Node.member(value, name: field)
        return accessed
    }

    func wrapPair(_ value: Node) -> [Node] {
        let first = Node.member(value, name: "first")
        return [0, 1].map { index in
            Node.call("pick", [first, .leaf("\(index)")])
        }
    }

    func encode(_ value: Node) -> String {
        return readField(value, field: "raw").description
    }

    func label(_ value: Node) -> String {
        return wrapPair(value).map(\.description).joined(separator: "|")
    }
}

protocol PrimaryEncoder<Node>: Encoder {}
protocol FixedPrimary: PrimaryEncoder<Expr> {}

extension FixedPrimary {
    func tag(_ value: Node) -> String {
        let node = Node.member(value, name: "tag")
        return node.description
    }

    func encode(_ value: Node) -> String {
        return tag(value)
    }
}

protocol OwnEquated where Item == Expr {
    associatedtype Item
}

extension OwnEquated {
    func describe(_ value: Item) -> String {
        let typeCheck: Expr.Type = Item.self
        let _ = typeCheck
        return Item.member(value, name: "own").description
    }
}

struct ConcreteText: TextEncoder {}
struct ConcretePrimary: FixedPrimary {}
struct ConcreteOwn: OwnEquated { typealias Item = Expr }
