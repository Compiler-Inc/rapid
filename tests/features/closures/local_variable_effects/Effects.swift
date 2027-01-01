// What a closure throws or waits for comes from its own statements and the initial values of its variables. The
// accessors of a local variable are functions of their own.
func half(_ n: Int) throws -> Int { if n % 2 == 1 { throw Odd() }; return n / 2 }
func later(_ n: Int) async -> Int { n + 1 }
struct Odd: Error {}

func pick(_ f: () -> Int) -> String { "plain \(f())" }
func pick(_ f: () throws -> Int) -> String { "throws \((try? f()) ?? -1)" }
func wait(_ f: () -> Int) async -> String { "plain \(f())" }
func wait(_ f: () async -> Int) async -> String { "async \(await f())" }
func each(_ f: (Int) -> Int) -> [String] { [1, 2].map { "plain \(f($0))" } }
func each(_ f: (Int) throws -> Int) -> [String] { [1, 2].map { "throws \((try? f($0)) ?? -1)" } }
func change<T>(_ t: T, _ f: (T) -> T) -> String { "plain \(f(t))" }
func change<T>(_ t: T, _ f: (T) throws -> T) -> String { "throws" }
func use(_ f: () -> Int) -> Int { f() }
func failure<E>(_ f: () throws(E) -> Int) -> String { "\(E.self)" }

struct Holder<U> {
    var u: U
    func all() -> [String] { each { n in var v: Int { get throws { try half(n) } }; return (try? v) ?? 9 } }
    func one() -> String { change(u) { x in var v: U { get throws { _ = try half(1); return x } }; return (try? v) ?? x } }
}

final class Counter {
    var n = 4
    func all() -> [String] { each { [n] m in var v: Int { get throws { try half(n + m) } }; return (try? v) ?? 9 } }
}

func accessors() {
    print(pick { var v: Int { get throws { try half(4) } }; return (try? v) ?? 0 })
    print(pick { var v: Int { get throws { throw Odd() } }; return (try? v) ?? 0 })
    print(pick { var v: Int { get throws(Odd) { throw Odd() } }; return (try? v) ?? 0 })
    print(pick { var v = 1 { didSet { do { v += try half(4) } catch {} } }; v = 2; return v })
    print(pick { if 1 < 2 { var v: Int { get throws { try half(3) } }; return (try? v) ?? 5 }; return 1 })
    print(pick { do { var v: Int { get throws { throw Odd() } }; return try v } catch { return 7 } })
    print(Holder(u: "a").all(), Holder(u: "a").one(), Counter().all())
    let c = { () -> Int in var v: Int { get throws { try half(3) } }; return (try? v) ?? 8 }
    print(use(c), use { var v: Int { get throws { try half(6) } }; return (try? v) ?? 8 })
    print([3, 4].map { x in var v: Int { get throws { try half(x) } }; return (try? v) ?? 0 })
    print(failure { var v: Int { get throws { try half(1) } }; return (try? v) ?? 8 })
}

func initialValues() {
    print(pick { let v = try half(4); return v })
    print(pick { let (a, b) = (try half(4), 2); return a + b })
    print(pick { var v = try half(4) { didSet { v += 1 } }; v = 2; return v })
    print(pick { if 1 < 2 { let v = try half(3); return v }; return 1 })
    print(pick { let c = { try half(4) }; return (try? c()) ?? 0 })
}

func waiting() async {
    print(await wait { var v: Int { get async { await later(1) } }; return 3 })
    print(await wait { var v: Int { get async { await later(1) } }; return await v })
    print(await wait { var v: Int { get async throws { try half(await later(1)) } }; return 3 })
    print(await wait { let v = await later(4); return v })
    print(await wait { async let v = later(5); return await v })
}
