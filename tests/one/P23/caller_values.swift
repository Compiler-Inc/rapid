// Functions that run where their caller does, as values.
@MainActor func ui() {}
nonisolated(nonsending) func call(_ f: nonisolated(nonsending) () async -> Void) async { await f() }
nonisolated(nonsending) func n0() async {}
nonisolated(nonsending) func n1(x: Int) async -> Int { x }
nonisolated(nonsending) func call1(_ f: nonisolated(nonsending) (Int) async -> Int) async { _ = await f(1) }
@MainActor func t() async { await call(n0); await call1(n1) }
@MainActor func kept() async { let f: nonisolated(nonsending) () async -> Void = n0; await f() }
@MainActor func plainKept() async { let f = n0; await f() }
func back() -> nonisolated(nonsending) () async -> Void { n0 }
final class K {
    nonisolated(nonsending) func m() async {}
    nonisolated(nonsending) static func s() async {}
}
func toPlain() -> () async -> Void { n0 }
