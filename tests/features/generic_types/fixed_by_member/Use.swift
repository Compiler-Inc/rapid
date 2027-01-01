func fixedCount() -> Int { return Pair.count() }
func fixedSum(_ p: Pair<Int, Int>) -> Int { return p.sum() }
func fixedFirst(_ p: Pair<Int, String>) -> Int { return p.first() }
func fixedZero() -> Int { return Pair.zero().sum() }
func waits(_ n: Int) async -> Int {
    await Task.yield()
    return n
}
