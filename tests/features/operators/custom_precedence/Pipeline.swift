precedencegroup JoinPrecedence {
    higherThan: AdditionPrecedence
    associativity: left
}

precedencegroup PowerPrecedence {
    higherThan: MultiplicationPrecedence
    associativity: right
}

infix operator <+> : JoinPrecedence
infix operator ** : PowerPrecedence

func <+> (left: Int, right: Int) -> Int {
    return left * 10 + right
}

func ** (base: Int, exponent: Int) -> Int {
    var result = 1
    for _ in 0..<exponent {
        result *= base
    }
    return result
}
