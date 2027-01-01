import Foundation

func another(_ r: Result<Int, Oops>, _ b: Box<Int, any Error>) -> String { b.take(with: r) }
func own(_ r: Result<Int, Oops>, _ b: Box<Int, Oops>) -> String { b.take(with: r) }
func any(_ r: Result<Int, any Error>, _ b: Box<Int, any Error>) -> String { b.take(with: r) }

func pairs(_ d: Derived) -> [String] {
    let whole: Pair<Double> = Pair(a: 1)
    let wrapped: Pair<Int?> = Pair(a: 2)
    let own = Pair(a: d)
    return [see(own), see(Pair<Base>(a: d)), see(Pair(a: d as Base)), see([d]), see(whole), see(wrapped)]
}

func resume(_ r: Result<Int, Oops>) async throws -> Int {
    try await withCheckedThrowingContinuation { c in c.resume(with: r) }
}
