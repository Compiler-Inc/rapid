struct Envelope<T: Sendable & ~Copyable>: Sendable, ~Copyable {
    let code: Int
    let value: T
}
extension Envelope: Copyable where T: Copyable {}
extension Envelope where T: ~Copyable {
    var number: Int { code }
}
struct Token<T: Sendable & ~Copyable>: ~Copyable, Sendable {
    let payload: T
}
func store<T: ~Copyable & Sendable>(_ value: consuming T) -> Envelope<T> {
    Envelope(code: 5, value: value)
}
func extract<T: Sendable & ~Copyable>(_ input: consuming T) -> T {
    let e: Envelope<Token<T>> = store(Token(payload: input))
    let token = e.value
    return token.payload
}
print(extract(8))
