func warmths() -> [Int] {
    var result: [Int] = []
    for season in Season.allCases {
        result.append(season.warmth)
    }
    return result
}

func following(_ season: Season) -> Season {
    let all = Season.allCases
    let index = all.firstIndex(of: season) ?? 0
    return all[(index + 1) % all.count]
}

func caseCount<E: CaseIterable>(_ type: E.Type) -> Int {
    return type.allCases.count
}
