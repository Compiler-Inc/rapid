enum Box<T> {
    @resultBuilder enum Fold {
        static func buildBlock(_ value: T) -> Int { 42 }
    }
}

@Box<Int, String>.Fold func tooMany() -> Int { 1 }
