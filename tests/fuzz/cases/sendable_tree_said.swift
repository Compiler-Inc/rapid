// fuzz: written
indirect enum Tree: Sendable { case leaf(Int), node(Tree, Tree) }
func n<T: Sendable>(_ t: T) {}
func run() { n(Tree.leaf(1)) }
