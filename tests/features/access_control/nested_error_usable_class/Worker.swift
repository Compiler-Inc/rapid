@usableFromInline
final class Worker {
    public enum Failure: Swift.Error {
        case bad
    }
    var value: Int
    @usableFromInline init(value: Int) { self.value = value }
    public func run() throws -> Int {
        if value < 0 { throw Failure.bad }
        return value + 1
    }
}
