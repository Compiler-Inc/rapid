func countMatches<A, B>(_ left: A, _ right: B) -> Int
where A: Sequence, B: Sequence, A.Element == B.Element, A.Element: Equatable {
    var matches = 0
    for value in left {
        for other in right where other == value {
            matches += 1
        }
    }
    return matches
}

func sum<C>(_ values: C) -> Int where C: Collection, C.Element == Int {
    var total = 0
    for value in values {
        total += value
    }
    return total
}

func spread<C: Collection>(_ values: C) -> (low: C.Element, high: C.Element)? where C.Element: Comparable {
    guard var low = values.first else {
        return nil
    }
    var high = low
    for value in values {
        if value < low { low = value }
        if value > high { high = value }
    }
    return (low, high)
}
