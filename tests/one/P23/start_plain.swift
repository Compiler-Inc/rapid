@main struct App { static func main() async { _ = await work() } }
@concurrent nonisolated func work() async -> Int { 1 }
