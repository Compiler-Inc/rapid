func largest(_ slice: ArraySlice<Int>) -> Int {
    if slice.count == 1 { return slice[slice.startIndex] }
    let split = slice.startIndex + slice.count / 2
    let left = largest(slice[..<split])
    let right = largest(slice[split...])
    return left > right ? left : right
}

func bounds(_ values: [Int]) -> String {
    let part = middle(values)
    return "\(part.startIndex) \(part.endIndex) \(part.count) \(sum(part))"
}

func replaced(_ values: [Int]) -> [Int] {
    var out = values
    out[1...2] = [500, 600, 700]
    var part = out[2...]
    part[2] = -1
    return out + Array(part.dropFirst().prefix(2)) + Array(out.suffix(1))
}
