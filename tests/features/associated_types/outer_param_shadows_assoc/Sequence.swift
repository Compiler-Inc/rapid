protocol StreamLike {
    associatedtype Element
    mutating func next() -> Element?
}

struct OuterAfter<Element> {
    struct Iterator: StreamLike {
        final class Holder {
            let value: Element
            init(_ value: Element) { self.value = value }
            func get() -> [Element]? { [value] }
        }
        let holder: Holder
        mutating func next() -> [Element]? { holder.get() }
    }
}

struct OuterBefore<Element> {
    struct Iterator: StreamLike {
        mutating func next() -> [Element]? { holder.get() }
        let holder: Holder
        final class Holder {
            let value: Element
            init(_ value: Element) { self.value = value }
            func get() -> [Element]? { [value] }
        }
    }
}
