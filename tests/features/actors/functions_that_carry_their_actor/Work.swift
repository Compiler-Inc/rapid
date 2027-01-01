// Values of @isolated(any) functions: they tell which actor they belong to, and who calls them goes there.

@globalActor public actor Post {
    public static let shared = Post()
    public var letters = 0
    func take(_ n: Int) -> Int { letters += n; return letters }
}

func plain() -> Int { 1 }
func plainAsync() async -> Int { await Task.yield(); return 2 }
@Post func onPost() -> Int { Post.preconditionIsolated(); return 3 }
@Post func onPostAsync() async -> Int { await Task.yield(); Post.preconditionIsolated(); return 4 }
@MainActor func onMain() -> Int { MainActor.preconditionIsolated(); return 5 }
@Post func half(_ n: Int) throws -> Int { Post.preconditionIsolated(); if n % 2 == 1 { throw Odd(n: n) }; return n / 2 }
public struct Odd: Error { public let n: Int }

func name(_ actor: (any Actor)?) -> String {
    guard let actor else { return "nobody" }
    return actor === Post.shared ? "post" : actor === MainActor.shared ? "main" : "\(type(of: actor))"
}

func call(_ f: @isolated(any) @Sendable () -> Int) async -> String { "\(name(f.isolation)) \(await f())" }
func callAsync(_ f: @isolated(any) @Sendable () async -> Int) async -> String { "\(name(f.isolation)) \(await f())" }
func pass<T: Sendable>(_ f: @isolated(any) @Sendable () async throws -> T) async rethrows -> (String, T) { (name(f.isolation), try await f()) }
func give(_ n: Int, to f: @isolated(any) @Sendable (Int) throws -> Int) async -> String {
    do { return "\(try await f(n))" } catch { return "\(error)" }
}

public func named() async -> [String] {
    [await call(plain), await call(onPost), await call(onMain),
     await callAsync(plain), await callAsync(plainAsync), await callAsync(onPost), await callAsync(onPostAsync), await callAsync(onMain),
     await give(8, to: half), await give(7, to: half)]
}

public func closures() async -> [String] {
    [await call { 10 }, await call { @Post in Post.preconditionIsolated(); return 11 }, await call { @MainActor in onMain() },
     await callAsync { await plainAsync() }, await callAsync { @Post in await Task.yield(); return onPost() }]
}

public func generic() async -> [String] {
    let a = await pass { "text" }, b = await pass { @Post in [onPost()] }, c = await pass(onPost), d = await pass(onPostAsync)
    return ["\(a)", "\(b)", "\(c)", "\(d)"]
}

/// Kept, and changed into other function types.
public final class Desk {
    var jobs: [@isolated(any) @Sendable () -> Int] = []
    public init() { jobs = [plain, onPost, onMain, { 20 }, { @Post in onPost() + 20 }] }
    public func run() async -> [String] {
        var lines: [String] = []
        for i in 0..<jobs.count {
            let job = jobs[i]
            let later: @isolated(any) @Sendable () async -> Int = job
            let anywhere: @Sendable () async -> Int = job
            let still: @Sendable () async -> Int = later
            lines.append("\(name(job.isolation)) \(name(later.isolation)) \(await job()) \(await later()) \(await anywhere()) \(await still())")
        }
        return lines
    }
}

/// A synchronous function of an actor as an async one that belongs to nobody.
public func freed() async -> [Int] {
    let f: @Sendable () async -> Int = onPost, g: @Sendable () async -> Int = onMain
    let k: @Sendable (Int) async throws -> Int = half
    return [await f(), await g(), (try? await k(6)) ?? -1, (try? await k(5)) ?? -1]
}

func within(@_inheritActorContext _ f: @isolated(any) @Sendable () async -> Int) async -> String { "\(name(f.isolation)) \(await f())" }

public actor Clerk {
    var done = 0
    public init() {}
    public func work() async -> [String] {
        let mine = await within { self.done += 1; self.preconditionIsolated(); return self.done }
        let now = await within { await Task.yield(); self.done += 1; self.preconditionIsolated(); return self.done }
        preconditionIsolated()
        return [mine, now]
    }
}

public func many() async -> Int {
    await withTaskGroup(of: Int.self) { group in
        for i in 0..<300 {
            group.addTask {
                switch i % 3 {
                case 0: return (await pass(onPost)).1
                case 1: return (await pass { @MainActor in onMain() }).1
                default: return (await pass { @Post in await Post.shared.take(0) }).1
                }
            }
        }
        var sum = 0
        while let n = await group.next() { sum += n }
        return sum
    }
}
