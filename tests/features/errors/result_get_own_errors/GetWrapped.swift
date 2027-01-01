func value(_ result: Result<Int, Wrapped<Int>>) throws -> Int {
    return try result.get()
}
