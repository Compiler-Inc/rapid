public class Root {
    public init() {}
}

public class Container<Item>: Root {
    public override init() { super.init() }
    func capacity() -> Int { 0 }
}

private class Buffer<Item>: Container<Item> {}

private class FixedBuffer<Item>: Buffer<Item> {
    let limit: Int

    init(limit: Int) {
        self.limit = limit
        super.init()
    }
}

private final class Page<Item>: FixedBuffer<Item> {
    init() { super.init(limit: 17) }
    override func capacity() -> Int { limit }
}

private final class Empty<Item>: Buffer<Item> {
    override init() { super.init() }
}

print(Page<Int>().capacity(), Empty<Int>().capacity())
