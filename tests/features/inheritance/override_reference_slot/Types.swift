public class Item {
    public let value: Int
    public init(_ value: Int) { self.value = value }
}

open class Parent<T> {
    public init() {}
    open func read(_ item: T) -> Int { 1 }
    open func pair(_ item: T, _ n: Int) -> Int { n }
    open func make() -> T? { nil }
}

open class Child: Parent<Item> {
    open override func read(_ item: Item?) -> Int { item?.value ?? 2 }
    open override func pair(_ item: Item?, _ n: Int?) -> Int { (item?.value ?? 3) + (n ?? 4) }
    open override func make() -> Item { Item(5) }
}
