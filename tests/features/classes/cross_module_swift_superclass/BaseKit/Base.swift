open class Counter {
    public var value: Int
    public var label: String
    public init(value: Int, label: String) {
        self.value = value
        self.label = label
    }
    open func describe() -> String {
        "\(label)=\(value)"
    }
}

@_fixed_layout
open class FixedNode {
    public var id: Int
    public init(id: Int) {
        self.id = id
    }
    open func code() -> Int {
        id * 10
    }
}

open class GenericBox<T> {
    public var item: T
    public init(_ item: T) {
        self.item = item
    }
    open func tag() -> String {
        "box"
    }
}

public func callCounter(_ c: Counter) -> String { c.describe() }
public func callFixed(_ n: FixedNode) -> Int { n.code() }
public func callBox<T>(_ b: GenericBox<T>) -> String { b.tag() }
