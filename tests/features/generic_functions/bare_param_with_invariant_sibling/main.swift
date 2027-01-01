protocol Item: AnyObject, Sendable {
    var tag: Int { get }
}

final class Sink<T: Sendable>: @unchecked Sendable {
    var value: T?
    func send(_ v: T) { value = v }
}

final class ConcreteItem: Item {
    let tag: Int
    init(_ tag: Int) { self.tag = tag }

    func finish<Output: Sendable>(output: Output, sink: Sink<Output>?) {
        sink?.send(output)
    }

    func go(sink: Sink<any Item>?) {
        self.finish(output: self, sink: sink)
    }
}

let s = Sink<any Item>()
ConcreteItem(19).go(sink: s)
print(s.value?.tag ?? -1)
