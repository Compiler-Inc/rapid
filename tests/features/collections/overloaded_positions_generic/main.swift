struct Entry {
    let text: String
}

struct Table<T> {
    var rows: [T]
    subscript(_ name: String) -> String? { name }
    subscript(label i: Int) -> Int { i + 1 }
}

extension Table: Collection {
    var startIndex: Int { rows.startIndex }
    var endIndex: Int { rows.endIndex }
    func index(after i: Int) -> Int { i + 1 }
    subscript(_ position: Int) -> T { rows[position] }
}

let table = Table(rows: [Entry(text: "first"), Entry(text: "last")])
let keys: [Table<Entry>.Index] = Array(table.indices)
let value: Table<Entry>.Element = table[keys[1]]
print(keys, value.text)
print(table.map { $0.text }.joined(separator: ","))
print(table["name"] ?? "", table[label: 8])
