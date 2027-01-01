func isStopped<T: Sendable, E: Error>(_ handle: Task<T, E>) -> Bool {
    handle.isCancelled
}

func stop<T: Sendable, E: Error>(_ handle: Task<T, E>) -> [Bool] {
    let before = isStopped(handle)
    handle.cancel()
    return [before, isStopped(handle), Task.isCancelled]
}

func checkHandles() async {
    let value = Task {
        while !Task.isCancelled { await Task.yield() }
        return 7
    }
    let throwing = Task {
        while !Task.isCancelled { await Task.yield() }
        try Task.checkCancellation()
        return "done"
    }
    print(stop(value), await value.value, isStopped(value))
    print(stop(throwing), (try? await throwing.value) == nil, isStopped(throwing))
}
