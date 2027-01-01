import Darwin
struct Oh: Error {}
func main() -> Bool { pthread_main_np() == 1 }
@concurrent func off(_ i: Int) async -> Int { main() ? -1 : i }
@concurrent func offThrows(_ i: Int) async throws -> Int { if i > 2 { throw Oh() }; return main() ? -1 : i }
@MainActor func on(_ i: Int) async -> Int { main() ? i : -1 }
@MainActor func onSync(_ i: Int) -> Int { main() ? i : -1 }
@MainActor final class Screen {
    var n = 0
    var asyncValue: Int { get async { main() ? 1 : -1000 } }
    func check(_ line: Int, _ bad: inout [Int]) { if !main() { bad.append(line) } }
    func go() async -> [Int] {
        var bad: [Int] = []
        check(1, &bad)
        if await off(3) != 3 { bad.append(2) }
        check(3, &bad)
        do { _ = try await offThrows(5); bad.append(4) } catch { check(5, &bad) }
        check(6, &bad)
        if (try? await offThrows(1)) != 1 { bad.append(7) }
        check(8, &bad)
        async let a = off(4)
        async let b = on(5)
        check(9, &bad)
        if await a != 4 { bad.append(10) }
        check(11, &bad)
        if await b != 5 { bad.append(12) }
        check(13, &bad)
        let t = Task { main() }, d = Task.detached { main() }
        if await !t.value { bad.append(14) }
        check(15, &bad)
        if await d.value { bad.append(16) }
        check(17, &bad)
        let g = await withTaskGroup(of: Bool.self) { g -> Bool in
            var ok = main()
            for _ in 0..<4 { g.addTask { !main() } }
            while let r = await g.next() { ok = ok && r && main() }
            return ok
        }
        if !g { bad.append(18) }
        check(19, &bad)
        for i in 0..<3 { await Task.yield(); check(20 + i, &bad); if i == 1 { continue }; _ = await off(i) }
        check(30, &bad)
        defer { n += main() ? 1 : 0 }
        let f: @Sendable () async -> Bool = { main() }
        if await f() { bad.append(31) }
        check(32, &bad)
        let h: @MainActor () async -> Bool = { main() }
        if await !h() { bad.append(33) }
        if await asyncValue != 1 { bad.append(34) }
        check(35, &bad)
        try? await Task.sleep(nanoseconds: 1000)
        check(36, &bad)
        return bad
    }
}
func run(_ rounds: Int) async -> String {
    var bad: [Int] = []
    let s = await Screen()
    for _ in 0..<rounds {
        bad += await s.go()
        if main() { bad.append(100) }
        if await onSync(7) != 7 { bad.append(101) }
        if main() { bad.append(102) }
        if await on(8) != 8 { bad.append(103) }
        if main() { bad.append(104) }
    }
    return "bad \(bad.prefix(9)) \(await s.n == rounds)"
}
