import Dispatch

@globalActor actor Worker { static let shared = Worker() }

func submit(_ work: @escaping @MainActor () -> Void, _ other: @escaping @Worker () -> Void) {
    DispatchQueue.main.async(execute: work)
    DispatchQueue.global().async(execute: work)
    DispatchQueue.main.async(execute: other)
    DispatchQueue.main.async(execute: work as @Sendable () -> Void)
}
