func reads() {
    let mark = Mark(), board = Board()
    print(mark[keyPath: size], mixed.map { mark[keyPath: $0] }, equal.count, mark[keyPath: pair.0], pair.1)
    print(mark[keyPath: passed], named.mapValues { mark[keyPath: $0] }, board[keyPath: width], mark[keyPath: second])
    print(copied == size, mark[keyPath: length], maybe.map { mark[keyPath: $0] } as Any)
    var table = Table()
    table.other = \.size
    print(mark[keyPath: Table.path], mark[keyPath: table.first], mark[keyPath: table.other], mark[keyPath: table.late])
}

func locals() {
    let path = \Mark.size
    let paths = [path]
    var changed = \Mark.code
    changed = \.size
    _ = same(path)
    _ = same(paths)
    _ = same([\Mark.code, \Mark.size])
    _ = same(changed)
    _ = same(\Board.width)
}
