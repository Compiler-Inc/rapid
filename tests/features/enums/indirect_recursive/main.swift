let sum = Expression.add(.number(7), .negate(.number(12)))
let product = Expression.multiply(sum, .add(sum, .number(3)))
print(render(product), "=", evaluate(product))
print(render(.negate(product)), "=", evaluate(.negate(product)))
var tree = Tree.empty
for value in [40, -3, 88, 12, 40, 5] {
    tree = tree.inserting(value)
}
let smaller = tree
tree = tree.inserting(-100)
print(tree.sorted)
print(smaller.sorted)
