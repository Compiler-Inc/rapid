enum Token { case number(Int), pair(name: String, value: Double), end }
enum Tree<Leaf> { case leaf(Leaf); indirect case node([Tree<Leaf>]) }

func numbers(_ xs: [Int]) -> [Token] { xs.map(Token.number) }
func maker() -> (String, Double) -> Token { Token.pair }
func leaves<T>(_ xs: [T]) -> Tree<T> { .node(xs.map(Tree.leaf)) }
func wrapped(_ xs: [Int]) -> [Int?] { xs.map(Optional.some) }
