func travel(_ route: [String]) -> Visits {
    var visits = Visits()
    for city in route {
        _ = visits.visit(city)
    }
    return visits
}

func firstRepeat(_ values: [Int]) -> Int? {
    var seen = Set<Int>()
    for value in values {
        if !seen.insert(value).inserted { return value }
    }
    return nil
}

func vowels(in text: String) -> Int {
    let vowels: Set<Character> = ["a", "e", "i", "o", "u"]
    return text.filter { vowels.contains($0) }.count
}
