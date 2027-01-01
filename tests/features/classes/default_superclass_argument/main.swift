class Root {}
final class Leaf: Root {}
struct Token<T> {
    init(_ name: String) {}
}
class Wrapper {
    init<T: Root>(_ token: Token<T>) { print(T.self) }
    convenience init(_ text: String) { self.init(Token(text)) }
}
_ = Wrapper("x")
_ = Wrapper(Token<Leaf>("y"))
