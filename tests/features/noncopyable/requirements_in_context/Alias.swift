typealias Temporary = ~Escapable
func result<T: Temporary>(_ value: borrowing T) -> T { copy value }
