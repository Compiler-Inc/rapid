protocol NodeInfo {
    static var children: [NodeInfo.Type] { get }
    static var tag: Int { get }
}

protocol LeafInfo: NodeInfo {}

extension NodeInfo {
    static func totalTags(_ root: NodeInfo.Type) -> Int {
        var sum = root.tag
        for child in root.children {
            sum += totalTags(child)
        }
        return sum
    }

    static func firstLeaf(_ root: NodeInfo.Type) -> LeafInfo.Type? {
        for child in root.children {
            if let leaf = child as? LeafInfo.Type, child.children.isEmpty {
                return leaf
            }
            if let leaf = firstLeaf(child) {
                return leaf
            }
        }
        return nil
    }

    static func ownTag() -> Int {
        let me: Self.Type = Self.self
        return me.tag
    }

    static func protoMetaMatches() -> Bool {
        let meta: NodeInfo.Protocol = NodeInfo.self
        return meta == NodeInfo.self
    }
}

struct RootNode: NodeInfo {
    static let children: [NodeInfo.Type] = [BranchNode.self, EndLeaf.self]
    static let tag = 1
}

struct BranchNode: NodeInfo {
    static let children: [NodeInfo.Type] = [InnerLeaf.self]
    static let tag = 10
}

struct InnerLeaf: LeafInfo {
    static let children: [NodeInfo.Type] = []
    static let tag = 100
}

struct EndLeaf: LeafInfo {
    static let children: [NodeInfo.Type] = []
    static let tag = 1000
}
