func forward<Failure: Error>(_ body: () throws(Failure) -> Int) throws(Failure) -> Int {
    return try body()
}

func forwarded(_ value: Int) throws -> Int {
    return try forward { try checked(value) }
}

func small(_ body: () throws(TooLarge) -> Int) throws(TooLarge) -> Int {
    return try forward(body)
}

func wide(_ body: () throws(Position) -> Int) throws(Position) -> Int {
    return try forward(body)
}

func never() -> Int {
    return forward { 4 }
}

struct Later<Failure: Error> {
    let body: () throws(Failure) -> Int

    func run() throws(Failure) -> Int {
        return try body()
    }
}

func later(_ value: Int) throws -> Int {
    let kept = Later<any Error>(body: { try checked(value) })
    return try kept.run()
}
