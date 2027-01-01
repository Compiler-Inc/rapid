func before<T: Marked>(_ value: T) -> String {
    return +++value
}

func after<T: Marked>(_ value: T) -> String {
    return value+++
}

func both<T: Framed>(_ value: T) -> String {
    return "\(+++value), \(value+++)"
}

func frames(_ values: [any Framed]) -> [String] {
    return values.map { both($0) }
}

func direct(_ tag: Tag) -> String {
    return "\(+++tag), \(tag+++)"
}

func repeated<T: Repeated>(_ value: T) -> String {
    return "\(+++value), \(value+++)"
}
