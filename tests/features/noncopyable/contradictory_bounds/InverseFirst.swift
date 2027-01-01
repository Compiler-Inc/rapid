typealias Single = ~Copyable
func pass<T: Single>(_ value: borrowing T) where T: Copyable {}
