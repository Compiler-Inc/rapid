func missing(_ workers: [Worker]) -> [String] {
    let needed = Set(Skill.allCases)
    return sortedNames(needed.subtracting(together(workers)))
}

func onlyOne(_ a: Worker, _ b: Worker) -> [String] {
    return sortedNames(a.skills.symmetricDifference(b.skills))
}

func relation(_ a: Set<Int>, _ b: Set<Int>) -> String {
    if a == b { return "equal" }
    if a.isSubset(of: b) { return "inside" }
    if a.isSuperset(of: b) { return "around" }
    if a.isDisjoint(with: b) { return "apart" }
    return "overlap \(a.intersection(b).sorted())"
}
