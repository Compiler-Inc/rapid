var grid = Grid(rows: 2, columns: 3, fill: 7)
paint(&grid)
print(grid.cells, grid.writes)
print(grid[0, 1], grid[1, 0], grid[1, 2])
let copied = copyRow(grid, from: 1, to: 0)
print(copied.cells, copied.writes)
print(grid[row: 0], copied[row: 0])
grid[row: 1] = [-1, -2, -3]
print(grid.cells, grid.writes)
