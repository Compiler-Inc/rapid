func value(_ result: Result<Int, Shared>) throws -> Int {
    return try result.get()
}
