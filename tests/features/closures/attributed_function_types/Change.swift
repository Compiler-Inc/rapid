func change(_ work: (inout Int) -> Void, _ start: Int) -> Int {
    var value = start
    work(&value)
    return value
}
