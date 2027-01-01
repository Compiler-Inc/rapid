func maybe(_ wanted: Bool) -> Step? {
    let one: Step = { $0 + 1 }
    return wanted ? one : nil
}

func run(_ steps: [Step], from start: Int) -> [Int] {
    var value = start
    return steps.map { step in
        value = step(value)
        return value
    }
}
