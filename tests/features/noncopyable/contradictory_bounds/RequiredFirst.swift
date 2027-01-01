typealias Local = ~Escapable
func read<T: Escapable>(_ value: borrowing T) where T: Local {}
