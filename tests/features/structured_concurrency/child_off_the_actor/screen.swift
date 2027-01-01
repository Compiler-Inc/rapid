// Values of `async let` below a type on the main actor: they run on no actor and go to it for what they use.
nonisolated(unsafe) var log: [String] = []
struct Broken: Error { let code: Int }

@MainActor final class Screen {
    var count = 0
    var title = "t"
    let cache = Cache()
    func load(_ n: Int) -> Int { count += n; return count }
    func wait(_ n: Int) async -> Int { await Task.yield(); count += n; return count }
    func fail(_ n: Int) async throws -> Int { if n > 1 { throw Broken(code: n) }; return n }
    var slow: Int { get async { await Task.yield(); return count * 10 } }

    func refresh() async -> String {
        async let a: Void = note("a")
        async let b = load(1)
        async let c = wait(2)
        async let d = title
        async let e = cache.fetch("k")
        async let f = plain(4)
        let sum = await b + c
        _ = await a
        return await "\(sum > 0) \(d) \(e) \(f)"
    }
    func chain() async throws -> Int {
        async let x = try fail(1)
        async let y = try? await fail(5)
        async let z = slow
        async let w: Int = count > 1000 ? load(1) : 7
        let first = try await x
        return await first + (y ?? 100) + z * 0 + w
    }
    func rethrown() async -> Int {
        do {
            async let x = try fail(9)
            return try await x
        } catch let e as Broken { return -e.code } catch { return 0 }
    }
    func nested() async -> [Int] {
        async let xs = [1, 2, 3].map { $0 * 2 }
        async let v: Int = { await self.wait(0) }()
        async let maybe: Void = other?.note("o") ?? ()
        _ = await v
        await maybe
        return await xs
    }
    var other: Screen?
    init() {}
    func note(_ s: String) { log.append(s) }
}
func plain(_ n: Int) -> Int { n * n }
