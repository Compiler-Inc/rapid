func sumClosed(_ low: Int, _ high: Int) -> Int {
    var sum = 0
    for i in low...high {
        sum += i
    }
    return sum
}

func sumHalfOpen(_ low: Int, _ high: Int) -> Int {
    var sum = 0
    for i in low..<high {
        sum += i * i
    }
    return sum
}

func power(_ base: Int, _ exponent: Int) -> Int {
    var result = 1
    for _ in 0..<exponent {
        result *= base
    }
    return result
}

func trace(from start: Int, to end: Int, by step: Int) -> String {
    var text = ""
    for i in stride(from: start, to: end, by: step) {
        text += "\(i) "
    }
    return text
}

func traceThrough(from start: Int, through end: Int, by step: Int) -> String {
    var text = ""
    for i in stride(from: start, through: end, by: step) {
        text += "\(i) "
    }
    return text
}
