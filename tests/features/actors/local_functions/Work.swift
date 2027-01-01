// Functions in the body of a function of an actor run on that actor, whether they use it or not.

public actor Ledger {
    var sum = 0
    var lines: [String] = []

    public func book(_ amounts: [Int]) -> Int {
        func add(_ n: Int) { preconditionIsolated(); sum += n; lines.append("+\(n)") }
        func twice(_ n: Int) -> Int { n * 2 }
        for n in amounts { add(twice(n)) }
        return sum
    }

    public func slowly(_ amounts: [Int]) async -> Int {
        func add(_ n: Int) async {
            await Task.yield()
            preconditionIsolated()
            sum += n
        }
        func pause() async { await Task.yield(); preconditionIsolated() }
        for n in amounts { await add(n); await pause() }
        preconditionIsolated()
        return sum
    }

    public func nested() -> [Int] {
        func outer() -> [Int] {
            func inner(_ n: Int) -> Int { sum += n; return sum }
            let each = { (n: Int) in inner(n) }
            return [inner(1), each(2), inner(3)]
        }
        return outer()
    }

    /// Each calls the other, and only one of them needs the actor.
    public func countdown(_ from: Int) async -> Int {
        func even(_ n: Int) async -> Int { n == 0 ? sum : await odd(n - 1) }
        func odd(_ n: Int) async -> Int { await Task.yield(); return n == 0 ? -sum : await even(n - 1) }
        return await even(from)
    }

    public func inATask(_ n: Int) async -> Int {
        func add() { preconditionIsolated(); sum += n }
        await Task { add(); preconditionIsolated() }.value
        add()
        return sum
    }

    /// From a task that is nowhere: an async function goes to the actor itself.
    public func fromElsewhere(_ n: Int) async -> Int {
        func add() async { preconditionIsolated(); sum += n }
        for _ in 0..<50 { await Task { @MainActor in await add() }.value }
        return sum
    }

    public var newest: String {
        func last() -> String { lines.last ?? "none" }
        return last()
    }

    public func free() -> Int {
        nonisolated func three() -> Int { 3 }
        return three()
    }
}

public func together(_ ledger: isolated Ledger, _ n: Int) async -> [Int] {
    func add() -> Int { ledger.preconditionIsolated(); ledger.sum += n; return ledger.sum }
    func later() async -> Int { await Task.yield(); return add() }
    func on(_ other: isolated Ledger) -> Int { other.preconditionIsolated(); return other.sum }
    let other = Ledger()
    return [add(), await later(), on(ledger), await on(other)]
}

@MainActor var seen: [Int] = []
@MainActor public func onMain() async -> [Int] {
    func note(_ n: Int) { MainActor.preconditionIsolated(); seen.append(n) }
    func noteLater(_ n: Int) async { await Task.yield(); note(n) }
    note(1)
    await noteLater(2)
    await Task { note(3) }.value
    return seen
}
