import Darwin
func fetch(_ n: Int, _ s: String) async -> Int { let before = n; sync(); await Task.yield(); let after = before + 1; sync(); let m = await other(after); sync(); return m }
func other(_ k: Int) async -> Int { let twice = k * 2; await Task.yield(); sync(); return twice }
@main struct M { static func main() async { let r = await fetch(4, "s"); sync(); print(r) } }
