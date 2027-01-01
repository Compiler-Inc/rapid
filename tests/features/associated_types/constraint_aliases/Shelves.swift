protocol Pair<First, Second> {
    associatedtype First
    associatedtype Second
    var first: First { get }
    var second: Second { get }
}

protocol Holder<Item> {
    associatedtype Item
    var item: Item { get }
}

protocol Labelled {
    var label: String { get }
}

struct Item {
    var weight = 3
}

// An alias can fix an argument, change the order, or stand for a composition.
typealias Counted<V> = Pair<Int, V>
typealias Turned<A, B> = Pair<B, A>
typealias CountedLists<V> = Counted<[V]>
typealias IntHolder = Holder<Int>
typealias ItemHolder = Holder<Item>
typealias LabelledPair<A, B> = Pair<A, B> & Labelled

struct Both<A, B>: Pair, Labelled {
    var first: A
    var second: B
    var label: String { return "both" }
}

struct Crate<I>: Holder {
    var item: I
}

struct Shelf<Content: IntHolder> {
    var content: Content
    var next: Int { return content.item + 1 }
}

protocol Room {
    associatedtype Inside: IntHolder
    var inside: Inside { get }
}

struct Cellar: Room {
    var inside = Crate(item: 7)
}
