func value(_ result: Result<Int, Fault>) throws -> Int {
    return try result.get()
}
