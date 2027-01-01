struct Fail: Error {}
func start(_ n: Int, _ c: CheckedContinuation<Int, any Error>) {
    guard n > 0 else { return c.resume(throwing: Fail()) }
    c.resume(returning: n)
}
func run(_ n: Int) async throws -> Int { try await withCheckedThrowingContinuation { c in start(n, c) } }
struct Holder<T, E: Error> { let c: CheckedContinuation<T, E>; let label: String
    func give(_ v: sending T) { c.resume(returning: v) } }
func held() async -> String { await withCheckedContinuation { c in Holder(c: c, label: "l").give("held") } }
final class Queue: @unchecked Sendable {
    private var jobs: [() -> Void] = []
    func push<T: Sendable>(_ v: T) async -> T {
        await withCheckedContinuation { c in
            jobs.append { c.resume(returning: v) }
            if jobs.count >= 1 { flush() }
        }
    }
    func flush() { let j = jobs; jobs = []; for x in j { x() } }
}
struct Clock {
    var base: Int
    static func zero() async -> Int { await withCheckedContinuation { $0.resume(returning: 0) } }
    var now: Int { get async { await withCheckedContinuation { c in c.resume(returning: base) } } }
    var risky: Int { get async throws { try await withCheckedThrowingContinuation { c in c.resume(returning: base + 1) } } }
    subscript(_ i: Int) -> Int { get async { await withCheckedContinuation { c in c.resume(returning: base * i) } } }
    init(from n: Int) async { base = await withCheckedContinuation { c in c.resume(returning: n) } }
    mutating func bump() async { base += await withCheckedContinuation { c in c.resume(returning: 1) } }
}
final class Late { let v: String; init(_ s: String) async throws { v = try await withCheckedThrowingContinuation { c in c.resume(returning: s) } } }
