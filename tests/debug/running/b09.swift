import Darwin
func outer(_ n: Int) -> () -> Int { var count = n; let step = 2; sync(); return { let before = count; count += step; sync(); return before } }
@main struct M { static func main() { let f = outer(3); print(f(), f()) } }
