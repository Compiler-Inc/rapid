class Base<T> {
    @resultBuilder enum Fold {
        static func buildBlock(_ value: T) -> Int { 42 }
    }
}

class Derived: Base<Int> {
    static func render(@Fold _ make: () -> Int) -> Int { make() }
}

func wrongInput() -> Int {
    Derived.render { "wrong" }
}
