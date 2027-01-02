public func buildPreview(flag: Bool, count: Int) -> TreeSpec {
    struct LocalBadge: Node {
        let value: Int
        func render(depth: Int) -> String {
            String(repeating: " ", count: depth) + "#\(value)"
        }
    }
    return {
        GroupNode("root") {
            "header"
            if flag {
                GroupNode("items") {
                    for i in 0..<count {
                        LocalBadge(value: i * 10)
                    }
                }
            } else {
                "empty"
            }
            GroupNode("nested") {
                "tail"
            }
        }
    }
}
