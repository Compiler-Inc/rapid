func packCount<each T>(_ values: repeat each T) -> Int {
    var count = 0
    repeat (count += 1, _ = each values)
    return count
}

func countMetatypes<each T>(_ values: repeat each T) -> Int {
    _ = (repeat each values)
    return packCount(repeat (each T).self)
}
