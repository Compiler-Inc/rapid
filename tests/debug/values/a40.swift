@MainActor final class Model { var rows: [String] = []; func load() async { let got = await Self.read(); rows = got; let n = rows.count; print(n) }
nonisolated static func read() async -> [String] { let r = ["a", "b"]; return r } }
@main struct M { static func main() async { let m = Model(); await m.load(); print(m.rows) } }
