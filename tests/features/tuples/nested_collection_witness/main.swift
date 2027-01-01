let slice = GridSlice([(("a", 1), "x"), (("b", 2), "y")])
let first = readFirst(slice)
print(first.0.0, first.0.1, first.1)

var grid = EditableGrid([(("p", 3), 10), (("q", 4), 20)])
grid[0] = (("r", 5), 30)
let updated = readFirst(grid)
print(updated.0.0, updated.0.1, updated.1)
