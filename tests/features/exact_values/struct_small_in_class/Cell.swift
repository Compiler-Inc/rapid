struct Mark {
    var row: Int16
    var bold: Bool
}

final class Cell {
    var mark: Mark
    var next: Bool
    var tail: UInt8

    init(mark: Mark, next: Bool, tail: UInt8) {
        self.mark = mark
        self.next = next
        self.tail = tail
    }
}
