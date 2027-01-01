struct Failure: Error {
    let name: String
}

func fail(_ name: String) throws -> Int {
    throw Failure(name: name)
}

func failsToTell(_ name: String) throws -> Bool {
    throw Failure(name: name)
}
