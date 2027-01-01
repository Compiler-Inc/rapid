struct TooSmall: Error {}

func checked(_ value: Int) async throws -> Int {
    await Task.yield()
    if value < 0 { throw TooSmall() }
    return value
}

func plain(_ value: Int) async -> Int {
    await Task.yield()
    return value
}

actor Meter {
    let start: Int
    var value: Int
    var log: [String] = []

    init(raw: Int) {
        start = raw
        value = raw
    }

    init(twice half: Int) { self.init(raw: half * 2) }

    init?(positive value: Int) {
        if value < 0 { return nil }
        self.init(twice: value)
    }

    /* Runs nowhere until `value` is set, on some paths later than on others, and on the actor from then on. */
    init(slow first: Int) async {
        log.append("a")
        start = await plain(first)
        if first > 5 { value = 1 } else { value = await plain(2) }
        assertIsolated()
        await grow()
        assertIsolated()
        log.append("c")
    }

    init(checked first: Int) async throws {
        start = try await checked(first)
        value = start * 2
        add(100)
        value += try await checked(1)
    }

    init?(maybe first: Int) async {
        start = first
        if first == 0 { return nil }
        value = await (try? checked(first)) ?? -1
    }

    func grow() async {
        await Task.yield()
        value += 10
        log.append("b")
    }

    func add(_ more: Int) { value += more }
    func text() -> String { "\(start) \(value) \(log)" }
}

extension Meter {
    init(text: String) { self.init(raw: text.count) }
}
