func readsMaybe(_ shelf: Shelf?) {
    print(shelf?[keyPath: \.number] ?? 0, shelf?[keyPath: \.cell.weight] as Any)
}

func changes(_ shelf: Shelf) {
    var own = shelf
    own[keyPath: \.number] = 9
    own[keyPath: \.cell.weight] += 2
    own[keyPath: \.cell.kept] += 1
    print(own.number, own.cell.weight, own.cell.kept, shelf[keyPath: \.cell.twice], shelf[keyPath: \.cell.late])
}

func through<Value>(_ cell: Cell, _ path: ReferenceWritableKeyPath<Cell, Value>, _ value: Value) {
    cell[keyPath: path] = value
    print(cell[keyPath: path])
}

func relabel(_ value: any Labelled, _ path: WritableKeyPath<any Labelled, String>) {
    var own = value
    own[keyPath: path] += "b"
    print(own.label)
}

func paths() -> [AnyKeyPath] { [\Cell.weight, \Cell.twice, \Bin<Int>.item, \Bin<String>.isFull, \Shelf.cell.weight] }
