protocol Independent {}
typealias Scoped = ~Escapable
func inspect<T: Scoped & Independent>(_ value: borrowing T) {}
