import Foundation

nonisolated(nonsending) func runLocalInCallerIso() async -> Int {
    @Sendable func syncSendable() -> Int { 10 }
    func syncPlain() -> Int { 20 }
    func asyncChild() async -> Int { 12 }
    let a = syncSendable()
    let b = syncPlain()
    let c = await asyncChild()
    return a + b + c
}

final class ValueBox<T: Sendable>: @unchecked Sendable {
    var value: T?
    init(_ value: T?) { self.value = value }
    func take() -> T? {
        let v = value
        value = nil
        return v
    }
}

nonisolated(nonsending) func runWithCancellation<T: Sendable>(_ makeHandle: () -> T, onStop: @Sendable (T) -> Void) async -> Int {
    let box = ValueBox<T>(nil)
    @Sendable func stop() {
        if let h = box.take() { onStop(h) }
    }
    return await withTaskCancellationHandler(
        operation: {
            box.value = makeHandle()
            if Task.isCancelled { stop() }
            return 7
        },
        onCancel: stop
    )
}

func run() {
    let sem = DispatchSemaphore(value: 0)
    Task {
        let v = await runLocalInCallerIso()
        let w = await runWithCancellation({ 1 }, onStop: { _ in })
        print(v)
        print(w)
        sem.signal()
    }
    sem.wait()
}
