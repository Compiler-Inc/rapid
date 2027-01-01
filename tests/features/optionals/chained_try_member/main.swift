func read() throws -> Int? { 7 }
func check() -> Int? { (try? read())?.flatMap { $0 } }
print(check()!)
