@resultBuilder enum Fold<T> {
    static func buildBlock(_ value: T) -> T { value }
}

@Fold func missing() -> Int { 1 }
