final class FileNode: TreeNode {
    let bytes: Int

    init(_ name: String, bytes: Int) {
        self.bytes = bytes
        super.init(name)
    }

    override var size: Int { bytes }
}

func sampleTree() -> TreeNode {
    return TreeNode("root", children: [
        TreeNode("photos", children: [FileNode("cat", bytes: 512), FileNode("sea", bytes: 77)]),
        FileNode("notes", bytes: 9),
    ])
}

func listing(_ root: TreeNode) -> [String] {
    var lines: [String] = []
    root.visit { node in
        let kind = node is FileNode ? "file" : "folder"
        lines.append("\(node.depth) \(node.path) \(node.size) \(kind)")
    }
    return lines
}

func find(_ name: String, in root: TreeNode) -> TreeNode? {
    if root.name == name { return root }
    for child in root.children {
        if let match = find(name, in: child) { return match }
    }
    return nil
}
