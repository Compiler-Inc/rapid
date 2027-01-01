protocol Part {}
struct Token: Part {}
struct Box<T> {
    static func !=(a: (any Part)?, b: Self) -> Self { b }
    static func ==(a: (any Part)?, b: Self) -> Self { b }
}
extension Part {
    static func ==(a: Self, b: (any Part)?) -> Token { Token() }
}
func keep<R>(_ work: () -> R) -> R { work() }
func present(_ value: Token?) -> Bool {
    let result = keep { value != nil }
    return result
}
func inspect(_ items: [Token]) -> [Token] {
    let output = items.map { $0 == nil }
    return output
}
print(present(nil), present(Token()), inspect([Token()]).count)
