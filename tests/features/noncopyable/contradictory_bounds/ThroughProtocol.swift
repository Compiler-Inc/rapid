protocol Requirement {}
func observe<T: ~Copyable>(_ value: borrowing T) where T: Requirement {}
