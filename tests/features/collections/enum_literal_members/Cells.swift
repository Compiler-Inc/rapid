enum Cell: Equatable {
    case word(String), space, number(Int)
}

final class Buffer {
    let cells: [Cell] = [.word("x"), .number(1)]

    func add(_ values: [Cell], at index: Int) {
        print("array", values.count, index)
    }

    func add(_ values: ArraySlice<Cell>, at index: Int) {
        print("slice", values.count, index)
    }

    func add(_ value: Cell, at index: Int) {
        print("single", index)
    }

    func first(_ pattern: Cell) -> Cell? {
        cells.first { $0 == pattern }
    }

    func hasSpace() -> Bool {
        [.space, .word("a")].contains(first(.space) ?? .word("x"))
    }
}

struct Batch {
    init(_ apply: (Buffer) -> Void) {
        apply(Buffer())
    }
}
