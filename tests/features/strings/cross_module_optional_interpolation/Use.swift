import CoreModel

func formatPair(_ name: String, _ group: String?) -> TokenNode {
    "pair(name: \(literal: name), group: \(literal: group))"
}
