// Closures for nonisolated(nonsending) parameters, from source.
@MainActor func ui() {}
@concurrent nonisolated func work() async {}
nonisolated func asks(_ f: nonisolated(nonsending) () async -> Void) {}
nonisolated func keepsAsking(_ f: nonisolated(nonsending) @escaping @Sendable () async -> Void) {}
nonisolated func nobody() { asks { }; asks { await work() }; keepsAsking { await work() } }
@MainActor func main() { asks { }; asks { ui() }; asks { await work(); ui() }; keepsAsking { await work() } }
