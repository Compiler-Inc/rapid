/* What an extension, a member or its signature says about Self holds in the body. */

protocol Counted {
    associatedtype Item
    var item: Item { get }
}

struct Box<Value: Sendable>: Sendable {
    let value: Value
}

struct Wrapped<Up: AsyncSequence & Sendable>: Sendable where Up.Element == Int {
    let up: Up
    init(up: Up) { self.up = up }
}

extension AsyncSequence where Element == Int, Self: Sendable {
    func wrapped() -> Wrapped<Self> { .init(up: self) }
    func again() -> Wrapped<Self> { Wrapped(up: self) }
}

extension Counted {
    func boxed() -> Box<Self> where Self: Sendable {
        let make = { Box(value: self) }
        return make()
    }
    /* The signature of a member with parameters or a clause of its own says it. */
    func generic<Key>(_ key: Key) -> Box<Self> { Box(value: self) }
    func clause() -> Box<Self> where Item == Int { Box(value: self) }
    func equal() -> Box<Item> where Item: Equatable { Box(value: item) }
    func list<Key>(_ key: Key) -> [Box<Self>?] { [Box(value: self), nil] }
    func pass<Key>(_ key: Key, _ body: (Box<Self>) -> Void) { body(Box(value: self)) }
}

extension Counted where Self: Sendable, Item == Int {
    func later() async -> Int { await Task.detached { self.item + 1 }.value }
}

protocol Sent: Counted, Sendable {}

extension Sent {
    func sent() -> Box<Self> { Box(value: self) }
}

struct Holder<Value> {
    let value: Value
    func generic<Key>(_ key: Key) -> Box<Value> { Box(value: value) }
    func clause() -> Box<Value> where Value: Equatable { Box(value: value) }
}

struct Five: Sent {
    let item = 5
}

struct Three: AsyncSequence, Sendable {
    struct AsyncIterator: AsyncIteratorProtocol {
        var at = 0
        mutating func next() async -> Int? {
            at += 1
            return at < 4 ? at : nil
        }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator() }
}

func report() async {
    var sum = 0
    for await each in Three().wrapped().up { sum += each }
    for await each in Three().again().up { sum += each * 10 }
    print("sum", sum)

    let five = Five()
    print("boxed", five.boxed().value.item, five.generic("key").value.item, five.clause().value.item, five.equal().value)
    print("list", five.list(1).count, five.sent().value.item)
    five.pass(true) { print("pass", $0.value.item) }
    print("later", await five.later())
    print("holder", Holder(value: "text").generic(1).value, Holder(value: 8).clause().value)
}
