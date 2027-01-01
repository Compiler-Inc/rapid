typealias OneValue = ~Copyable
func require<T: Copyable & OneValue>(_ value: borrowing T) {}
