struct Grid { var cells: [Int]; let w: Int; subscript(x: Int, y: Int) -> Int { get { let i = y * w + x; return cells[i] } set { let i = y * w + x; cells[i] = newValue } } }
@main struct M { static func main() { var g = Grid(cells: [1, 2, 3, 4], w: 2); g[1, 1] = 9; print(g[1, 1]) } }
