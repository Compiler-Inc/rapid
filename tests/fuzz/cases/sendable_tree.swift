// fuzz: error
indirect enum Tree { case leaf(Int), node(Tree, Tree) }
func n<T: Sendable>(_ t: T) {}
func run() { n(Tree.leaf(1)) }
