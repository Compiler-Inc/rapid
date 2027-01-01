func multiples(of n: Int, count: Int) -> [Int] {
    var list: [Int] = []
    for i in 1...count {
        list.append(n * i)
    }
    return list
}
