public enum SampleErr: Error { case fail }

public struct WrapList<Element>: Sequence {
    public var items: [Element] = []
    public init(_ elements: some Sequence<Element>) {
        self.items = Array(elements)
    }
    public init(_ elements: some Sequence<Result<Element, some Error>>) throws {
        self.items = try elements.map { try $0.get() }
    }
    public func makeIterator() -> Array<Element>.Iterator { items.makeIterator() }
}

func sameValue<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }

func checkLiteralContextCall() throws -> (Bool, Bool, Bool) {
    let a = sameValue(Array(try WrapList([Result<Int, SampleErr>.success(1)])), [1])
    let b = sameValue([1], Array(try WrapList([Result<Int, SampleErr>.success(1)])))
    let c = sameValue(Array(try WrapList([Result<Int, SampleErr>.success(2), .success(3)])), [2, 3])
    return (a, b, c)
}
