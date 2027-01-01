print(boxTotal(), boxTag(), crateTotal(6), squareTotal(9))
let box = Box(tag: "own")
print(box.tag, box.sides, box.depth, box.total())
print(Crate().tag, Crate().total(), Square(side: 2).tag)
