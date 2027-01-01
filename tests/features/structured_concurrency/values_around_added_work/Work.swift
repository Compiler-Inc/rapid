enum Now { @TaskLocal static var name = "none"; @TaskLocal static var level = 0 }
struct Big<T: Sendable>: Sendable { var a: T, b: T; var c = 7 }
func local<T: Sendable, R: Sendable>(_ value: T, _ other: T, _ body: @Sendable (Big<T>) async throws -> R) async rethrows -> R {
    let big = Big(a: value, b: other)
    return try await Now.$name.withValue("n") {
        try await Now.$level.withValue(Now.level + 1) { try await body(big) }
    }
}
func pair<T: Sendable>(_ x: T, _ y: T, swapped: Bool) async -> [T] {
    let first = swapped ? y : x
    async let a = pass(first)
    let second = swapped ? x : y
    async let b = pass(second)
    if swapped { return [await b, await a] }
    let c = await a
    return [c, await b]
}
func pass<T: Sendable>(_ x: T) async -> T { await Task.yield(); return x }
func work() async -> [String] {
    var out: [String] = []
    out.append(await local("x", "y") { b in await Task.yield(); return "\(Now.name) \(Now.level) \(b.a)\(b.b)\(b.c)" })
    out.append("\(await local(1, 2) { b in await local(b.a, b.b) { c in c.a + c.b + c.c + Now.level * 100 } })")
    out.append("\(await pair("a", "b", swapped: false)) \(await pair(3, 4, swapped: true)) \(Now.name)")
    do { out.append(try await handled("h", false)); out.append("\(try await handled([1], true))") } catch { out.append("\(error)") }
    return out
}
