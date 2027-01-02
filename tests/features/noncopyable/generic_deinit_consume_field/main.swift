final class Counter {
    var releases = 0
}
struct Slot<Value: ~Copyable>: ~Copyable {
    private struct Inner: ~Copyable {
        var value: Value
    }
    private let counter: Counter
    private let inner: Inner
    init(_ value: consuming Value, counter: Counter) {
        self.counter = counter
        self.inner = Inner(value: value)
    }
    deinit {
        let s = consume inner
        _ = consume s
        counter.releases += 1
    }
}
final class Payload {
    let tag: Int
    init(_ tag: Int) { self.tag = tag }
}
let c = Counter()
do {
    let slot = Slot(Payload(42), counter: c)
    _ = consume slot
}
print(c.releases)
