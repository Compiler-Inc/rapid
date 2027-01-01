import Combine
import Foundation

public extension Publisher where Failure == Never, Output: Sendable {
    func latestPerTurn() -> AnyPublisher<Output, Never> {
        Latest(source: self).eraseToAnyPublisher()
    }
}

private struct Latest<Source: Publisher>: Publisher where Source.Failure == Never, Source.Output: Sendable {
    typealias Output = Source.Output
    typealias Failure = Never

    let source: Source

    func receive<S: Subscriber>(subscriber: S) where S.Input == Output, S.Failure == Never {
        source.subscribe(Pipe(sinkEnd: subscriber))
    }

    private final class Pipe<End: Subscriber>: Subscriber, Subscription, @unchecked Sendable
        where End.Input == Output, End.Failure == Never {
        typealias Input = Output
        typealias Failure = Never

        private let lock = NSLock()
        private var end: End?
        private var above: Subscription?
        private var held: Output?
        private var wanted = Subscribers.Demand.none
        private var isPlanned = false

        init(sinkEnd: End) {
            end = sinkEnd
        }

        func receive(subscription: Subscription) {
            lock.withLock { above = subscription }
            end?.receive(subscription: self)
            subscription.request(.unlimited)
        }

        func receive(_ input: Output) -> Subscribers.Demand {
            let now: Bool = lock.withLock {
                held = input
                return planIfDue()
            }
            if now {
                DispatchQueue.main.async { self.pass() }
            }
            return .none
        }

        func receive(completion: Subscribers.Completion<Never>) {
            let end: End? = lock.withLock { self.end }
            end?.receive(completion: completion)
        }

        func request(_ demand: Subscribers.Demand) {
            let now: Bool = lock.withLock {
                self.wanted += demand
                return planIfDue()
            }
            if now {
                DispatchQueue.main.async { self.pass() }
            }
        }

        func cancel() {
            let subscription: Subscription? = lock.withLock {
                let current = above
                above = nil
                end = nil
                held = nil
                return current
            }
            subscription?.cancel()
        }

        private func planIfDue() -> Bool {
            guard !isPlanned, held != nil, wanted > 0 else { return false }
            isPlanned = true
            return true
        }

        private func pass() {
            let (value, end): (Output?, End?) = lock.withLock {
                isPlanned = false
                guard wanted > 0, let value = held else { return (nil, nil) }
                held = nil
                wanted -= 1
                return (value, self.end)
            }
            guard let value, let end else { return }
            let more = end.receive(value)
            guard more > 0 else { return }
            let now: Bool = lock.withLock {
                self.wanted += more
                return planIfDue()
            }
            if now {
                DispatchQueue.main.async { self.pass() }
            }
        }
    }
}
