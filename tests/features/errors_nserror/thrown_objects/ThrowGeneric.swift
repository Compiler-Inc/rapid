func throwAny<E: Error>(_ error: E) throws -> Int {
    throw error
}

func throwWrapped(_ code: Int) throws -> Int {
    throw Wrapped(value: code)
}

func throwObject(_ object: Shared) throws -> Int {
    throw object
}
