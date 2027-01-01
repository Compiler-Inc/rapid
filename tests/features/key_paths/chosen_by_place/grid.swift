struct Grid {
    var cells = [3, 4, 5]
    subscript(i: Int) -> Int { cells[i] }
    subscript(i: Int) -> String { "cell \(cells[i])" }
    subscript(row r: Int) -> Bool { r == 1 }
    var first: Int { cells[0] }
}
