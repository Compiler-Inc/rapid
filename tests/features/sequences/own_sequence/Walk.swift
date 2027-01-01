func text(_ countdown: Countdown) -> String {
    var out = ""
    for n in countdown {
        out += "\(n) "
    }
    return out
}

func evenFibonacciSum(_ limit: Int) -> Int {
    var sum = 0
    for n in Fibonacci(limit: limit) where n % 2 == 0 {
        sum += n
    }
    return sum
}

func manual(_ limit: Int) -> [Int] {
    var iterator = Fibonacci(limit: limit).makeIterator()
    var out: [Int] = []
    while let a = iterator.next(), let b = iterator.next() {
        out.append(a * 1000 + b)
    }
    return out
}

func standard(_ sequence: Fibonacci) -> String {
    let squares = sequence.map { $0 * $0 }
    let big = sequence.first { $0 > 10 } ?? -1
    return "\(squares) \(big) \(sequence.contains(21)) \(sequence.max() ?? -1)"
}
