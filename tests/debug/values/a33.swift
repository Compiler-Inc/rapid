func one(_ n: Int) async throws -> Int { let m = n + 1; await Task.yield(); if m > 5 { throw CancellationError() }; return m }
@main struct M { static func main() async { do { let a = try await one(1); let b = try await one(a); print(a, b); _ = try await one(9) } catch { print("caught") } } }
