class TreeNode {
    let name: String
    private(set) weak var parent: TreeNode?
    private(set) var children: [TreeNode] = []

    init(_ name: String, children: [TreeNode] = []) {
        self.name = name
        for child in children {
            add(child)
        }
    }

    func add(_ child: TreeNode) {
        child.parent = self
        children.append(child)
    }

    func remove(_ child: TreeNode) -> TreeNode? {
        guard let index = children.firstIndex(where: { $0 === child }) else { return nil }
        child.parent = nil
        return children.remove(at: index)
    }

    var depth: Int { (parent?.depth ?? -1) + 1 }
    var path: String { (parent.map { $0.path + "/" } ?? "") + name }
    var size: Int { children.reduce(0) { $0 + $1.size } }

    func visit(_ body: (TreeNode) -> Void) {
        body(self)
        for child in children {
            child.visit(body)
        }
    }

    deinit {
        print("free \(name)")
    }
}
