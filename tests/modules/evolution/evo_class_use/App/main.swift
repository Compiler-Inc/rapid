import Lib
func go() { let n = Node(value: 3, tag: "t"); n.value += 1
  print(n.describe(), n.size, n.fixed(), n.tag, Node.make().describe())
  let l: Node = Leaf(value: 1, tag: "leaf"); print(l.describe(), l is Leaf) }
go()
