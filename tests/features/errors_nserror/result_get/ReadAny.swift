func read(any result: Result<Int, any Error>) throws -> Int {
    return try result.get()
}

func read<E: Error>(generic result: Result<Int, E>) throws -> Int {
    return try result.get()
}
