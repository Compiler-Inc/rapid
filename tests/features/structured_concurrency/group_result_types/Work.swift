struct Big: Sendable, Equatable { var a: Int, b: Double, s: String, t: String, u: [Int] }
enum Shape: Sendable, Equatable { case none, line(Int), box(String, Int), big(Big) }
func all<T: Sendable>(_ n: Int, _ f: @escaping @Sendable (Int) -> T) async -> Int {
    await withTaskGroup(of: T.self) { g in
        for i in 0..<n { g.addTask { f(i) } }
        var c = 0
        while let _ = await g.next() { c += 1 }
        return c
    }
}
func sum<T: Sendable>(_ t: T.Type, _ n: Int, _ f: @escaping @Sendable (Int) async -> T, _ k: (T) -> Int) async -> Int {
    await withTaskGroup(of: T.self) { g in
        for i in 0..<n { g.addTask { await f(i) } }
        var c = 0
        while let v = await g.next() { c += k(v) }
        return c
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        if await all(10, { Probe($0) }) != 10 { bad += 1 }
        if await all(10, { "\($0)" }) != 10 { bad += 1 }
        if await all(10, { _ in }) != 10 { bad += 1 }
        if await sum(Big.self, 12, { i in await Task.yield(); return Big(a: i, b: Double(i), s: "s\(i)", t: "t", u: [i, i]) }, { $0.a + Int($0.b) + $0.u.reduce(0, +) + $0.s.count }) != 290 { bad += 1 }
        if await sum(Shape.self, 8, { i in i % 4 == 0 ? .none : i % 4 == 1 ? .line(i) : i % 4 == 2 ? .box("b\(i)", i) : .big(Big(a: i, b: 1, s: "", t: "", u: [])) }, { s in
            switch s { case .none: return 100; case .line(let i): return i; case .box(let s, let i): return s.count + i; case .big(let b): return b.a } }) != 228 { bad += 1 }
        if await sum(Int?.self, 9, { $0 % 3 == 0 ? nil : $0 }, { $0 ?? 1000 }) != 3027 { bad += 1 }
        if await sum((Int, String).self, 9, { ($0, "x\($0)") }, { $0.0 + $0.1.count }) != 54 { bad += 1 }
    }
    return "bad \(bad)"
}
