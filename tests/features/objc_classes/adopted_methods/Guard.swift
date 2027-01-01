import Foundation

protocol Guarded {
    func lock()
    func unlock()
}

extension NSLock: Guarded {}
extension NSRecursiveLock: Guarded {}

func perform<T: Guarded>(_ guardObject: T, _ body: () -> Int) -> Int {
    guardObject.lock()
    defer { guardObject.unlock() }
    return body()
}

func release(_ guardObject: any Guarded) {
    guardObject.unlock()
}
