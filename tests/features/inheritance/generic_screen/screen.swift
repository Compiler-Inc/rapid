import Combine
import Foundation

public struct Mishap: Equatable, Sendable {
    public var text: String
    public var isQuiet: Bool
    public init(_ error: any Error) {
        text = "\(error)"
        isQuiet = error is CancellationError
    }
}

public protocol MishapCarrier {
    static func mishap(_ mishap: Mishap) -> Self
}

public final class Jobs: Sendable {
    public init() {}
    public func add(_ job: @escaping @MainActor () async -> Void) {
        Task { @MainActor in await job() }
    }
}

@MainActor
open class Screen<State: Equatable & Sendable, Action, Event: Sendable> {
    public let state: CurrentValueSubject<State, Never>
    public let events = PassthroughSubject<Event, Never>()
    public let jobs = Jobs()

    public init(state: State) {
        self.state = CurrentValueSubject(state)
    }

    open func handle(_: Action) {}

    public func bind<Observer: AnyObject>(
        _ method: @escaping (Observer) -> @MainActor (State) -> Void,
        of observer: Observer
    ) -> AnyCancellable {
        method(observer)(state.value)
        return state
            .removeDuplicates()
            .dropFirst()
            .sink { value in MainActor.assumeIsolated { method(observer)(value) } }
    }

    public func perform(_ action: Action, until isDone: @escaping @Sendable (State) -> Bool) async {
        handle(action)
        for await current in state.values where isDone(current) {
            return
        }
    }

    public func run(_ work: @escaping @MainActor () async throws -> Void) {
        jobs.add { [weak self] in
            do {
                try await work()
            } catch is CancellationError {
                // Nothing to say.
            } catch {
                self?.didFail(error)
            }
        }
    }

    public func run(
        _ work: @escaping @MainActor () async throws -> Void,
        orFail other: @escaping @MainActor (any Error) -> Void
    ) {
        jobs.add {
            do {
                try await work()
            } catch is CancellationError {
                // Nothing to undo.
            } catch {
                other(error)
            }
        }
    }

    open func didFail(_ error: any Error) {
        let mishap = Mishap(error)
        switch mishap.isQuiet {
        case true:
            return
        case false:
            present(mishap)
        }
    }

    open func present(_ mishap: Mishap) {
        if let carrier = Event.self as? MishapCarrier.Type,
           let event = carrier.mishap(mishap) as? Event {
            events.send(event)
        } else {
            print("unshown", mishap.text)
        }
    }
}
