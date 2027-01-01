typealias Borrowed = ~Escapable
typealias Single = ~Copyable
typealias Either = Borrowed & Single

func size<T: Either>(_ value: borrowing T) -> Int { MemoryLayout<T>.size }
func measure<T>(_ value: borrowing T) -> Int where T: Borrowed { size(value) }

struct Token: ~Copyable { let id: Int }
func inspect() -> Int { size(Token(id: 1)) + measure(Int32(2)) }
