import Foundation

func elapsed(since start: CFAbsoluteTime) -> CFTimeInterval {
    return CFAbsoluteTimeGetCurrent() - start
}

func passes() -> Bool {
    let start = CFAbsoluteTimeGetCurrent()
    let interval: TimeInterval = elapsed(since: start)
    return interval >= 0 && start > 1000
}
