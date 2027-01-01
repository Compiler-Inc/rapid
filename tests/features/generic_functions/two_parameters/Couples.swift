func swapped<A, B>(_ first: A, _ second: B) -> (B, A) {
    return (second, first)
}

func joined<A, B>(_ left: [A], _ right: [B]) -> [(A, B)] {
    var result: [(A, B)] = []
    let count = left.count < right.count ? left.count : right.count
    for index in 0..<count {
        result.append((left[index], right[index]))
    }
    return result
}

func replaced<Old, New>(_ values: [Old], with value: New) -> [New] {
    var result: [New] = []
    for _ in values {
        result.append(value)
    }
    return result
}
