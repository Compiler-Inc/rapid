import Darwin
func add(_ a: Int, _ b: Int) -> Int { let sum = a + b; sync(); var twice = sum * 2; sync(); twice += 1; sync(); return twice }
@main struct M { static func main() { print(add(1, 2)) } }
