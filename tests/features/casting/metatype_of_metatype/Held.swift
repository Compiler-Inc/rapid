func held<T>(_ value: T) -> Any.Type {
    let kind = T.self
    return type(of: kind)
}

func handed<T>(_ kind: T.Type) -> Any.Type { type(of: kind) }

func heldBox<T>(_ value: T) -> Any.Type {
    let kind = Box<T>.self
    return type(of: kind)
}

func heldPair<T>(_ value: T) -> Any.Type {
    let kind = (T, Int).self
    return type(of: kind)
}

func heldList<T>(_ value: T) -> Any.Type {
    let kind = [T].self
    return type(of: kind)
}
