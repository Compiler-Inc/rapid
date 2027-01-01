protocol ThreeRows {}
protocol EqualSides {}

struct Rack<let Rows: Int, let Columns: Int> {}

extension Rack: ThreeRows where Rows == 3 {
    struct Group {}
}

extension Rack: EqualSides where Rows == Columns {
    struct Square {}
}

struct Shelf<let Size: Int> {}

extension Shelf where Size == 0 {
    struct Empty {}
}

struct Store<Element, let Size: Int> {}

extension Store where Element == Int {
    struct Index {}
}
