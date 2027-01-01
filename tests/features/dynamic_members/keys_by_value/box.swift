@dynamicMemberLookup enum Look {
    subscript<T: Key>(dynamicMember path: KeyPath<Scopes.One, T>) -> T { self[T.self] }
    subscript<T: Key>(dynamicMember path: KeyPath<Scopes.Two, T>) -> T { self[T.self] }
    subscript<T: Key>(_ type: T.Type) -> T { fatalError("only its type is used") }
}

@dynamicMemberLookup struct Box {
    private(set) var held: [String: Any] = [:]
    subscript<K: Key>(dynamicMember path: KeyPath<Look, K>) -> K.Value? {
        get { held[K.name] as? K.Value }
        set { held[K.name] = newValue }
    }
}
