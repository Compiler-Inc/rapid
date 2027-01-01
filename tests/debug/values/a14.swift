func fetch(_ n: Int) async -> Int { let before = n; await Task.yield(); let after = before + 1; await Task.yield(); return after }
@main struct M { static func main() async { let r = await fetch(4); print(r) } }
