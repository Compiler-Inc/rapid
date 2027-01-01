public func incMakeAndAdd(_ a: Int32, _ b: Int32) -> Int32 {
    let pair = IncPair(a: a, b: b)
    return incSecondFile(pair)
}
