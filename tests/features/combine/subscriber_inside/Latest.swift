import Combine
import Foundation

/// Gives on the last value of a burst, one at a time, as the subscriber asks for them.
struct Latest<Upstream: Publisher>: Publisher where Upstream.Failure == Never, Upstream.Output: Sendable {
    typealias Output = Upstream.Output
    typealias Failure = Never

    let upstream: Upstream

    func receive<S: Subscriber>(subscriber: S) where S.Input == Output, S.Failure == Never {
        upstream.subscribe(Link(downstream: subscriber))
    }

    private final class Link<Downstream: Subscriber>: Subscriber, Subscription, @unchecked Sendable
        where Downstream.Input == Output, Downstream.Failure == Never {
        typealias Input = Output
        typealias Failure = Never

        private let lock = NSLock()
        private var downstream: Downstream?
        private var upstream: Subscription?
        private var pending: Output?
        private var demand = Subscribers.Demand.none

        init(downstream: Downstream) {
            self.downstream = downstream
        }

        func receive(subscription: Subscription) {
            lock.withLock { upstream = subscription }
            downstream?.receive(subscription: self)
            subscription.request(.unlimited)
        }

        func receive(_ input: Output) -> Subscribers.Demand {
            lock.withLock { pending = input }
            DispatchQueue.main.async { self.flush() }
            return .none
        }

        func receive(completion: Subscribers.Completion<Never>) {
            let downstream: Downstream? = lock.withLock { self.downstream }
            downstream?.receive(completion: completion)
        }

        func request(_ demand: Subscribers.Demand) {
            lock.withLock { self.demand += demand }
        }

        func cancel() {
            let subscription: Subscription? = lock.withLock {
                let current = upstream
                upstream = nil
                downstream = nil
                return current
            }
            subscription?.cancel()
        }

        private func flush() {
            let (value, downstream): (Output?, Downstream?) = lock.withLock {
                guard demand > 0, let value = pending else { return (nil, nil) }
                pending = nil
                demand -= 1
                return (value, self.downstream)
            }
            guard let value, let downstream else { return }
            let more = downstream.receive(value)
            lock.withLock { demand += more }
        }
    }
}
