// fuzz: error
protocol P {}
extension Array: P where Element: P {}
func a() -> some P { [a()] }
