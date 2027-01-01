struct Row {
    var cells: [Int]
    var label: String
}

@resultBuilder
enum RowBuilder {
    static func buildExpression(_ row: Row) -> [Row] {
        return [row]
    }

    static func buildBlock(_ parts: [Row]...) -> [Row] {
        return Array(parts.joined())
    }

    static func buildArray(_ parts: [[Row]]) -> [Row] {
        return Array(parts.joined())
    }
}

struct Grid {
    let rows: [Row]

    init(@RowBuilder rows: () -> [Row]) {
        self.rows = rows()
    }

    var sum: Int {
        return rows.reduce(0) { $0 + $1.cells.reduce(0, +) }
    }
}
