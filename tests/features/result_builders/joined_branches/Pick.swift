class Tool { var name: String { "tool" } }
class Saw: Tool { override var name: String { "saw" } }
class Axe: Tool { override var name: String { "axe" } }

// Every method gives back what it gets, so the branches have different types.
@resultBuilder
enum pick {
    static func buildBlock<T>(_ part: T) -> T { part }
    static func buildEither<T>(first part: T) -> T { part }
    static func buildEither<T>(second part: T) -> T { part }
}

@pick func tool(_ sharp: Bool) -> Tool { if sharp { Saw() } else { Axe() } }

func made(@pick _ make: () -> Tool) -> String { make().name }

enum Space {
    @resultBuilder enum Lines {
        static func buildBlock(_ parts: String...) -> String { "<" + parts.joined(separator: ",") + ">" }
    }
    @resultBuilder enum sums {
        static func buildExpression(_ value: Never) -> Int {}
        static func buildExpression(_ value: Int) -> Int { value }
        static func buildBlock(_ parts: Int...) -> Int { parts.reduce(0, +) }
    }
}

struct Page {
    @Space.Lines var empty: String { }
    @Space.Lines var full: String { get { "a"; "b" } }
    @Space.Lines subscript(row: Int) -> String { }
    @Space.sums func total() -> Int { 1; 2; 4 }
}
