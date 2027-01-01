func bridge<T: Sendable>(_ start: (@escaping @Sendable (T) -> Void) -> Void) async -> T {
    await withCheckedContinuation { c in start { c.resume(returning: $0) } }
}
func bridgeThrowing<T: Sendable>(_ start: (@escaping @Sendable (Result<T, any Error>) -> Void) -> Void) async throws -> T {
    try await withCheckedThrowingContinuation { c in start { c.resume(with: $0) } }
}
struct Pt: Sendable { var x: Double, y: Double, name: String }
struct Lost: Error {}
func useGeneric() async -> String {
    let a: Int = await bridge { $0(5) }
    let b: Pt = await bridge { $0(Pt(x: 1, y: 2.5, name: "p")) }
    let c: String? = try? await bridgeThrowing { $0(.failure(Lost())) }
    let d: [String]? = try? await bridgeThrowing { $0(.success(["q"])) }
    return "\(a) \(b) \(c ?? "nil") \(d ?? [])"
}
