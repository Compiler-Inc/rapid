typealias Scoped = ~Escapable
typealias Unique = ~Copyable
typealias Both = Scoped & Unique
func accept<T: Both>(_ value: T) {}
