// fuzz: written
struct Node { var kids: [Node]; var more: [Node]; var third: [Node] }
func n<T: Sendable>(_ t: T) {}
func run() { n(Node(kids: [], more: [], third: [])) }
