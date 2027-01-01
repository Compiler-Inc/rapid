let large = house(floors: 2, garden: true)
for line in large.outline() {
    print(line)
}
print(large.weight)
let small = house(floors: 1, garden: false)
print(small.outline(indent: 2).count, small.weight)
let hand = branch("root") {
    "twig"
    small
}
print(hand.outline())
