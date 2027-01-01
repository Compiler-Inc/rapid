func loud(_ value: Int) -> Int {
    print("computed \(value)")
    return value
}

func pick(_ values: [Int?]) -> [Int] {
    var result: [Int] = []
    for value in values {
        let filled = either(value, or: loud(result.count + 70))
        result.append(filled)
    }
    return result
}

func deferred(_ name: String, _ size: Int) -> Deferred {
    return Deferred(name + " \(loud(size * 2))")
}
