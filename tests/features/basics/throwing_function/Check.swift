enum CheckError: Error {
    case tooLow
    case tooHigh
}

func checked(_ n: Int) throws -> Int {
    if n < 10 {
        throw CheckError.tooLow
    }
    if n > 20 {
        throw CheckError.tooHigh
    }
    return n
}
