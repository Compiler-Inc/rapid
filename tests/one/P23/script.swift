// Top-level code that waits is a task on the main actor.
// script
func later() async -> Int { 41 }
func fails(_ b: Bool) async throws -> Int { 3 }
@MainActor func onMain() {}
nonisolated func anywhere() {}
actor Box { var n = 1; func bump() -> Int { n += 1; return n } }
var total = 1
let k = 5
let b = Box()
total += await later()
anywhere()
_ = await b.bump()
onMain()
if k == 5 { let inner = await later(); total = inner }
do { _ = try await fails(true) } catch { onMain() }
_ = try await fails(false)
