@resultBuilder
enum fold {
    static func buildBlock(_ item: Int) -> Int { item + 10 }
}

@resultBuilder
enum Mask {
    static func buildBlock(_ item: Int) -> Int { item + 1000 }
}

@fold func direct() -> Int { 1 }
func accepting(@fold _ make: () -> Int) -> Int { make() }
func top(@Mask _ make: () -> Int) -> Int { make() }

protocol Numbered {
    @fold func number(x: Int) -> Int
}

protocol Marked {
    @Mask static func witness() -> Int
}
