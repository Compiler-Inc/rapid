enum Bad: Error {
    case none
    case count(Int)
}

func throwCase(_ count: Int) throws -> Int {
    if count > 0 { throw Bad.count(count) }
    return count
}

func laterCase(_ count: Int) async throws -> Int {
    if count > 0 { throw Bad.count(count) }
    return count
}
