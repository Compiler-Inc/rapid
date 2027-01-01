protocol IndexSource { associatedtype Index }
struct Table: IndexSource { typealias Index = Int }

protocol Row {
    associatedtype Parent: IndexSource
    associatedtype Position where Position == Parent.Index
    var offset: Position { get }
    static func at(_ index: Position) -> Self
}

struct Entry: Row {
    typealias Parent = Table
    let offset: Int
    static func at(_ index: Int) -> Entry { Entry(offset: index) }
}

func next<R: Row>(_ row: R) -> R where R.Parent == Table {
    let i: Table.Index = row.offset
    return R.at(i + 1)
}
print(next(Entry(offset: 8)).offset)
