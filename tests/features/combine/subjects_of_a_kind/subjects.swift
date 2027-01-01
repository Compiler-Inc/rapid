import Combine
import Foundation

enum OnMain {
    static func run(_ body: @escaping @Sendable @MainActor () -> Void) {
        if Thread.isMainThread {
            MainActor.assumeIsolated { body() }
        } else {
            DispatchQueue.main.async { MainActor.assumeIsolated { body() } }
        }
    }
}

public final class Pulse<Output: Sendable>: Publisher, @unchecked Sendable {
    public typealias Failure = Never

    private let inner = PassthroughSubject<Output, Never>()

    public init() {}

    public func send(_ value: Output) {
        OnMain.run { self.inner.send(value) }
    }

    public func receive<S: Subscriber>(subscriber: S) where S.Input == Output, S.Failure == Never {
        inner.receive(subscriber: subscriber)
    }
}

public final class Level<Output: Sendable>: Publisher, @unchecked Sendable {
    public typealias Failure = Never

    private let inner: CurrentValueSubject<Output, Never>

    public init(_ start: Output) {
        inner = CurrentValueSubject(start)
    }

    @MainActor public var value: Output {
        get { inner.value }
        set { inner.value = newValue }
    }

    public func send(_ value: Output) {
        OnMain.run { self.inner.value = value }
    }

    @MainActor public func change(_ body: (inout Output) -> Void) {
        var now = inner.value
        body(&now)
        inner.value = now
    }

    public func receive<S: Subscriber>(subscriber: S) where S.Input == Output, S.Failure == Never {
        inner.receive(subscriber: subscriber)
    }
}
