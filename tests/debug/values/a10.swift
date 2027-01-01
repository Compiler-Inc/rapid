func outer(_ n: Int) -> () -> Int { var count = n; let step = 2; return { let before = count; count += step; return before } }
@main struct M { static func main() { let f = outer(3); print(f(), f()) } }
