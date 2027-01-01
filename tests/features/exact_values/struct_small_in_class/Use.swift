func change(_ cell: Cell, to mark: Mark) -> Mark {
    let old = cell.mark
    cell.mark = mark
    return old
}
