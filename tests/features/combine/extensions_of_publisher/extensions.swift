import Combine

/// Passes every second value on.
struct EverySecond<Source: Publisher>: Publisher where Source.Failure == Never {
    typealias Output = Source.Output
    typealias Failure = Never

    let source: Source

    func receive<S: Subscriber>(subscriber: S) where S.Input == Output, S.Failure == Never {
        source.scan((0, nil)) { ($0.0 + 1, $1) as (Int, Output?) }
            .filter { $0.0 % 2 == 0 }
            .compactMap { $0.1 }
            .receive(subscriber: subscriber)
    }
}

extension Publisher where Failure == Never {
    func everySecond() -> AnyPublisher<Output, Never> {
        EverySecond(source: self).eraseToAnyPublisher()
    }

    func everyFourth() -> EverySecond<EverySecond<Self>> {
        let halved = EverySecond(source: self)
        return EverySecond(source: halved)
    }

    func ticks() -> Publishers.Map<Self, Void> {
        map { _ in () }
    }
}

extension Publisher {
    func described() -> Publishers.Map<Self, String> {
        self.map { (value: Output) -> String in "<\(value)>" }
    }

    func paired() -> AnyPublisher<(Output, Output), Failure> {
        map { (value: Output) in (value, value) }.eraseToAnyPublisher()
    }
}

/// A type of this module with the name of an associated type.
struct Output {
    var name = "own"
}
