import Darwin
func gen<T>(_ t: T) async -> [T] { let one = t; await Task.yield(); let two = [t, one]; sync(); return two }
actor Counter { var n = 0
func add(_ by: Int) async -> Int { let old = n; n = old + by; sync(); await Task.yield(); let now = n; sync(); return now } }
@main struct M { static func main() async { print(await gen("q")); let c = Counter(); print(await c.add(2)) } }
