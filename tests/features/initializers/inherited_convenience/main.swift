for shape in makeAll() { print(shape.sides, shape.note) }
print(roof(half: 4).angle)
for n in [2, 6] {
    let (tile, roof, own) = checked(n)
    print(tile?.colour ?? "none", roof?.sides ?? 0, own?.note ?? "none")
}
print(parsed("8"), parsed("x"), separator: "; ")
print(make(Tile.self, 3).note, make(Roof.self, 3).sides)
print(words().longest, words().sides, words().note)
