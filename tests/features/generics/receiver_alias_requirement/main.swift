protocol Sink {
    associatedtype Item
    func take(_ value: Item) -> Int
}
struct Box<T> {
    typealias Item = T
    let value: T
    func pass<S: Sink>(_ sink: S) -> Int where S.Item == Item {
        sink.take(value)
    }
}
protocol Source {
    associatedtype Item
    var value: Item { get }
}
extension Source {
    func send<S: Sink>(_ sink: S) -> Int where S.Item == Item? {
        Box<Item?>(value: value).pass(sink)
    }
}
struct Number: Source {
    let value: Int
}
struct Listener: Sink {
    func take(_ value: Int?) -> Int { value ?? -1 }
}
print(Number(value: 42).send(Listener()))
