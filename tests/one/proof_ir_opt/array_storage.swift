// Empty buffers and shared buffers still require bounds and uniqueness checks.
final class Cell {
    let value: Int
    init(_ value: Int) { self.value = value }
}

struct Entry {
    let cell: Cell
}

@inline(never)
func update(_ rows: inout [[Entry]], _ row: Int, _ value: Int) -> Int {
    let oldCount = rows[row].count
    rows[row].append(Entry(cell: Cell(value)))
    return rows[row][oldCount].cell.value
}

@inline(never)
func replace(_ cells: inout [Cell], _ index: Int, _ cell: Cell) -> Cell {
    let old = cells[index]
    cells[index] = cell
    return old
}

let seed = Cell(5)
let original = [[], [Entry(cell: seed)]]
var changed = original
precondition(update(&changed, 0, 11) == 11)
precondition(update(&changed, 1, 17) == 17)
precondition(original[0].isEmpty && original[1].count == 1)
precondition(changed[0].count == 1 && changed[1].count == 2)
precondition(changed[1][0].cell === seed)
let copy = [seed, seed]
var cells = copy
precondition(replace(&cells, 1, Cell(3)) === seed)
precondition(cells[1].value == 3 && copy[1] === seed)
