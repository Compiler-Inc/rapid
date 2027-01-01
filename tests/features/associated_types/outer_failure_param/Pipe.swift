struct SampleError: Error {
    let code: Int
}

struct AltError: Error {
    let tag: String
}

struct Payload<E, F: Error>: Sendable where E: Sendable {
    let item: E?
    let failure: F?
}

final class Pipe<Element: Sendable, Failure: Error>: AsyncSequence, Sendable {
    typealias Element = Element
    typealias AsyncIterator = Iterator

    let payload: Payload<Element, Failure>

    init(payload: Payload<Element, Failure>) {
        self.payload = payload
    }

    func makeAsyncIterator() -> Iterator {
        Iterator(payload: payload)
    }

    struct Iterator: AsyncIteratorProtocol {
        let payload: Payload<Element, Failure>

        mutating func next() async throws -> Element? {
            if let item = payload.item { return item }
            return nil
        }

        @available(macOS 15.0, *)
        func witnessType() -> Self.Failure.Type {
            Self.Failure.self
        }
    }
}

struct Wrapper<Failure: Error> {
    struct Seq: AsyncSequence {
        let payload: Payload<Int, Failure>

        func makeAsyncIterator() -> Iter {
            Iter()
        }

        struct Iter: AsyncIteratorProtocol {
            mutating func next() async throws -> Int? { nil }
        }
    }

    struct ExplicitIter: AsyncIteratorProtocol {
        typealias Failure = AltError
        let error: Failure

        mutating func next() async throws(AltError) -> Int? {
            throw error
        }
    }
}

struct AliasScope {
    typealias Failure = SampleError

    struct Iter: AsyncIteratorProtocol {
        let held: Failure

        mutating func next() async throws -> Int? { nil }
    }
}

struct PlainIter: AsyncIteratorProtocol {
    mutating func next() async throws -> Int? { nil }

    @available(macOS 15.0, *)
    func witnessName(_ err: Failure) -> String {
        "\(err)"
    }
}
