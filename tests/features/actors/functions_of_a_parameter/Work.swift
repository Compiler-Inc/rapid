// Function values with an isolated parameter: who calls them goes to the actor that the parameter gets.

public actor Box {
    public private(set) var count = 0
    public init(_ count: Int = 0) { self.count = count }
    public func up(_ by: Int) -> Int { count += by; return count }

    /// Already there: no hop, and the function may be a synchronous one in a synchronous method.
    public func apply(_ f: @Sendable (isolated Box) -> Int) -> Int { f(self) }
    public func applyTwice(_ f: @Sendable (isolated Box) async -> Int) async -> Int { await f(self) + (await f(self)) }
}

func bump(_ box: isolated Box) -> Int { box.preconditionIsolated(); return box.up(1) }
func slowBump(_ box: isolated Box) async -> Int { await Task.yield(); box.preconditionIsolated(); return box.up(10) }

public func run<T: Sendable>(_ box: Box, _ f: @Sendable (isolated Box) async throws -> T) async rethrows -> T { try await f(box) }
public func runNow<T: Sendable>(_ box: Box, _ f: @Sendable (isolated Box) throws -> T) async rethrows -> T { try await f(box) }
public func run<A: Actor, T: Sendable>(on actor: isolated A, _ f: @Sendable (isolated A) -> T) -> T { f(actor) }

public struct Missing: Error {}

public func closures() async -> [Int] {
    let box = Box()
    var seen: [Int] = []
    seen.append(await run(box) { b in b.preconditionIsolated(); return b.up(1) })
    seen.append(await run(box) { b in _ = b.up(1); await Task.yield(); b.preconditionIsolated(); return b.up(1) })
    seen.append(await runNow(box) { b in b.preconditionIsolated(); return b.up(1) })
    // A closure inside stays on the actor of the parameter.
    seen.append(await runNow(box) { b in
        let more = { b.preconditionIsolated(); return b.up(2) }
        return more() + more()
    })
    seen.append(await run(box) { $0.up(3) })
    return seen
}

public func names() async -> [Int] {
    let box = Box(100)
    let f: @Sendable (isolated Box) -> Int = bump, g: @Sendable (isolated Box) async -> Int = slowBump
    var seen = [await f(box), await g(box), await bump(box)]
    seen.append(await run(box, bump))
    seen.append(await run(box, slowBump))
    seen.append(await runNow(box, bump))
    return seen
}

public func written() async -> Int {
    let box = Box(5)
    let f = { @Sendable (b: isolated Box) -> Int in b.preconditionIsolated(); return b.up(2) }
    return await f(box) + (await f(box))
}

public func onTheActor() async -> [Int] {
    let box = Box(1000)
    return [await box.apply { $0.up(1) }, await box.apply(bump), await box.applyTwice { $0.up(1) }, await box.applyTwice(slowBump),
            await run(on: box) { $0.up(4) }]
}

/// Two actors: the closure runs on the one that it gets, and waits for the other.
public func two(_ a: isolated Box, _ b: Box) async -> Int {
    let sum = await run(b) { b in
        b.preconditionIsolated()
        let mine = b.up(1)
        return mine + (await a.up(1))
    }
    a.preconditionIsolated()
    return sum
}

public func failing() async -> String {
    let box = Box(7)
    do {
        _ = try await runNow(box) { b -> Int in
            if b.up(1) == 8 { throw Missing() }
            return 0
        }
        return "none"
    } catch {
        return "\(error) \(await box.count)"
    }
}

/// Functions that are kept.
public struct Jobs {
    var all: [@Sendable (isolated Box) async -> Int] = []
    public init() {
        all.append { $0.up(1) }
        all.append { b in await Task.yield(); return b.up(1) }
        all.append(bump)
    }
    public func run(_ box: Box) async -> [Int] {
        var seen: [Int] = []
        for i in 0..<all.count { seen.append(await all[i](box)) }
        return seen
    }
}

public func fromMany() async -> Int {
    let box = Box()
    await withTaskGroup(of: Void.self) { group in
        for _ in 0..<200 {
            group.addTask {
                await runNow(box) { b in
                    let before = b.count
                    _ = b.up(1)
                    precondition(b.count == before + 1)
                }
            }
        }
    }
    return await box.count
}
