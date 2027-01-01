actor Counter { var n = 0; func add(_ by: Int) -> Int { let old = n; n = old + by; return n } }
@main struct M { static func main() async { let c = Counter(); let a = await c.add(2); let b = await c.add(3); print(a, b) } }
