let grid = Grid()
print(text(grid), number(grid), flag(grid))
print(boxed(grid), type(of: boxed(grid)), maybe(grid) as Any)
let again: String = grid[keyPath: \Grid.[0]]
print(again)
