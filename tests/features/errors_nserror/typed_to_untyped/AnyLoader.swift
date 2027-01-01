struct AnyLoader<Failure: Error>: Loads {
    let error: Failure
    func load() throws(Failure) -> Int { throw error }
}
