func drain(_ source: some Source) -> [Int] {
    var local = source
    var result: [Int] = []
    while let value = local.next() {
        result.append(value)
    }
    return result
}

func takeOne(_ source: inout some Source) -> String {
    guard let value = source.next() else {
        return "\(source.title) is empty"
    }
    return "\(source.title) gave \(value)"
}

func interleaved(_ first: some Source, _ second: some Source) -> [Int] {
    let left = drain(first)
    let right = drain(second)
    var result: [Int] = []
    for index in 0..<max(left.count, right.count) {
        if index < left.count { result.append(left[index]) }
        if index < right.count { result.append(right[index]) }
    }
    return result
}

func longest(_ words: some Sequence<String>) -> String {
    var best = ""
    for word in words where word.count > best.count {
        best = word
    }
    return best
}
