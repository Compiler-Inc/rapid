enum LookupError: Error, Equatable {
    case missing(key: String)
    case tooShort(Int)
}

func lookup(_ key: String) -> Result<Int, LookupError> {
    guard key.count > 2 else {
        return .failure(.tooShort(key.count))
    }
    switch key {
    case "width": return .success(640)
    case "height": return .success(-48)
    default: return .failure(.missing(key: key))
    }
}
