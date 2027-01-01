// library
func add(_ a: Int, _ b: Int) -> Int { return a + b }
func three() -> Int { return 3 }
func nested() -> Int { return add(1, three()) }
func negative() -> Int { return -5 }
