enum Outcome<T> { case element(T), done }
struct Box<T> {
    typealias Event = Outcome<T>
    let value: Int
}
struct Source {
    func make<T>(_ body: () throws -> T) -> Box<T> { Box(value: 1) }
    func make<T>(event: () throws -> Box<T>.Event) -> Box<T> { Box(value: 2) }
}
extension Sequence {
    func build() -> Box<Element> {
        var iter = makeIterator()
        return Source().make {
            let next = iter.next()
            if let next = next { return .element(next) }
            else { return .done }
        }
    }
}
print([1].build().value)
