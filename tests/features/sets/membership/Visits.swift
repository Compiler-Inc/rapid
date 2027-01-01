struct Visits {
    private(set) var cities: Set<String> = []
    private(set) var repeats = 0

    mutating func visit(_ city: String) -> Bool {
        let (inserted, _) = cities.insert(city)
        if !inserted { repeats += 1 }
        return inserted
    }

    mutating func forget(_ city: String) -> String? {
        return cities.remove(city)
    }
}

func unique(_ values: [Int]) -> [Int] {
    var seen: Set<Int> = []
    var out: [Int] = []
    for value in values where !seen.contains(value) {
        seen.insert(value)
        out.append(value)
    }
    return out
}
