protocol Source {
    associatedtype Key: Hashable
    func name() -> String
}

protocol Reader {
    associatedtype Store: Source
    associatedtype ID: Hashable where ID == Store.Key
}

struct Table: Source {
    typealias Key = Int
    @_implements(Source, name())
    func title() -> String { "table" }
}

struct Row<T: Reader>: Codable where T.Store == Table {
    let count: Int
}

struct Input: Reader {
    typealias Store = Table
    typealias ID = Int
}

func read<S: Source>(_ source: S) -> String { source.name() }
print(read(Table()), Row<Input>(count: 42).count)
