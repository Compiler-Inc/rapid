// Functions that belong to an actor, as values. Those that need a function around them to get there are refused.
@MainActor func ui() {}
@MainActor func uiLater() async {}
@MainActor func uiInt(x: Int) -> Int { x }
@globalActor actor G { static let shared = G() }
@G func gg() {}
nonisolated func plain(_ f: @escaping () async -> Void) {}
nonisolated func main(_ f: @escaping @MainActor () -> Void) {}
func a1() { plain(uiLater) }
func a2() { main(ui) }
func a3() async { let f = ui; await f() }
func a4() async { let f = uiInt; _ = await f(1) }
func a5() async { let f = gg; await f() }
@MainActor func a6() { let f = ui; f() }
@G func a7() async { let f = ui, g = gg; await f(); g() }
