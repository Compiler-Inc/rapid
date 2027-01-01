struct GenBox<T> { let value: T; init(_ value: T) { self.value = value } }
func badGeneric(_ n: borrowing Int) -> GenBox<Int> { GenBox(n) }
