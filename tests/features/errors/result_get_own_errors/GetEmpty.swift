func value(_ result: Result<Int, Empty>) throws -> Int {
    return try result.get()
}
