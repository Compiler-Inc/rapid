struct Pipe<T> {
    let value: T
    func then<U>(_ f: (T) -> Pipe<U>) -> Pipe<U> { f(value) }
}

protocol Endpoint {
    var id: Int { get }
}

final class ConcreteEndpoint: Endpoint {
    let id: Int
    init(_ id: Int) { self.id = id }
}

final class Builder {
    private var handler: (Endpoint) -> Pipe<Int> {
        { ep in Pipe(value: ep.id) }
    }
    func handler(_ fn: @escaping (Endpoint) -> Pipe<Int>) -> Self { self }
    func run<R>(ep: ConcreteEndpoint, handler: @escaping (Endpoint) -> Pipe<R>) -> Pipe<R> {
        let handler = { e in
            return self.handler(e).then { _ in handler(e) }
        }
        func execute() -> Pipe<R> {
            return handler(ep)
        }
        return execute()
    }
}

print(Builder().run(ep: ConcreteEndpoint(5)) { Pipe(value: $0.id * 10) }.value)
