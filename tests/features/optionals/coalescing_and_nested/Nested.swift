func entry(at index: Int, in settings: Settings) -> Int?? {
    if index < settings.overrides.count {
        return .some(settings.overrides[index])
    }
    return nil
}

func explain(_ value: Int??) -> String {
    switch value {
    case .none:
        return "no entry"
    case .some(.none):
        return "empty entry"
    case .some(.some(let number)):
        return "entry \(number)"
    }
}

func flatten(_ value: Int??) -> Int? {
    return value ?? nil
}
