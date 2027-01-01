import Foundation

struct Pair { @Swift.MainActor var n = 1 }

@Swift.MainActor func twice(_ f: @Swift.MainActor (Swift.Int) -> Swift.Int) -> Swift.Int { f(f(1)) }

func later(_ n: Int) -> Swift.Task<Int, Never> {
    Swift.Task { n + 1 }
}
func words(_ s: AsyncStream<Int>) -> Swift.AsyncStream<Int> { s }
func holds(_ r: Swift.Regex<Substring>, _ s: String) -> Bool { s.contains(r) }
