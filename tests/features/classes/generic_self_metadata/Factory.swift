func build<T>(_ make: () -> T) -> T { make() }

class Base {
    required init() {}
    static func make() -> Self {
        build { Self() }
    }
}

final class Derived: Base {}
