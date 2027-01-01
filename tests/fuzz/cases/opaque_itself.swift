// fuzz: error
protocol P {}
func a() -> some P { a() }
