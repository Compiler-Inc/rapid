@main enum App {}
extension App { static func main() async throws { _ = await work() } }
@concurrent nonisolated func work() async -> Int { 1 }
