import Combine

struct Lost: Error {}

final class Net {
    let online = CurrentValueSubject<Bool, Never>(true)
    var changes: some Publisher<Bool, Never> { online.removeDuplicates() }
}

final class Loader {
    let net: Net?
    init(_ net: Net?) { self.net = net }

    var reconnects: some Publisher<Void, Never> {
        (net?.changes.eraseToAnyPublisher() ?? Empty().eraseToAnyPublisher())
            .dropFirst().filter { $0 }.map { _ in () }
    }

    var count: AnyPublisher<Int, Never> {
        guard let net else { return Empty().eraseToAnyPublisher() }
        return net.online.map { $0 ? 1 : 0 }.eraseToAnyPublisher()
    }

    func load(_ id: Int) -> AnyPublisher<Int?, any Error> {
        if id < 0 { return Fail(error: Lost()).eraseToAnyPublisher() }
        return Just(id).setFailureType(to: (any Error).self).map { $0 }.eraseToAnyPublisher()
    }

    var none: AnyPublisher<[Int], Never> { Just([]).eraseToAnyPublisher() }
    var maybe: AnyPublisher<Int?, Never> { Just(4).eraseToAnyPublisher() }
}
