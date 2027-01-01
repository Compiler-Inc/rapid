typealias Local = ~Copyable & ~Escapable
struct Holder<Element> {
    func visit() where Element: Local {}
}
