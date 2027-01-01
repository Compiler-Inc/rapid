actor Counter {
    var value: Int
    init(_ x: Int) { self.value = x }
    func up(_ x: Int) -> Int { return x }
    func own() -> Int { return self.up(self.value) }
}
struct Holder { let counter: Counter }
@MainActor func onMain(_ x: Int) -> Int { return x }
func calls(_ c: Counter, _ x: Int) async -> Int { return await c.up(x) }
func reads(_ c: Counter) async -> Int { return await c.value }
func deep(_ h: Holder) async -> Int { return await h.counter.value }
func toMain(_ x: Int) async -> Int { return await onMain(x) }
@MainActor func home(_ x: Int) -> Int { return onMain(x) }
func waits(_ c: Counter) async -> Int {
    async let a = c.value
    return await a
}
@MainActor func ticks(_ t: Ticks) async {
    for await n in t { onMain(n) }
}
func untold(_ x: Int) async -> Int { return await onMain(x) }
