func take(_ f: @escaping @convention(block) (Int) -> Int) {}
func test(_ n: Int) { take { $0 + n } }
