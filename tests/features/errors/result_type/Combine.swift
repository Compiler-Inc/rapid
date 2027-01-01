func show(_ result: Result<Int, LookupError>) -> String {
    switch result {
    case .success(let value):
        return "ok \(value)"
    case .failure(.missing(let key)):
        return "missing \(key)"
    case .failure(.tooShort(let count)):
        return "too short \(count)"
    }
}

func area(_ a: String, _ b: String) throws -> Int {
    let width = try lookup(a).get()
    let height = try lookup(b).get()
    return width * height
}

func half(_ key: String) -> Result<Double, LookupError> {
    return lookup(key).map { Double($0) / 2.5 }
}

func captured(_ a: String, _ b: String) -> Result<Int, any Error> {
    return Result { try area(a, b) }
}
