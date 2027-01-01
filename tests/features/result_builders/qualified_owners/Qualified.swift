enum Box<T> {
    @resultBuilder enum Reduce {
        static func buildBlock(_ n: T) -> String { "box \(n)" }
        static func buildBlock() -> String { String(describing: T.self) }
    }
    static func render(@Reduce _ make: () -> String) -> String { make() }
}

@Box<Int>.Reduce func boxed() -> String { 7 }
func pack(@Box<String>.Reduce _ make: () -> String) -> String { make() }
func packed() -> String { pack { "eight" } }
func empty() { print(Box<Int>.render { }, Box<String>.render { }) }

@resultBuilder enum Reduce<U> {
    static func buildBlock(_ n: U) -> String { "outer \(n)" }
}

enum Container {
    @resultBuilder enum Reduce<U> {
        static func buildBlock(_ n: U) -> String { "inner \(n)" }
    }
    static func apply<T>(@Reduce<T> _ make: () -> String, _: T.Type) -> String { make() }
}

@Container.Reduce<Int> func concrete() -> String { 9 }
func parameter() -> String { Container.apply({ 10 }, Int.self) }

@resultBuilder enum Elements<T> {
    static func buildBlock(_ x: T) -> [T] { [x] }
}

func lift<T>(@Elements<T> _ make: () -> [T]) -> [T] { make() }
func several() { print(lift { 11 }, lift { "twelve" }) }

func local() -> Int {
    @resultBuilder enum B { static func buildBlock(_ x: Int) -> Int { x + 100 } }
    func read(@B _ f: () -> Int) -> Int { f() }
    func inner() -> Int {
        @resultBuilder enum B { static func buildBlock(_ x: Int) -> Int { x + 1000 } }
        return read { 13 }
    }
    return inner()
}
