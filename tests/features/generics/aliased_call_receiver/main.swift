protocol Sink {
    associatedtype Item
    func use(_ output: Item)
}
protocol Supply {
    associatedtype Item
    var current: Item { get }
}
final class Cell<Value>: Supply {
    typealias Item = Value
    init(current: Value) { self.current = current }
    let current: Item
    func send<S: Sink>(_ sink: S) where S.Item == Item {
        sink.use(current)
    }
}
extension Supply {
    func transform<T>(_ f: (Item) -> T) -> Cell<T> {
        Cell(current: f(current))
    }
    func inferred<S: Sink>(_ sink: S) where S.Item == Item? {
        self.transform { $0 }.send(sink)
        self.transform({ $0 }).send(sink)
    }
    func annotated<S: Sink>(_ sink: S) where S.Item == Item? {
        self.transform { $0 as Item? }.send(sink)
    }
}
struct Printer: Sink {
    func use(_ output: Int?) { print(output ?? 0) }
}
Cell(current: 31).inferred(Printer())
Cell(current: 37).annotated(Printer())
