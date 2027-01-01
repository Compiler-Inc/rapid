func lower<T: Comparable>(_ a: T, _ b: T) -> T { return a < b ? a : b }
func higher<T: Comparable>(_ a: T, _ b: T) -> T { return a < b ? b : a }
