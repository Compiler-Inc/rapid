enum Item { case text(String), pair(Int, Int), point((x: Int, y: Int)), none }
enum Outcome<Value> { case done(Value), failed(any Error), later(Value, after: Int) }
indirect enum Tree { case leaf(Int), node(Tree, Tree) }
struct Broken: Error { var code: Int }

func items(_ texts: [String]) -> [Item] { texts.map(Item.text) }
func points(_ all: [(x: Int, y: Int)]) -> [Item] { all.map(Item.point) }
func outcomes<T>(_ all: [T]) -> [Outcome<T>] { all.map(Outcome.done) }
func leaves(_ all: [Int]) -> [Tree] { all.map(Tree.leaf) }
func wrapped(_ all: [Int]) -> [Int?] { all.map(Optional.some) }
func results(_ all: [Int]) -> [Result<Int, Broken>] { all.map(Result.success) }

struct Maker {
    var text: (String) -> Item = Item.text
    var pair: (Int, Int) -> Item = Item.pair
    var join: (Tree, Tree) -> Tree = Tree.node
}

func sum(_ tree: Tree) -> Int {
    switch tree {
    case .leaf(let n): return n
    case .node(let a, let b): return sum(a) + sum(b)
    }
}
