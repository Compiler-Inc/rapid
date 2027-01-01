import Foundation

func runScheduled() -> Bool {
    let q = OperationQueue()
    let done = DispatchSemaphore(value: 0)
    var ran = false
    q.schedule(after: .init(Date())) {
        ran = true
        done.signal()
    }
    _ = done.wait(timeout: .now() + 5)
    return ran
}
