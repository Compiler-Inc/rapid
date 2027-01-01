func value(_ result: Result<Int, Small>) throws -> Int {
    return try result.get()
}
