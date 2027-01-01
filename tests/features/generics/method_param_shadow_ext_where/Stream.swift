enum SampleError: Error {
    case boom
}

protocol EventSource: Sendable {
    associatedtype Element: Sendable
    associatedtype Failure: Error
    func read() -> Result<Element, Failure>
}

struct Stream<Element: Sendable, Failure: Error>: EventSource {
    let outcome: Result<Element, Failure>
    func read() -> Result<Element, Failure> { outcome }
}

extension EventSource where Failure == Never {
    func mapThrowing<NewValue: Sendable, Failure: Error>(
        _ transform: @escaping @Sendable (Element) throws(Failure) -> NewValue
    ) -> Stream<NewValue, Failure> {
        switch read() {
        case .success(let value):
            do {
                return Stream(outcome: .success(try transform(value)))
            } catch {
                return Stream(outcome: .failure(error))
            }
        }
    }
}

func forward<Value: Sendable>(
    _ source: Stream<Int, Never>,
    _ input: Result<Value, any Error>
) -> Stream<Value, any Error> {
    source.mapThrowing { _ in
        try input.get()
    }
}

func checked(_ source: Stream<Int, Never>) -> Stream<Int, SampleError> {
    source.mapThrowing { value throws(SampleError) in
        if value < 0 { throw .boom }
        return value * 2
    }
}

func plain(_ source: Stream<Int, Never>) -> Stream<Int, Never> {
    source.mapThrowing { value in
        value + 1
    }
}
