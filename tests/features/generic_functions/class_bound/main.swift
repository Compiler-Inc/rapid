print(replace(Row([1]), by: [2, 3]))
print(replace(Node("q"), by: "r"))
print(mapped(Row(["a"])), append(Row([1]), 2), bump(Node(4)))
let first = Node(1)
first.next = Node(10)
print(bump(first))
let hold = Hold(Row([1]))
hold.value = [7, 8, 9]
print(hold.value, hold.node.label())
