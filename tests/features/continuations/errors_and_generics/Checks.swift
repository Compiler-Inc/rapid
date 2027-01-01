struct Bad: Error { let code: Int }
func check(_ n: Int) async throws -> Int {
    try await withCheckedThrowingContinuation { c in
        if n < 0 { c.resume(throwing: Bad(code: n)) } else { c.resume(returning: n * 2) }
    }
}
func describe(_ n: Int) async -> String {
    do { return "ok \(try await check(n))" }
    catch let e as Bad { return "bad \(e.code)" }
    catch { return "other" }
}
func maybe(_ n: Int) async -> Int? { try? await check(n) }
enum Fault: Error, Equatable { case low(Int), high }
func typed(_ n: Int) async throws(Fault) -> Int {
    try await withCheckedThrowingContinuation { (c: CheckedContinuation<Int, Fault>) in
        if n < 0 { c.resume(throwing: .low(n)) }
        else if n > 100 { c.resume(throwing: Fault.high) }
        else { c.resume(returning: n) }
    }
}
