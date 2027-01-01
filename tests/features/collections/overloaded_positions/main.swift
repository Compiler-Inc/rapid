struct Entry {
    let number: Int
}

struct Table<Key> {
    let rows: [Entry]

    subscript(_ key: Key) -> Bool { true }
    subscript(_ name: String) -> String? { name.isEmpty ? nil : name }
}

extension Table: Sequence {
    func makeIterator() -> IndexingIterator<[Entry]> { rows.makeIterator() }
}

extension Table: Collection {
    var startIndex: Int { rows.startIndex }
    var endIndex: Int { rows.endIndex }
    subscript(position: Int) -> Entry { rows[position] }
    func index(after i: Int) -> Int { rows.index(after: i) }
}

func numbers<K>(_ table: Table<K>) -> [Int] {
    table.map { $0.number + 2 }
}

let table = Table<Bool>(rows: [Entry(number: 3), Entry(number: 8)])
for row in table where row.number > 4 {
    print(row.number)
}
print(numbers(table))
print(table[0].number, table["name"] ?? "-")
