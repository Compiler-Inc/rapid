struct Payload: Equatable {
    var value: String
}

protocol Alpha {
    associatedtype Item
    func take(_ x: Int) -> Item
}
extension Alpha {
    func take(_ x: Int) -> Item { fatalError() }
}
protocol Beta {}
typealias Combined = Alpha & Beta

final class DefaultHolder<Item, Out>: Combined {
    enum Mode {
        case sync((Item) -> Out)
    }
    let mode: Mode
    init(_ mode: Mode) { self.mode = mode }
    func run() -> Out {
        let u = self.take(1)
        switch mode {
        case .sync(let f): return f(u)
        }
    }
}

final class Holder<Item, Out>: Combined {
    enum Mode {
        case sync((Item) -> Out)
    }
    let item: Item
    let mode: Mode
    init(_ item: Item, _ mode: Mode) {
        self.item = item
        self.mode = mode
    }
    func take(_ x: Int) -> Item { item }
    func run() -> Out {
        let u = self.take(1)
        switch mode {
        case .sync(let f): return f(u)
        }
    }
}

struct Pair<V: Equatable & Codable, W: Equatable>: Equatable {}
typealias IntPair<V: Equatable & Codable> = Pair<V, Int>

struct Box<Value> {
    let value: Value
}
typealias Wrapper = Box
extension Wrapper {
    func wrap<T>(_ other: T) -> Wrapper<T> {
        Wrapper<T>(value: other)
    }
}

let p = Payload(value: "ok")
let p2 = Payload("x", doubled: true)
let h2 = Holder<Int, Int>(7, .sync { $0 * 2 })
let ip = IntPair<String>()
let w = Wrapper(value: 1).wrap("hi")
print(p.value, p2.value, h2.run(), ip == IntPair<String>(), w.value)
