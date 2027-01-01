struct Polynomial {
    var factors: [Double]

    func callAsFunction(_ x: Double) -> Double {
        var sum = 0.0
        for factor in factors.reversed() {
            sum = sum * x + factor
        }
        return sum
    }

    func callAsFunction(from low: Int, to high: Int) -> [Double] {
        return (low...high).map { callAsFunction(Double($0)) }
    }
}

struct Dice {
    var seed: Int

    mutating func callAsFunction() -> Int {
        seed = (seed * 17 + 5) % 101
        return seed % 6 + 1
    }
}
