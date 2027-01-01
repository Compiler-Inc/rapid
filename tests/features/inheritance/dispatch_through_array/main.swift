let shapes: [Shape] = [Shape(tag: "none"), Rectangle(2, 3.5), Triangle(tag: "tri"), Square(side: 3)]
print(listing(shapes))
print(totalArea(shapes), largest(shapes)?.tag ?? "empty")
scaleAll(shapes, by: 2)
print(listing(shapes))
print(totalArea(shapes), largest(shapes)?.tag ?? "empty")
print(largest([])?.tag ?? "empty", totalArea([]))
