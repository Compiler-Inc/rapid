struct StopError: Error {
    let at: Int
}

func collect(_ count: Int, _ make: (Int) throws -> Int) rethrows -> [Int] {
    var out: [Int] = []
    for i in 0..<count {
        out.append(try make(i))
    }
    return out
}

func twice(_ body: () throws -> Void) rethrows {
    try body()
    try body()
}
