// Child tasks in odd places.
@concurrent nonisolated func work() async -> Int { 1 }
@concurrent nonisolated func risky() async throws -> String { "" }
@concurrent nonisolated func done() async {}
@concurrent nonisolated func same<T: Sendable>(_ x: T) async -> T { x }
@concurrent nonisolated func fun() async -> @Sendable (Int) -> Int { { $0 } }
nonisolated final class Box: Sendable { init() {} }
nonisolated enum Bad: Error { case one }
@concurrent nonisolated func typed() async throws(Bad) -> Int { 1 }
@MainActor func ui() -> Int { 1 }
actor Counter {
    var n = 1
    func get() -> Int { 1 }
    func both() async -> Int {
        async let a = work()
        async let b = work()
        _ = get()
        _ = await b
        return await a
    }
    func selfChild() async -> Int {
        async let a = get()
        return await a
    }
}
@concurrent nonisolated func inLoop(_ stop: Bool) async -> Int {
    while stop {
        async let a = work()
        if stop { break }
        _ = await a
        if stop { continue }
        _ = await ui()
    }
    return 2
}
@MainActor func inDo() async -> Int {
    do {
        async let a = risky()
        _ = try await a
    } catch {
        _ = ui()
        return await work()
    }
    return 1
}
@MainActor func optionalTry() async -> String? {
    async let a = risky()
    return try? await a
}
@concurrent nonisolated func empty() async {
    async let a: () = done()
    await a
    await a
}
@concurrent nonisolated func functions() async -> Int {
    async let f = fun()
    return await f(3)
}
@concurrent nonisolated func functionTwice() async -> @Sendable (Int) -> Int {
    async let f = fun()
    _ = await f
    return await f
}
@concurrent nonisolated func box() async -> Box {
    async let b = Box()
    _ = await b
    return await b
}
@concurrent nonisolated func typedChild() async -> Int {
    async let a = typed()
    do { return try await a } catch { return 0 }
}
@concurrent nonisolated func typedRethrow() async throws -> Int {
    async let a = typed()
    return try await a
}
@concurrent nonisolated func genericOptional<T: Sendable>(_ x: T?) async -> T? {
    async let a = same(x)
    if let y = await a { return y }
    return await a
}
@concurrent nonisolated func arguments(_ c: Counter) async -> Int {
    async let a = work()
    async let b = c.get()
    return await add(a, b, ui())
}
nonisolated func add(_ a: Int, _ b: Int, _ c: Int) -> Int { a }
