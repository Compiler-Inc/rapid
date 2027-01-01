import Foundation

func enqueue(_ work: @escaping @MainActor () -> Void) {
    DispatchQueue.main.async(execute: work)
}

@MainActor func notify() {
    print(Thread.isMainThread)
}

enqueue(notify)
RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05))
