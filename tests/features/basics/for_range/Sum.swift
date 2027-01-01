func sumOfSquares(upTo n: Int) -> Int {
    var total = 0
    for i in 1...n {
        total += i * i
    }
    return total
}

func triangle(below n: Int) -> Int {
    var total = 0
    for i in 0..<n {
        total += i
    }
    return total
}
