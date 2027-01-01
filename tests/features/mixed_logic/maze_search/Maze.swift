struct Cell: Hashable {
    var row: Int
    var column: Int
}

enum MazeError: Error {
    case noStart
    case unevenRow(Int, width: Int)
}

struct Maze {
    let rows: [[Character]]
    let start: Cell

    init(_ drawing: String) throws {
        let rows = drawing.split(separator: "\n").map { Array($0) }
        let width = rows.first?.count ?? 0
        var start: Cell? = nil
        for (r, row) in rows.enumerated() {
            guard row.count == width else { throw MazeError.unevenRow(r, width: row.count) }
            if let c = row.firstIndex(of: "S") {
                start = Cell(row: r, column: c)
            }
        }
        guard let found = start else { throw MazeError.noStart }
        self.rows = rows
        self.start = found
    }

    subscript(cell: Cell) -> Character? {
        guard rows.indices.contains(cell.row), rows[cell.row].indices.contains(cell.column) else {
            return nil
        }
        return rows[cell.row][cell.column]
    }
}
