import Dispatch
import Foundation

/// Functions of C that hand over what they make: nobody else keeps it, so it goes when the last user is done.
func groupIsGone() -> Bool {
    weak var seen: DispatchGroup?
    autoreleasepool {
        let group = DispatchGroup()
        seen = group
        group.enter()
        group.leave()
        group.wait()
    }
    return seen == nil
}

func semaphoreIsGone(_ value: Int) -> Bool {
    weak var seen: DispatchSemaphore?
    autoreleasepool {
        let semaphore = DispatchSemaphore(value: value)
        seen = semaphore
        semaphore.signal()
        semaphore.wait()
    }
    return seen == nil
}

final class Gate {
    let semaphore = DispatchSemaphore(value: 0)
    private(set) var passed = 0
    func pass(_ n: Int) {
        for _ in 0 ..< n {
            DispatchQueue.global().async { self.semaphore.signal() }
            semaphore.wait()
            passed += 1
        }
    }
}

/// One that a header does not hand over is still there after the call.
func shared() -> Bool {
    weak var seen: NSObject?
    autoreleasepool { seen = FileManager.default }
    return seen === FileManager.default
}
