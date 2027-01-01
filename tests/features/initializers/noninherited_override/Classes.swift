class Grid {
    init() {}
}

class Row: Grid {
    init(index: Int) { super.init() }
}

final class FirstRow: Row {
    override init() { super.init(index: 0) }
}
