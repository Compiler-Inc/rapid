func echo(isolation: isolated (any Actor)?) async -> Int {
    await Task.yield()
    isolation?.preconditionIsolated()
    return 9
}

func process<each T>(_ values: (repeat each T), isolation: isolated (any Actor)? = #isolation) async -> Int {
    let result = await echo(isolation: isolation)
    isolation?.preconditionIsolated()
    return result
}

print(await process((1, "two")))
