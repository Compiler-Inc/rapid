func add(_ a: Int, _ b: Int) -> Int { let sum = a + b; var twice = sum * 2; twice += 1; return twice }
@main struct M { static func main() { print(add(1, 2)) } }
