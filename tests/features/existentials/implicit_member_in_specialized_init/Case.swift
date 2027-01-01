protocol Node: AnyObject, Sendable {
    var tag: Int { get }
}

final class Wrapper<In: Sendable, Out: Sendable> {
    enum Mode {
        case transform(@Sendable (In) -> Out)
    }
    let mode: Mode
    init(mode: Mode) { self.mode = mode }
    func call(_ value: In) -> Out {
        switch mode {
        case let .transform(fn): return fn(value)
        }
    }
}

extension Node {
    func wrap<R: Sendable>(fn: @Sendable @escaping (any Node) -> R) -> Wrapper<any Node, R> {
        let w = Wrapper<any Node, R>(mode: .transform(fn))
        return w
    }
}

final class Item: Node {
    let tag: Int
    init(tag: Int) { self.tag = tag }
}

func run() {
    let item = Item(tag: 5)
    let w = item.wrap { $0.tag + 10 }
    print(w.call(item))
}
