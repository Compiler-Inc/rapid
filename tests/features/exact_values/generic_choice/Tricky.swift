func swappedLower<T: Comparable>(_ a: T, _ b: T) -> T { return b < a ? b : a }
func alwaysFirst<T: Comparable>(_ a: T, _ b: T) -> T { return a < b ? a : a }
