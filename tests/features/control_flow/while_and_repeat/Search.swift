func smallestMultiple(of a: Int, and b: Int) -> Int {
    return a / gcd(a, b) * b
}

func longestCollatz(below limit: Int) -> Int {
    var best = 1
    var bestSteps = 0
    var n = 1
    while n < limit {
        let steps = collatzSteps(n)
        if steps > bestSteps {
            bestSteps = steps
            best = n
        }
        n += 1
    }
    return best
}

func squareRoot(_ value: Double) -> Double {
    var guess = value
    var rounds = 0
    repeat {
        guess = (guess + value / guess) / 2
        rounds += 1
    } while rounds < 30
    return guess
}

func countdown(from start: Int) -> String {
    var text = ""
    var n = start
    while true {
        if n < 0 { break }
        text += "\(n);"
        n -= 3
    }
    return text
}
