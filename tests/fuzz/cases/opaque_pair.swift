// fuzz: error
protocol P {}
func a() -> some P { b() }
func b() -> some P { a() }
