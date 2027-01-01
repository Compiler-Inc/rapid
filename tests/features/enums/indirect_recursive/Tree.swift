enum Tree {
    case empty
    indirect case node(left: Tree, value: Int, right: Tree)

    func inserting(_ new: Int) -> Tree {
        guard case let .node(left, value, right) = self else {
            return .node(left: .empty, value: new, right: .empty)
        }
        if new < value {
            return .node(left: left.inserting(new), value: value, right: right)
        }
        return .node(left: left, value: value, right: right.inserting(new))
    }

    var sorted: [Int] {
        switch self {
        case .empty:
            return []
        case let .node(left, value, right):
            return left.sorted + [value] + right.sorted
        }
    }
}

func render(_ expression: Expression) -> String {
    switch expression {
    case .number(let value): return "\(value)"
    case let .add(left, right): return "(" + render(left) + " + " + render(right) + ")"
    case let .multiply(left, right): return render(left) + " * " + render(right)
    case .negate(let inner): return "-" + render(inner)
    }
}
