func fromNowhere(_ counter: Counter) async -> Int { await now(counter) + later(counter) }

@MainActor func fromMain(_ counter: Counter) async -> Int {
    let first = await now(counter)
    MainActor.assertIsolated()
    return await first + later(counter)
}

func twoOfThem(_ mine: isolated Counter, _ other: Counter) async -> Int {
    let a = now(mine)
    let b = await now(other)
    mine.assertIsolated()
    return a * 1000 + b
}

func nobody() async -> String { await around() + " " + named(nil) }
@MainActor func onMain() async -> String { await around() + " " + named(nil) }
func passedOn(_ counter: isolated Counter) async -> String { await around() + " " + named(counter) }
