// Where the main actor is the default, a function in a closure still belongs to no actor, wherever the closure runs.
protocol Drawn { var drawn: String { get } }
struct Text: Drawn { let drawn: String }
struct Row<Inner: Drawn>: Drawn {
    let inner: Inner
    var drawn: String { "row(" + inner.drawn + ")" }
}

func show(_ make: @MainActor () -> any Drawn) -> String { make().drawn }
nonisolated func anywhere(_ make: () -> Int) -> Int { make() }

func screens() -> [String] {
    let first = show {
        func build(_ body: () -> some Drawn) -> some Drawn { body() }
        return build { Row(inner: Text(drawn: "a")) }
    }
    let second = show { @MainActor in
        func outer(_ n: Int) -> Int {
            func inner() -> Int { n + 1 }
            let more = { func deep() -> Int { inner() * 2 }; return deep() }
            return more()
        }
        return Text(drawn: "\(outer(3))")
    }
    return [first, second]
}

nonisolated func quiet() -> Int {
    anywhere { func two() -> Int { 2 }; return two() }
}

struct Settings {
    let width: Int = { func measure() -> Int { 40 }; return measure() }()
    static let name = { func make() -> String { "settings" }; return make() }()
}

func wait() async -> Int {
    let task = Task { () -> Int in
        func later(_ n: Int) async -> Int { n * 2 }
        return await later(21)
    }
    return await task.value
}
