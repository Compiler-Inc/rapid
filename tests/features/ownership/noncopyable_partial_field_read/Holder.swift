public struct Part: ~Copyable {
    public var items: [Int]
    public init(_ items: [Int]) { self.items = items }
    public consuming func take() -> [Int] { items }
}

public final class Sink {
    public func combine(_ count: Int) -> Int { count + 100 }
}

public struct Holder: ~Copyable {
    public var part: Part
    public let sink: Sink
    public init(_ items: [Int]) {
        self.part = Part(items)
        self.sink = Sink()
    }
    public consuming func finish() -> Int {
        let taken = part.take()
        return sink.combine(taken.count)
    }
}
