let shapes: [Shape] = [
    .circle(radius: 1.5),
    .rectangle(width: 2.5, height: 4),
    .rectangle(width: 3, height: 3),
    .rectangle(width: 7, height: 0),
    .polygon(sides: 5, name: "pentagon with a long name", regular: true),
    .empty,
]
for shape in shapes {
    let big = scaled(shape, by: 2)
    print(shape.title, area(shape), big.title, area(big), separator: " | ")
}
print(corners(shapes))
