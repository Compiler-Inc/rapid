public protocol Source {
    associatedtype Payload
    func load() -> Payload
}
public protocol Tagged: Source {}

public class Bucket<V: Equatable>: Source {
    public typealias Payload = V
    let value: V
    public init(_ value: V) { self.value = value }
    public func load() -> V { value }
}
public final class Single: Bucket<Int>, Tagged {}
public final class Batch<V: Equatable>: Bucket<[V]> {}
extension Batch: Tagged {}
