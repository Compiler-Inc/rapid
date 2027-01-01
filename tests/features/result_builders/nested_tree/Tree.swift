indirect enum Tree {
    case leaf(String, weight: Int)
    case branch(String, [Tree])

    var weight: Int {
        switch self {
        case .leaf(_, let weight): return weight
        case .branch(_, let children): return children.reduce(1) { $0 + $1.weight }
        }
    }

    func outline(indent: Int = 0) -> [String] {
        let margin = String(repeating: "  ", count: indent)
        switch self {
        case .leaf(let name, let weight):
            return [margin + "\(name) \(weight)"]
        case .branch(let name, let children):
            return [margin + name + "/"] + children.flatMap { $0.outline(indent: indent + 1) }
        }
    }
}
