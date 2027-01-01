typealias Borrowed = ~Escapable
struct Outer<T> {
    func see() where T: Borrowed {}
}
