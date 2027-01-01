struct Visit: Equatable {
    var badge: Badge
    var hour: Int
}

func distinct<Value: Hashable>(_ values: [Value]) -> [Value] {
    var seen = Set<Value>()
    var result: [Value] = []
    for value in values where seen.insert(value).inserted {
        result.append(value)
    }
    return result
}

func distinctNames(_ contacts: [Contact]) -> [String] {
    return distinct(contacts).map { $0.name }
}

func sameVisit(_ a: Visit, _ b: Visit) -> Bool {
    return a == b
}
