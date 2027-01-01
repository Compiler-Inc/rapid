for shape in [Shape(), Square(), Sealed()] {
    print(shape.describe(3), shape.first(of: [1, 2, 3, 4, 5]) ?? -1)
    let (type, add) = shape.parts()
    print(type, type.name(), add(10))
    print(shape.kept().map { $0.name() })
}
print(Shape.made)
print(Square.label(), Shape.label())
print(Sealed().wrap(["a", "b"]))
print(Box(4).text(), Words("x").text(), Words("y").both(), Words("z").later()())
let model = Model()
model.set(nil)
model.set("  left")
print(model.text)

let types: [Shape.Type] = [Shape.self, Square.self, Sealed.self]
for type in types {
    let same = type
    print(same.sides, same.name(), same.limit, same.twice(same.sides))
}
