protocol Value {}
typealias One = ~Copyable
typealias Single = One
func use<T: Value & Single>(_ x: borrowing T) {}
