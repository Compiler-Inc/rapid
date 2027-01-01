struct Town {
    var people: Int
    var river: String?
    var area: Double
}

func census() -> SortedTable<String, Town> {
    var table = SortedTable<String, Town>()
    table.set("weir", Town(people: 5200, river: "the slow one", area: 12.5))
    table.set("ash", Town(people: 310, river: nil, area: 3.75))
    table.set("moor", Town(people: 88, river: nil, area: 40))
    table.set("ash", Town(people: 295, river: "brook", area: 3.5))
    return table
}

func grouped<Key: Comparable, Value>(_ pairs: [(Key, Value)]) -> SortedTable<Key, [Value]> {
    var table = SortedTable<Key, [Value]>()
    for (key, value) in pairs {
        table.set(key, (table[key] ?? []) + [value])
    }
    return table
}
