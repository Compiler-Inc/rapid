struct Grid<Cell> {
    let columns: Int
    var cells: [Cell]

    static var bytesPerCell: Int {
        return MemoryLayout<Cell>.stride
    }

    static func filled(with cell: Cell, columns: Int, rows: Int) -> Grid<Cell> {
        return Grid(columns: columns, cells: Array(repeating: cell, count: columns * rows))
    }

    static func + (top: Grid, bottom: Grid) -> Grid {
        return Grid(columns: top.columns, cells: top.cells + bottom.cells)
    }

    subscript(column: Int, row: Int) -> Cell {
        get { return cells[row * columns + column] }
        set { cells[row * columns + column] = newValue }
    }
}

extension Grid where Cell == Bool {
    static var tiny: Grid {
        return Grid(columns: 1, cells: [true])
    }

    var lit: Int {
        return cells.filter { $0 }.count
    }
}
