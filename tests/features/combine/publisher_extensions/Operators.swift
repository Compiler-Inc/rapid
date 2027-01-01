import Combine

extension Publisher {
    func only(_ test: @escaping (Output) -> Bool) -> Publishers.Filter<Self> { filter(test) }
    func erased() -> AnyPublisher<Output, Failure> { eraseToAnyPublisher() }
    func doubled() -> AnyPublisher<(Output, Output), Failure> { map { ($0, $0) }.eraseToAnyPublisher() }
    func beside<Other: Publisher>(_ other: Other) -> Publishers.CombineLatest<Self, Other> where Other.Failure == Failure {
        combineLatest(other)
    }
}

extension Publisher where Failure == Never {
    func write<Target: AnyObject>(to target: Target, _ body: @escaping (Target, Output) -> Void) -> AnyCancellable {
        sink { value in body(target, value) }
    }
}
